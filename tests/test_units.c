/* turn endpointing, the config file and the playback FIFO */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "asr.h"
#include "conf.h"
#include "fast.h"
#include "fifo.h"
#include "t.h"
#include "turn.h"

static enum turn_event
feed_n(struct turn *t, float prob, int n, int *at)
{
	enum turn_event e = TURN_NONE;

	for (int i = 0; i < n; i++) {
		e = turn_feed(t, prob);
		if (e != TURN_NONE) {
			if (at)
				*at = i;
			return e;
		}
	}
	return e;
}

static void
turn_basic(void)
{
	struct turn_params p;
	struct turn t;
	int at = -1;

	turn_defaults(&p);
	turn_begin(&t, &p);
	CHECK(feed_n(&t, 0.0f, 10, NULL) == TURN_NONE);
	/* 96 ms above on: the third 32 ms frame starts the turn */
	CHECK(feed_n(&t, 0.9f, 10, &at) == TURN_START && at == 2);
	/* pre-roll of 300 ms (9 frames) before the first speech frame (10) */
	CHECK(t.start_frame == 10 - 9);
	CHECK(feed_n(&t, 0.9f, 30, NULL) == TURN_NONE);
	/* a quiet consonant between on and off does not end it */
	CHECK(feed_n(&t, 0.4f, 40, NULL) == TURN_NONE);
	/* 480 ms below off ends it: 15 frames */
	CHECK(feed_n(&t, 0.1f, 40, &at) == TURN_END && at == 14);
	CHECK(turn_speech_ms(&t) == (int)((t.last_speech - t.start_frame + 1) * 32));
}

static void
turn_short_blip(void)
{
	struct turn_params p;
	struct turn t;

	turn_defaults(&p);
	turn_begin(&t, &p);
	/* two frames above on, then quiet: a click, not speech */
	CHECK(feed_n(&t, 0.9f, 2, NULL) == TURN_NONE);
	CHECK(feed_n(&t, 0.0f, 5, NULL) == TURN_NONE);
	CHECK(!t.speaking && turn_speech_ms(&t) == 0);
}

static void
turn_timeout_and_max(void)
{
	struct turn_params p;
	struct turn t;
	int at = -1;

	turn_defaults(&p);
	p.wait = 320;
	turn_begin(&t, &p);
	CHECK(feed_n(&t, 0.0f, 20, &at) == TURN_TIMEOUT && at == 9);

	turn_defaults(&p);
	p.max_turn = 2000;
	p.preroll = 0;
	turn_begin(&t, &p);
	CHECK(feed_n(&t, 0.9f, 5, NULL) == TURN_START);
	/* 2000 ms from the start (frame 0): frame 62 is the 63rd */
	CHECK(feed_n(&t, 0.9f, 100, &at) == TURN_MAX && t.frame == 63);

	turn_defaults(&p);
	p.wait = 0; /* never times out */
	turn_begin(&t, &p);
	CHECK(feed_n(&t, 0.0f, 1000, NULL) == TURN_NONE);
}

static char *
write_tmp(const char *text)
{
	static char path[64];
	FILE *f;

	snprintf(path, sizeof path, "/tmp/ardai-voice-test-%d.conf", (int)getpid());
	f = fopen(path, "w");
	fputs(text, f);
	fclose(f);
	return path;
}

static void
conf_parse(void)
{
	struct conf c;
	char err[256] = "";
	char *path;

	conf_defaults(&c);
	CHECK_STR(c.models, "/data/models/voice");
	CHECK(c.wake == WAKE_AUTO && c.fast == 1 && c.nwake_words > 0);

	path = write_tmp("# comment\n; also a comment\n\n"
			 "  wake = asr \n"
			 "wake_threshold=0.7\n"
			 "wake_words = ardai,  hey ardai ,\n"
			 "models=~/m\n"
			 "tts=piper\n"
			 "language=auto\n"
			 "fast=no\n"
			 "barge_in=vad\n"
			 "wake_confirm=early\n");
	conf_defaults(&c);
	CHECK(conf_load(&c, path, err, sizeof err) == 0);
	CHECK(c.wake == WAKE_ASR);
	CHECK(c.wake_threshold > 0.69f && c.wake_threshold < 0.71f);
	CHECK(c.nwake_words == 2);
	CHECK_STR(c.wake_words[1], "hey ardai");
	CHECK(c.models[0] == '/' && strstr(c.models, "/m"));
	CHECK(c.tts == TTS_PIPER && c.barge == BARGE_VAD);
	CHECK_STR(c.language, "auto");
	CHECK(!c.fast && !c.fast_url[0]);
	CHECK(c.wake_confirm == CONFIRM_EARLY);
	path = write_tmp("wake_confirm=0\n");
	conf_defaults(&c);
	CHECK(c.wake_confirm == CONFIRM_AUTO);
	CHECK(conf_load(&c, path, err, sizeof err) == 0 && c.wake_confirm == CONFIRM_OFF);
	unlink(path);
}

static void
conf_errors(void)
{
	struct conf c;
	char err[256];
	char *path;

	path = write_tmp("wake_threshold=2\n");
	conf_defaults(&c);
	CHECK(conf_load(&c, path, err, sizeof err) < 0 && strstr(err, "bad value"));
	path = write_tmp("speling=1\n");
	conf_defaults(&c);
	CHECK(conf_load(&c, path, err, sizeof err) < 0 && strstr(err, "unknown key"));
	path = write_tmp("just words\n");
	conf_defaults(&c);
	CHECK(conf_load(&c, path, err, sizeof err) < 0 && strstr(err, "no '='"));
	path = write_tmp("vad_on=0.3\nvad_off=0.4\n");
	conf_defaults(&c);
	CHECK(conf_load(&c, path, err, sizeof err) < 0 && strstr(err, "vad_off"));
	unlink(path);
	/* no file is fine: the defaults stand */
	conf_defaults(&c);
	CHECK(conf_load(&c, "/nonexistent/voice.conf", err, sizeof err) == 0);
}

