/*
 * ardai-voice: talks to ardai-voiced ($XDG_RUNTIME_DIR/ardai-voice.sock), records clips
 * for the wake word, and runs the latency bench.
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "ardaic.h"
#include "audio.h"
#include "conf.h"
#include "turn.h"
#include "vad.h"
#include "wav.h"

static void
usage(void)
{
	fputs("usage: ardai-voice COMMAND\n"
	      "  status              what ardai-voiced does now, its engines, the last timings\n"
	      "  listen              listen now, without the wake word (bind it to a key in pdwm)\n"
	      "  stop                stop speaking and stop the answer\n"
	      "  say TEXT            read TEXT aloud\n"
	      "  mute | unmute       microphone off / on (no wake word while muted)\n"
	      "  toggle              listen when idle, stop when listening or speaking\n"
	      "  watch               print every state change (for a bar block)\n"
	      "  bar                 for a pdwmbar block: an icon line at every state change\n"
	      "  record [-n N] NAME  record N clips (default 50) into DATA/recordings/NAME:\n"
	      "                      NAME ardai: say the name once per clip; NAME speech:\n"
	      "                      talk normally (negatives for training)\n"
	      "  bench WAV [OUT.wav] one spoken question from a 16 kHz WAV through ardai, then\n"
	      "                      the timings (stop ardai-voiced first if it uses the GPU)\n"
	      "  mode wake|command|dictate\n"
	      "                      wake: the name first; command: short commands without the\n"
	      "                      name; dictate: everything said is typed\n"
	      "  do TEXT             run TEXT as a spoken command (commands.conf), for keys\n"
	      "  reload              read commands.conf and the speaker profile again\n"
	      "  enroll              build your voice profile from your clips under DATA\n"
	      "                      (wake-heard, recordings/speech, enroll): the speaker gate\n",
	      stderr);
}

static const char *
sock_path(void)
{
	static char p[256];
	const char *r = getenv("XDG_RUNTIME_DIR");

	snprintf(p, sizeof p, "%s/ardai-voice.sock", r && *r ? r : "/tmp");
	return p;
}

static int
connect_daemon(void)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

	const char *path = sock_path();

	if (strlen(path) >= sizeof sa.sun_path) {
		fprintf(stderr, "ardai-voice: socket path too long: %s\n", path);
		if (fd >= 0)
			close(fd);
		return -1;
	}
	memcpy(sa.sun_path, path, strlen(path) + 1);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		fprintf(stderr, "ardai-voice: ardai-voiced is not running "
				"(systemctl --user start ardai-voice)\n");
		if (fd >= 0)
			close(fd);
		return -1;
	}
	return fd;
}

static int
send_op(int fd, cJSON *o)
{
	char *s = cJSON_PrintUnformatted(o);
	int rc;

	cJSON_Delete(o);
	if (!s)
		return -1;
	rc = dprintf(fd, "%s\n", s) < 0 ? -1 : 0;
	free(s);
	return rc;
}

/* reads one line from fd: malloc'd, NULL at the end */
static char *
read_line(int fd, int timeout_ms)
{
	static char buf[16384];
	static size_t len;
	char *nl, *line;
	struct pollfd p = {fd, POLLIN, 0};

	for (;;) {
		nl = memchr(buf, '\n', len);
		if (nl) {
			*nl = 0;
			line = strdup(buf);
			len -= (size_t)(nl + 1 - buf);
			memmove(buf, nl + 1, len);
			return line;
		}
		if (len == sizeof buf || poll(&p, 1, timeout_ms) <= 0)
			return NULL;
		ssize_t r = read(fd, buf + len, sizeof buf - len);

		if (r <= 0)
			return NULL;
		len += (size_t)r;
	}
}

/* one request with an optional string member, one answer (timeout in ms) */
static cJSON *
call_kv(const char *op, const char *key, const char *val, int timeout_ms)
{
	int fd = connect_daemon();
	cJSON *o, *ans = NULL;
	char *l;

	if (fd < 0)
		return NULL;
	o = cJSON_CreateObject();
	cJSON_AddStringToObject(o, "op", op);
	if (key && val)
		cJSON_AddStringToObject(o, key, val);
	if (send_op(fd, o) == 0 && (l = read_line(fd, timeout_ms))) {
		ans = cJSON_Parse(l);
		free(l);
	}
	close(fd);
	if (!ans)
		fprintf(stderr, "ardai-voice: no answer from ardai-voiced\n");
	return ans;
}

static cJSON *
call(const char *op, const char *text)
{
	return call_kv(op, "text", text, 5000);
}

static const char *
str(cJSON *o, const char *k)
{
	const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(o, k));

	return s ? s : "";
}

