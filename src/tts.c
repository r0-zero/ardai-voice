#include "tts.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#ifdef HAVE_SHERPA
#include <sherpa-onnx/c-api/c-api.h>
#endif
#ifdef HAVE_ESPEAK
#include <espeak-ng/speak_lib.h>
#endif

struct tts {
	int engine;
	int rate;
	char name[CONF_PATH + 64];
	float speed;
	int sid, steps;
#ifdef HAVE_SHERPA
	const SherpaOnnxOfflineTts *st;        /* supertonic */
	const SherpaOnnxOfflineTts *piper[2];  /* tr, en */
	int piper_rate[2];
#endif
	/* command */
	pid_t pid;
	FILE *to, *from;
};

/* ---- shared ---- */

struct relay {
	tts_cb cb;
	void *ud;
	int stopped;
};

static int
send_float(struct relay *r, const float *s, size_t n)
{
	int16_t buf[2048];

	while (n) {
		size_t k = n < 2048 ? n : 2048;

		for (size_t i = 0; i < k; i++) {
			float v = s[i] * 32767.0f;

			buf[i] = v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int16_t)v;
		}
		if (!r->cb(buf, k, r->ud)) {
			r->stopped = 1;
			return 0;
		}
		s += k;
		n -= k;
	}
	return 1;
}

#ifdef HAVE_SHERPA
static int32_t
on_audio(const float *s, int32_t n, float p, void *arg)
{
	return send_float(arg, s, (size_t)n);
}

static int
dir_file(const char *dir, const char *name, char *out, size_t n)
{
	snprintf(out, n, "%s/%s", dir, name);
	return access(out, R_OK);
}

static const SherpaOnnxOfflineTts *
open_supertonic(const struct conf *c, char *err, size_t errlen)
{
	char d[CONF_PATH], p[7][CONF_PATH + 64];
	SherpaOnnxOfflineTtsConfig tc;
	const char *const f[7] = {"duration_predictor", "text_encoder", "vector_estimator",
				  "vocoder", "tts.json", "unicode_indexer.bin", "voice.bin"};
	const SherpaOnnxOfflineTts *t;

	conf_model_path(c, c->tts_model, d, sizeof d);
	for (int i = 0; i < 7; i++) {
		char name[64];

		if (i < 4) {
			/* int8 files when there, else full precision */
			snprintf(name, sizeof name, "%s.int8.onnx", f[i]);
			if (dir_file(d, name, p[i], sizeof p[i]) == 0)
				continue;
			snprintf(name, sizeof name, "%s.onnx", f[i]);
		} else {
			snprintf(name, sizeof name, "%s", f[i]);
		}
		if (dir_file(d, name, p[i], sizeof p[i]) != 0) {
			snprintf(err, errlen, "Supertonic model is not complete: no %s", p[i]);
			return NULL;
		}
	}
	memset(&tc, 0, sizeof tc);
	tc.model.supertonic.duration_predictor = p[0];
	tc.model.supertonic.text_encoder = p[1];
	tc.model.supertonic.vector_estimator = p[2];
	tc.model.supertonic.vocoder = p[3];
	tc.model.supertonic.tts_json = p[4];
	tc.model.supertonic.unicode_indexer = p[5];
	tc.model.supertonic.voice_style = p[6];
	tc.model.num_threads = c->tts_threads;
	tc.model.provider = c->tts_provider;
	tc.max_num_sentences = 1;
	t = SherpaOnnxCreateOfflineTts(&tc);
	if (!t)
		snprintf(err, errlen, "sherpa-onnx cannot load Supertonic from %s", d);
	return t;
}

#ifdef HAVE_ESPEAK
/* the .onnx file of a Piper voice folder (the one with a .onnx.json next to it) */
static int
piper_files(const char *dir, char *model, char *tokens, size_t n)
{
	FILE *p;
	char cmd[CONF_PATH + 64], line[CONF_PATH];

	snprintf(tokens, n, "%s/tokens.txt", dir);
	if (access(tokens, R_OK) != 0)
		return -1;
	/* the folder name is the voice name: vits-piper-tr_TR-dfki-medium/tr_TR-dfki-medium.onnx */
	{
		const char *b = strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir;

		if (!strncmp(b, "vits-piper-", 11)) {
			snprintf(model, n, "%s/%s.onnx", dir, b + 11);
			if (access(model, R_OK) == 0)
				return 0;
		}
	}
	snprintf(cmd, sizeof cmd, "ls '%s'/*.onnx 2>/dev/null", dir);
	p = popen(cmd, "r");
	if (!p)
		return -1;
	if (!fgets(line, sizeof line, p)) {
		pclose(p);
		return -1;
	}
	pclose(p);
	line[strcspn(line, "\n")] = 0;
	snprintf(model, n, "%s", line);
	return 0;
}