static void
model_path(void)
{
	struct conf c;
	char p[CONF_PATH + 64];

	conf_defaults(&c);
	conf_model_path(&c, "silero_vad.onnx", p, sizeof p);
	CHECK_STR(p, "/data/models/voice/silero_vad.onnx");
	conf_model_path(&c, "/abs/x.onnx", p, sizeof p);
	CHECK_STR(p, "/abs/x.onnx");
}

struct reader {
	struct fifo *f;
	long sum;
	size_t got;
};

static void *
read_all(void *arg)
{
	struct reader *r = arg;
	int16_t b[37];
	size_t n;

	while ((n = fifo_get(r->f, b, 37, 500)) > 0) {
		for (size_t i = 0; i < n; i++)
			r->sum += b[i];
		r->got += n;
	}
	return NULL;
}

static void
fifo_order(void)
{
	struct fifo f;
	int16_t in[1000], out[64];
	struct reader r = {&f, 0, 0};
	pthread_t th;
	long want = 0;

	CHECK(fifo_init(&f, 100) == 0);
	for (int i = 0; i < 1000; i++) {
		in[i] = (int16_t)(i % 300 - 150);
		want += in[i];
	}
	/* small ring, one writer, one reader: every sample arrives once, in order of sum */
	pthread_create(&th, NULL, read_all, &r);
	CHECK(fifo_put(&f, in, 1000, fifo_gen(&f)) == 1000);
	pthread_join(th, NULL);
	CHECK(r.got == 1000 && r.sum == want);

	/* a clear drops what waits and makes old generations write nothing */
	unsigned g = fifo_gen(&f);
	CHECK(fifo_put(&f, in, 50, g) == 50 && fifo_len(&f) == 50);
	fifo_clear(&f);
	CHECK(fifo_len(&f) == 0 && fifo_gen(&f) != g);
	CHECK(fifo_put(&f, in, 10, g) == 0);
	CHECK(fifo_get(&f, out, 64, 10) == 0); /* times out empty */
	CHECK(fifo_put(&f, in, 10, fifo_gen(&f)) == 10);
	CHECK(fifo_get(&f, out, 64, 10) == 10 && out[0] == in[0] && out[9] == in[9]);
	fifo_close(&f);
	CHECK(fifo_get(&f, out, 64, -1) == 0);
	fifo_destroy(&f);
}

static void
repeats(void)
{
	char s[512];

	snprintf(s, sizeof s, "Arday bugün hava nasıl olacak? Arday bugün hava nasıl olacak? "
			      "Arday bugün");
	asr_drop_repeats(s);
	CHECK_STR(s, "Arday bugün hava nasıl olacak?");
	snprintf(s, sizeof s, "Bugün hava nasıl olacak? bugün hava nasıl olacak.");
	asr_drop_repeats(s);
	CHECK_STR(s, "Bugün hava nasıl olacak?");
	/* what people do say twice stays */
	snprintf(s, sizeof s, "evet evet, tamam tamam");
	asr_drop_repeats(s);
	CHECK_STR(s, "evet evet, tamam tamam");
	snprintf(s, sizeof s, "çok güzel çok güzel oldu");
	asr_drop_repeats(s);
	CHECK_STR(s, "çok güzel çok güzel oldu");
	snprintf(s, sizeof s, "dur dur dur dur");
	asr_drop_repeats(s);
	CHECK_STR(s, "dur dur dur dur");
	snprintf(s, sizeof s, "aç kapat aç kapat aç kapat aç kapat sonra bitir");
	asr_drop_repeats(s);
	CHECK_STR(s, "aç kapat sonra bitir");
}

/* the fast lane reads CLAUDE.md with its imports, like Claude Code */
static void
memory(void)
{
	char dir[] = "/tmp/ardai-voice-mem-XXXXXX", md[64], model[64], *m;
	FILE *f;

	CHECK(mkdtemp(dir) != NULL);
	m = fast_memory(dir);
	CHECK_STR(m, "");
	free(m);
	snprintf(md, sizeof md, "%s/CLAUDE.md", dir);
	snprintf(model, sizeof model, "%s/MODEL.md", dir);
	f = fopen(model, "w");
	for (int i = 0; i < 2000; i++)
		fputs("- likes vim keys\n", f);
	fputs("LAST", f);
	fclose(f);
	f = fopen(md, "w");
	fprintf(f, "# mine\n@%s\n@/nonexistent/x.md\nmail a@b\n", model);
	fclose(f);
	m = fast_memory(dir);
	CHECK(!strncmp(m, "# mine\n- likes vim keys\n", 24));
	CHECK(strstr(m, "LAST\n\nmail a@b\n") != NULL);
	free(m);
	unlink(md);
	unlink(model);
	rmdir(dir);
}

int
main(void)
{
	RUN(repeats);
	RUN(memory);
	RUN(turn_basic);
	RUN(turn_short_blip);
	RUN(turn_timeout_and_max);
	RUN(conf_parse);
	RUN(conf_errors);
	RUN(model_path);
	RUN(fifo_order);
	DONE();
}