static int
cmd_status(void)
{
	cJSON *a = call("status", NULL), *last, *it;

	if (!a)
		return 1;
	printf("state:  %s\nmode:   %s\nwake:   %s\nasr:    %s\ntts:    %s\ninput:  %s\n"
	       "output: %s\nspeaker gate: %s (threshold %.2f)\ncommands: %d (%s)\n",
	       str(a, "state"), str(a, "voice_mode"), str(a, "wake"), str(a, "asr"), str(a, "tts"),
	       str(a, "input"), str(a, "output"), str(a, "speaker_gate"),
	       cJSON_GetNumberValue(cJSON_GetObjectItem(a, "speaker_threshold")),
	       (int)cJSON_GetNumberValue(cJSON_GetObjectItem(a, "commands")), str(a, "commands_file"));
	if (*str(a, "heard"))
		printf("heard:  %s\n", str(a, "heard"));
	if (*str(a, "error"))
		printf("error:  %s\n", str(a, "error"));
	last = cJSON_GetObjectItem(a, "last");
	if (last && cJSON_GetObjectItem(last, "to_text_ms")) {
		printf("last turn (ms after you stopped speaking):\n");
		cJSON_ArrayForEach(it, last)
			if (cJSON_IsNumber(it))
				printf("  %-22s %.0f\n", it->string, it->valuedouble);
	}
	cJSON_Delete(a);
	return 0;
}

static int
cmd_simple(const char *op, const char *text)
{
	cJSON *a = call(op, text);
	int rc = a && strcmp(str(a, "type"), "error") ? 0 : 1;

	if (a && rc)
		fprintf(stderr, "ardai-voice: %s\n", str(a, "msg"));
	cJSON_Delete(a);
	return rc;
}

static const char *
bar_icon(const char *state, const char *vm)
{
	if (!strcmp(state, "idle") && !strcmp(vm, "command"))
		return "\xef\x84\xb0 komut";
	if (!strcmp(state, "idle") && !strcmp(vm, "dictate"))
		return "\xef\x84\xb0 yazı";
	if (!strcmp(state, "listening"))
		return "\xef\x84\xb0 dinliyor"; /*  */
	if (!strcmp(state, "thinking"))
		return "\xef\x84\xb0 düşünüyor";
	if (!strcmp(state, "speaking"))
		return "\xef\x80\xa8 konuşuyor"; /*  */
	if (!strcmp(state, "muted"))
		return "\xef\x84\xb1"; /*  */
	return "\xef\x84\xb0"; /*  */
}

static int
cmd_watch(int bar)
{
	int fd = connect_daemon();
	cJSON *o;
	char *l;

	if (fd < 0)
		return 1;
	o = cJSON_CreateObject();
	cJSON_AddStringToObject(o, "op", "watch");
	if (send_op(fd, o) < 0)
		return 1;
	while ((l = read_line(fd, -1))) {
		cJSON *j = cJSON_Parse(l);

		if (j) {
			if (bar)
				printf("%s\n", bar_icon(str(j, "state"), str(j, "voice_mode")));
			else
				printf("%s\n", l);
			fflush(stdout);
			cJSON_Delete(j);
		}
		free(l);
	}
	close(fd);
	return 0;
}

static int
cmd_toggle(void)
{
	cJSON *a = call("status", NULL);
	const char *s;
	int rc;

	if (!a)
		return 1;
	s = str(a, "state");
	rc = cmd_simple(!strcmp(s, "idle") || !strcmp(s, "muted") ? "listen" : "stop", NULL);
	cJSON_Delete(a);
	return rc;
}

static volatile sig_atomic_t stop_rec;

static void
on_int(int s)
{
	stop_rec = 1;
}