static const SherpaOnnxOfflineTts *
open_piper(const struct conf *c, const char *voice, char *err, size_t errlen)
{
	char d[CONF_PATH], model[CONF_PATH + 64], tokens[CONF_PATH + 64];
	SherpaOnnxOfflineTtsConfig tc;
	const SherpaOnnxOfflineTts *t;

	conf_model_path(c, voice, d, sizeof d);
	if (piper_files(d, model, tokens, sizeof model) < 0) {
		snprintf(err, errlen, "no Piper voice (model and tokens.txt) in %s", d);
		return NULL;
	}
	memset(&tc, 0, sizeof tc);
	tc.model.vits.model = model;
	tc.model.vits.tokens = tokens;
	tc.model.num_threads = c->tts_threads;
	tc.model.provider = c->tts_provider;
	tc.max_num_sentences = 1;
	t = SherpaOnnxCreateOfflineTts(&tc);
	if (!t)
		snprintf(err, errlen, "sherpa-onnx cannot load %s", model);
	return t;
}
#endif
#endif

#ifdef HAVE_ESPEAK
/*
 * Phonemes the way piper-phonemize makes them: one string per sentence, IPA from
 * espeak-ng, clause punctuation kept (". ", ", ", "? "), the language switch marks
 * espeak adds ("(en)") left out. espeak works on the clause, so the punctuation is
 * taken from the input text between two calls (espeak-ng 1.51 has no terminator API).
 */
/*
 * The punctuation that ended the clause espeak just read from [start, end). espeak moves
 * its pointer one character into the next clause, so when more text follows, the mark
 * can sit one character (and some spaces) before end.
 */
static char
clause_punct(const char *start, const char *end, int more)
{
	const char *q = end;

	while (q > start && (q[-1] == ' ' || q[-1] == '\n' || q[-1] == '\t'))
		q--;
	if (q > start && strchr(".?!,:;", q[-1]))
		return q[-1];
	if (!more)
		return 0;
	while (q > start && ((unsigned char)q[-1] & 0xc0) == 0x80)
		q--;
	if (q > start)
		q--;
	while (q > start && (q[-1] == ' ' || q[-1] == '\n' || q[-1] == '\t'))
		q--;
	if (q > start && strchr(".?!,:;", q[-1]))
		return q[-1];
	return 0;
}

static int espeak_ready;
static char espeak_voice[16];

static int
phonemize(const char *text, const char *lang, int32_t **cps, int32_t **lens, int *nsent)
{
	const char *p = text;
	char sent[4096];
	size_t sl = 0;
	int cap = 0, total = 0;

	*cps = NULL;
	*lens = NULL;
	*nsent = 0;
	if (!espeak_ready) {
		if (espeak_Initialize(AUDIO_OUTPUT_SYNCHRONOUS, 0, NULL, espeakINITIALIZE_DONT_EXIT) <
		    0)
			return -1;
		espeak_ready = 1;
	}
	if (strcmp(espeak_voice, lang)) {
		if (espeak_SetVoiceByName(!strcmp(lang, "en") ? "en-us" : lang) != EE_OK)
			return -1;
		snprintf(espeak_voice, sizeof espeak_voice, "%s", lang);
	}
	sent[0] = 0;
	while (p && *p) {
		const char *start = p, *ph, *e;
		char punct = 0;

		ph = espeak_TextToPhonemes((const void **)&p, espeakCHARS_UTF8, espeakPHONEMES_IPA);
		e = p ? p : start + strlen(start);
		punct = clause_punct(start, e, p != NULL);
		for (; ph && *ph; ph++) {
			if (*ph == '(') { /* (en) ... (tr): the language switches */
				const char *q = strchr(ph, ')');

				if (q && q - ph < 8) {
					ph = q;
					continue;
				}
			}
			if (*ph == '\n')
				continue;
			if (sl + 2 < sizeof sent)
				sent[sl++] = *ph;
		}
		if (punct && sl + 3 < sizeof sent) {
			sent[sl++] = punct;
			if (strchr(",:;", punct))
				sent[sl++] = ' ';
		}
		sent[sl] = 0;
		if (punct == '.' || punct == '?' || punct == '!' || !p || !*p) {
			/* utf-8 to code points */
			const unsigned char *u = (const unsigned char *)sent;
			int n = 0;

			while (sl && sent[sl - 1] == ' ')
				sent[--sl] = 0;
			if (sl) {
				if (total + (int)sl + 1 > cap) {
					cap = (total + (int)sl + 1) * 2;
					*cps = realloc(*cps, sizeof(int32_t) * cap);
				}
				*lens = realloc(*lens, sizeof(int32_t) * (*nsent + 1));
				while (*u) {
					uint32_t c;
					int l;

					if (*u < 0x80)
						c = *u, l = 1;
					else if (*u >> 5 == 6)
						c = *u & 0x1f, l = 2;
					else if (*u >> 4 == 14)
						c = *u & 0x0f, l = 3;
					else
						c = *u & 0x07, l = 4;
					for (int k = 1; k < l && u[k]; k++)
						c = c << 6 | (u[k] & 0x3f);
					(*cps)[total + n++] = (int32_t)c;
					u += l;
				}
				(*lens)[*nsent] = n;
				(*nsent)++;
				total += n;
			}
			sl = 0;
			sent[0] = 0;
		}
	}
	return *nsent ? 0 : -1;
}
#endif

/* ---- command ---- */

static int
open_command(struct tts *t, const char *cmd, char *err, size_t errlen)
{
	int in[2], out[2];
	char line[64];

	if (pipe(in) < 0 || pipe(out) < 0) {
		snprintf(err, errlen, "pipe: %s", strerror(errno));
		return -1;
	}
	t->pid = fork();
	if (t->pid < 0) {
		snprintf(err, errlen, "fork: %s", strerror(errno));
		return -1;
	}
	if (!t->pid) {
		dup2(in[0], 0);
		dup2(out[1], 1);
		close(in[0]), close(in[1]), close(out[0]), close(out[1]);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	close(in[0]);
	close(out[1]);
	t->to = fdopen(in[1], "w");
	t->from = fdopen(out[0], "r");
	/* the program says its rate first: "rate 24000" */
	if (!t->to || !t->from || !fgets(line, sizeof line, t->from) ||
	    sscanf(line, "rate %d", &t->rate) != 1 || t->rate < 8000 || t->rate > 96000) {
		snprintf(err, errlen, "tts_command did not start with \"rate N\": %s", cmd);
		return -1;
	}
	snprintf(t->name, sizeof t->name, "command (%d Hz)", t->rate);
	return 0;
}

static int
say_command(struct tts *t, const char *text, const char *lang, struct relay *r, char *err,
	    size_t errlen)
{
	cJSON *j = cJSON_CreateObject();
	char *s;
	int16_t buf[4096];

	cJSON_AddStringToObject(j, "text", text);
	cJSON_AddStringToObject(j, "lang", lang);
	s = cJSON_PrintUnformatted(j);
	cJSON_Delete(j);
	if (!s || fprintf(t->to, "%s\n", s) < 0 || fflush(t->to) != 0) {
		free(s);
		snprintf(err, errlen, "tts_command stopped");
		return -1;
	}
	free(s);
	for (;;) {
		unsigned char h[4];
		uint32_t bytes;

		if (fread(h, 1, 4, t->from) != 4) {
			snprintf(err, errlen, "tts_command stopped");
			return -1;
		}
		bytes = h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24;
		if (!bytes)
			return r->stopped ? 1 : 0;
		while (bytes) {
			size_t k = bytes > sizeof buf ? sizeof buf : bytes;

			if (fread(buf, 1, k, t->from) != k) {
				snprintf(err, errlen, "tts_command stopped");
				return -1;
			}
			bytes -= (uint32_t)k;
			/* after a stop the rest of this sentence is read and dropped */
			if (!r->stopped && !r->cb(buf, k / 2, r->ud))
				r->stopped = 1;
		}
	}
}

/* ---- public ---- */

struct tts *
tts_open(const struct conf *c, char *err, size_t errlen)
{
	struct tts *t = calloc(1, sizeof *t);

	if (!t)
		return NULL;
	t->engine = c->tts;
	t->speed = c->tts_speed;
	t->sid = c->tts_sid;
	t->steps = c->tts_steps;
	switch (t->engine) {
	case TTS_NONE:
		t->rate = 16000;
		snprintf(t->name, sizeof t->name, "none");
		return t;
	case TTS_COMMAND:
		if (!c->tts_command[0]) {
			snprintf(err, errlen, "tts=command needs tts_command=");
			break;
		}
		if (open_command(t, c->tts_command, err, errlen) < 0)
			break;
		return t;
#ifdef HAVE_SHERPA
	case TTS_SUPERTONIC:
		t->st = open_supertonic(c, err, errlen);
		if (!t->st)
			break;
		t->rate = SherpaOnnxOfflineTtsSampleRate(t->st);
		snprintf(t->name, sizeof t->name, "Supertonic 3 (%s, voice %d)", c->tts_provider,
			 t->sid);
		return t;
	case TTS_PIPER:
#ifndef HAVE_ESPEAK
		snprintf(err, errlen, "tts=piper needs ardai-voice built with espeak-ng");
		break;
#else
		t->piper[0] = open_piper(c, c->tts_voice_tr, err, errlen);
		if (!t->piper[0])
			break;
		t->piper_rate[0] = SherpaOnnxOfflineTtsSampleRate(t->piper[0]);
		/* English is optional: without it English is read by the Turkish voice */
		t->piper[1] = open_piper(c, c->tts_voice_en, err, errlen);
		if (t->piper[1] && SherpaOnnxOfflineTtsSampleRate(t->piper[1]) != t->piper_rate[0]) {
			SherpaOnnxDestroyOfflineTts(t->piper[1]);
			t->piper[1] = NULL; /* one output rate for both */
		}
		t->rate = t->piper_rate[0];
		snprintf(t->name, sizeof t->name, "Piper (%s%s)", c->tts_voice_tr,
			 t->piper[1] ? ", English voice" : "");
		return t;
#endif
#endif
	default:
		snprintf(err, errlen, "this TTS engine is not built in (sherpa-onnx missing)");
		break;
	}
	tts_free(t);
	return NULL;
}

void
tts_free(struct tts *t)
{
	if (!t)
		return;
#ifdef HAVE_SHERPA
	if (t->st)
		SherpaOnnxDestroyOfflineTts(t->st);
	for (int i = 0; i < 2; i++)
		if (t->piper[i])
			SherpaOnnxDestroyOfflineTts(t->piper[i]);
#endif
	if (t->to)
		fclose(t->to);
	if (t->from)
		fclose(t->from);
	if (t->pid > 0) {
		kill(t->pid, SIGTERM);
		waitpid(t->pid, NULL, 0);
	}
	free(t);
}

int
tts_rate(const struct tts *t)
{
	return t->rate;
}

const char *
tts_name(const struct tts *t)
{
	return t->name;
}

int
tts_say(struct tts *t, const char *text, const char *lang, tts_cb cb, void *ud, char *err,
	size_t errlen)
{
	struct relay r = {cb, ud, 0};

	if (!text || !*text || t->engine == TTS_NONE)
		return 0;
	if (t->engine == TTS_COMMAND)
		return say_command(t, text, lang, &r, err, errlen);
#ifdef HAVE_SHERPA
	if (t->engine == TTS_SUPERTONIC) {
		SherpaOnnxGenerationConfig g;
		char extra[64];
		const SherpaOnnxGeneratedAudio *a;

		memset(&g, 0, sizeof g);
		g.speed = t->speed;
		g.sid = t->sid;
		g.num_steps = t->steps;
		snprintf(extra, sizeof extra, "{\"lang\":\"%s\"}", !strcmp(lang, "en") ? "en" : "tr");
		g.extra = extra;
		a = SherpaOnnxOfflineTtsGenerateWithConfig(t->st, text, &g, on_audio, &r);
		if (!a) {
			snprintf(err, errlen, "Supertonic could not read: %.60s", text);
			return -1;
		}
		SherpaOnnxDestroyOfflineTtsGeneratedAudio(a);
		return r.stopped;
	}
#ifdef HAVE_ESPEAK
	if (t->engine == TTS_PIPER) {
		int en = !strcmp(lang, "en") && t->piper[1];
		SherpaOnnxGenerationConfig g;
		int32_t *cps, *lens;
		int ns;
		const SherpaOnnxGeneratedAudio *a;

		if (phonemize(text, en ? "en" : "tr", &cps, &lens, &ns) < 0) {
			free(cps);
			free(lens);
			snprintf(err, errlen, "espeak-ng could not read: %.60s", text);
			return -1;
		}
		memset(&g, 0, sizeof g);
		g.speed = t->speed;
		g.sid = 0;
		g.phoneme_codepoints = cps;
		g.phoneme_codepoints_lens = lens;
		g.phoneme_codepoints_num_sentences = ns;
		a = SherpaOnnxOfflineTtsGenerateWithConfig(t->piper[en], "", &g, on_audio, &r);
		free(cps);
		free(lens);
		if (!a) {
			snprintf(err, errlen, "Piper could not read: %.60s", text);
			return -1;
		}
		SherpaOnnxDestroyOfflineTtsGeneratedAudio(a);
		return r.stopped;
	}
#endif
#endif
	snprintf(err, errlen, "no TTS engine");
	return -1;
}