/* clips for the wake word: each stretch of speech the VAD finds is one WAV */
static int
cmd_record(int n, const char *name)
{
	struct conf c;
	char err[400], dir[CONF_PATH + 64], vadp[CONF_PATH], path[CONF_PATH + 96];
	struct vad *v;
	struct audio_in *in;
	struct turn t;
	struct turn_params p;
	int16_t *rec, fr[VAD_FRAME];
	size_t cap = 16000 * 6, len = 0;
	int got = 0, idx = 0;

	for (const char *q = name; *q; q++)
		if (!(*q == '-' || *q == '_' || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))) {
			fprintf(stderr, "ardai-voice: NAME: a-z, 0-9, - and _\n");
			return 2;
		}
	conf_defaults(&c);
	if (conf_load(&c, NULL, err, sizeof err) < 0) {
		fprintf(stderr, "ardai-voice: %s\n", err);
		return 1;
	}
	conf_model_path(&c, c.vad_model, vadp, sizeof vadp);
	v = vad_open(vadp, err, sizeof err);
	in = v ? audio_in_open(c.input, VAD_FRAME, err, sizeof err) : NULL;
	if (!in) {
		fprintf(stderr, "ardai-voice: %s\n", err);
		return 1;
	}
	snprintf(dir, sizeof dir, "%s/recordings/%s", c.data, name);
	for (char *s = dir + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(dir, 0700);
			*s = '/';
		}
	mkdir(dir, 0700);
	/* numbering goes on after the clips already there */
	for (;; idx++) {
		snprintf(path, sizeof path, "%s/%04d.wav", dir, idx);
		if (access(path, F_OK) != 0)
			break;
	}
	turn_defaults(&p);
	p.wait = 0;
	p.end_silence = 400;
	p.max_turn = 5000;
	p.preroll = 250;
	turn_begin(&t, &p);
	rec = malloc(sizeof(int16_t) * cap);
	signal(SIGINT, on_int);
	printf("%s: %d clips into %s. Ctrl+C stops.\n", name, n, dir);
	if (!strcmp(name, "ardai"))
		printf("Say \"ardai\" once per clip, with a pause after it. Change distance, volume\n"
		       "and tone between clips; some from across the room.\n");
	printf("[%d/%d] speak now...\n", got + 1, n);
	fflush(stdout);
	while (got < n && !stop_rec && audio_in_read(in, fr, VAD_FRAME) == VAD_FRAME) {
		float ff[VAD_FRAME];
		enum turn_event te;

		for (int i = 0; i < VAD_FRAME; i++)
			ff[i] = fr[i] / 32768.0f;
		if (len + VAD_FRAME > cap) { /* keep the last 6 s */
			memmove(rec, rec + VAD_FRAME, sizeof(int16_t) * (cap - VAD_FRAME));
			len -= VAD_FRAME;
		}
		memcpy(rec + len, fr, sizeof fr);
		len += VAD_FRAME;
		te = turn_feed(&t, vad_prob(v, ff));
		if (te == TURN_END || te == TURN_MAX) {
			long frames = t.frame - t.start_frame;
			size_t keep = (size_t)frames * VAD_FRAME;

			if (keep > len)
				keep = len;
			/* a clip of 0.3 to 5 s */
			if (keep >= 16000 * 3 / 10) {
				snprintf(path, sizeof path, "%s/%04d.wav", dir, idx++);
				if (wav_write(path, rec + len - keep, keep, 16000) < 0) {
					fprintf(stderr, "ardai-voice: %s: %s\n", path, strerror(errno));
					break;
				}
				got++;
				printf("  saved %s (%.1f s)\n", path, keep / 16000.0);
				if (got < n)
					printf("[%d/%d] speak now...\n", got + 1, n);
				fflush(stdout);
			}
			len = 0;
			turn_begin(&t, &p);
		}
	}
	printf("%d clips saved.\n", got);
	free(rec);
	audio_in_close(in);
	vad_free(v);
	return 0;
}

int
main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "";

	if (!strcmp(cmd, "status"))
		return cmd_status();
	if (!strcmp(cmd, "listen") || !strcmp(cmd, "stop") || !strcmp(cmd, "mute") ||
	    !strcmp(cmd, "unmute"))
		return cmd_simple(cmd, NULL);
	if (!strcmp(cmd, "toggle"))
		return cmd_toggle();
	if (!strcmp(cmd, "say") && argc > 2) {
		char text[4096] = "";

		for (int i = 2; i < argc; i++) {
			if (i > 2)
				strncat(text, " ", sizeof text - strlen(text) - 1);
			strncat(text, argv[i], sizeof text - strlen(text) - 1);
		}
		return cmd_simple("say", text);
	}
	if (!strcmp(cmd, "mode") && argc == 3) {
		cJSON *a = call_kv("mode", "mode", argv[2], 5000);
		int rc = a && strcmp(str(a, "type"), "error") ? 0 : 1;

		if (a && rc)
			fprintf(stderr, "ardai-voice: %s\n", str(a, "msg"));
		cJSON_Delete(a);
		return rc;
	}
	if ((!strcmp(cmd, "do")) && argc > 2) {
		char text[2048] = "";

		for (int i = 2; i < argc; i++) {
			if (i > 2)
				strncat(text, " ", sizeof text - strlen(text) - 1);
			strncat(text, argv[i], sizeof text - strlen(text) - 1);
		}
		return cmd_simple("do", text);
	}
	if (!strcmp(cmd, "reload"))
		return cmd_simple("reload", NULL);
	if (!strcmp(cmd, "enroll")) {
		cJSON *a = call_kv("enroll", NULL, NULL, 300000);
		int rc = a && strcmp(str(a, "type"), "error") ? 0 : 1;

		if (a)
			fprintf(rc ? stderr : stdout, "%s\n", str(a, "msg"));
		cJSON_Delete(a);
		return rc;
	}
	if (!strcmp(cmd, "watch"))
		return cmd_watch(0);
	if (!strcmp(cmd, "bar"))
		return cmd_watch(1);
	if (!strcmp(cmd, "record")) {
		int n = 50, i = 2;

		if (argc > 3 && !strcmp(argv[2], "-n")) {
			n = atoi(argv[3]);
			i = 4;
		}
		if (i >= argc || n < 1) {
			usage();
			return 2;
		}
		return cmd_record(n, argv[i]);
	}
	if (!strcmp(cmd, "bench") && argc > 2) {
		char *av[6] = {"ardai-voiced", "--bench", argv[2], NULL, NULL, NULL};

		if (argc > 3) {
			av[3] = "--out";
			av[4] = argv[3];
		}
		execvp("ardai-voiced", av);
		fprintf(stderr, "ardai-voice: cannot run ardai-voiced: %s\n", strerror(errno));
		return 1;
	}
	usage();
	return 2;
}
