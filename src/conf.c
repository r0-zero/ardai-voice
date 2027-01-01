#include "conf.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define S(dst, v) snprintf((dst), sizeof(dst), "%s", (v))

void
conf_defaults(struct conf *c)
{
	memset(c, 0, sizeof *c);
	S(c->models, "/data/models/voice");
	S(c->data, "/data/ardai/voice");
	S(c->vad_model, "silero_vad.onnx");
	c->vad_on = 0.5f;
	c->vad_off = 0.35f;
	c->end_silence = 480;
	c->max_turn = 20000;
	c->listen_wait = 6000;
	c->followup = 6000;

	c->wake = WAKE_AUTO;
	S(c->wake_model, "/data/ardai/voice/wakeword/ardai.onnx");
	S(c->oww_melspec, "openwakeword/melspectrogram.onnx");
	S(c->oww_embedding, "openwakeword/embedding_model.onnx");
	c->wake_threshold = 0.5f;
	c->wake_threshold_speaking = 0.8f;
	c->wake_confirm = CONFIRM_AUTO;
	c->keep_wake_clips = 1;
	/* what ASR writes for the name; "arda" (a person's name) on purpose is not here */
	const char *ww[] = {"ardai", "ardaı", "arday", "ardaay", "ar dai", "ard ai", "arda i",
			    "ardaii"};
	for (size_t i = 0; i < sizeof ww / sizeof ww[0]; i++)
		S(c->wake_words[c->nwake_words++], ww[i]);
	const char *sw[] = {"dur", "sus", "kes", "yeter", "tamam", "stop", "durdur", "sessiz ol"};
	for (size_t i = 0; i < sizeof sw / sizeof sw[0]; i++)
		S(c->stop_words[c->nstop_words++], sw[i]);

	c->asr = ASR_AUTO;
	S(c->whisper_model, "ggml-large-v3-turbo.bin");
	c->whisper_gpu = 1;
	S(c->sherpa_asr, "sherpa-onnx-whisper-turbo");
	S(c->asr_provider, "cpu");
	S(c->language, "tr");
	S(c->asr_prompt, "ardai, phyOS, pdwm, pdwmbar, physettings, Claude, commit, branch");
	c->asr_threads = 4;
	c->asr_unload_after = 10;

	c->tts = TTS_SUPERTONIC;
	S(c->tts_model, "sherpa-onnx-supertonic-3-tts-int8-2026-05-11");
	S(c->tts_voice_tr, "vits-piper-tr_TR-dfki-medium");
	S(c->tts_voice_en, "vits-piper-en_US-lessac-medium");
	S(c->tts_provider, "cpu");
	c->tts_sid = 0;
	c->tts_speed = 1.05f;
	c->tts_steps = 5;
	c->tts_threads = 2;

	c->fast = 1;
	S(c->fast_url, "http://127.0.0.1:8080");
	c->fast_max_tokens = 220;

	c->new_conversation = 0;
	c->barge = BARGE_WAKE;
	c->earcon = 1;
	c->max_spoken = 1200;
	S(c->speak_lang, "tr");

	c->start_mode = 0; /* VMODE_WAKE */
	c->command_idle = 0;
	c->command_earcon = 1;
	c->speaker_gate = GATE_AUTO;
	S(c->speaker_model, "wespeaker_en_voxceleb_CAM++.onnx");
	S(c->speaker_provider, "cpu");
	c->speaker_threshold = 0.55f;
	c->voice_approve = 1;
	c->speaker_threshold_approve = 0.65f;
	c->approve_listen = 45;
	c->approve_factor_unavailable = 0;
	c->approve_factor_timeout = 40;
}

const char *
conf_file(void)
{
	static char path[CONF_PATH];
	const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");

	if (x && *x)
		snprintf(path, sizeof path, "%s/phyos/ardai-voice/voice.conf", x);
	else
		snprintf(path, sizeof path, "%s/.config/phyos/ardai-voice/voice.conf",
			 h && *h ? h : "/tmp");
	return path;
}

void
conf_model_path(const struct conf *c, const char *name, char *out, size_t n)
{
	if (name[0] == '/' || !c->models[0])
		snprintf(out, n, "%s", name);
	else
		snprintf(out, n, "%s/%s", c->models, name);
}

static char *
trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		s++;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

/* a ~ at the start is the home folder */
static void
path_set(char *dst, size_t n, const char *v)
{
	const char *h = getenv("HOME");

	if (v[0] == '~' && (v[1] == '/' || !v[1]) && h)
		snprintf(dst, n, "%s%s", h, v + 1);
	else
		snprintf(dst, n, "%s", v);
}

static int
num(const char *v, double lo, double hi, double *out)
{
	char *end;
	double d;

	errno = 0;
	d = strtod(v, &end);
	if (errno || end == v || *trim(end) || d < lo || d > hi)
		return -1;
	*out = d;
	return 0;
}

static int
boolean(const char *v, int *out)
{
	if (!strcmp(v, "1") || !strcmp(v, "yes") || !strcmp(v, "on") || !strcmp(v, "true"))
		*out = 1;
	else if (!strcmp(v, "0") || !strcmp(v, "no") || !strcmp(v, "off") || !strcmp(v, "false"))
		*out = 0;
	else
		return -1;
	return 0;
}

/* "a, b, c" into words */
static int
words(const char *v, char (*w)[64], int max)
{
	char buf[CONF_TEXT], *save, *t;
	int n = 0;

	snprintf(buf, sizeof buf, "%s", v);
	for (t = strtok_r(buf, ",", &save); t && n < max; t = strtok_r(NULL, ",", &save))
		if (*(t = trim(t)))
			snprintf(w[n++], 64, "%s", t);
	return n;
}

static int
pick(const char *v, const char *const *names, int *out)
{
	for (int i = 0; names[i]; i++)
		if (!strcmp(v, names[i])) {
			*out = i;
			return 0;
		}
	return -1;
}

static int
set(struct conf *c, const char *k, const char *v)
{
	static const char *const wake_names[] = {"auto", "oww", "asr", "off", NULL};
	static const char *const asr_names[] = {"auto", "whispercpp", "sherpa", NULL};
	static const char *const tts_names[] = {"supertonic", "piper", "command", "none", NULL};
	static const char *const barge_names[] = {"wake", "vad", "off", NULL};
	double d;

#define PATHKEY(name)                                    \
	if (!strcmp(k, #name)) {                         \
		path_set(c->name, sizeof c->name, v);    \
		return 0;                                \
	}
#define TEXTKEY(name)                                    \
	if (!strcmp(k, #name)) {                         \
		S(c->name, v);                           \
		return 0;                                \
	}
#define NUMKEY(name, lo, hi)                             \
	if (!strcmp(k, #name)) {                         \
		if (num(v, lo, hi, &d) < 0)              \
			return -1;                       \
		c->name = d;                             \
		return 0;                                \
	}
	PATHKEY(input)
	PATHKEY(output)
	PATHKEY(models)
	PATHKEY(data)
	PATHKEY(vad_model)
	NUMKEY(vad_on, 0.05, 0.99)
	NUMKEY(vad_off, 0.01, 0.99)
	NUMKEY(end_silence, 100, 5000)
	NUMKEY(max_turn, 2000, 120000)
	NUMKEY(listen_wait, 1000, 60000)
	NUMKEY(followup, 0, 60000)
	PATHKEY(wake_model)
	PATHKEY(oww_melspec)
	PATHKEY(oww_embedding)
	NUMKEY(wake_threshold, 0.01, 0.999)
	NUMKEY(wake_threshold_speaking, 0.01, 0.999)
	PATHKEY(whisper_model)
	PATHKEY(sherpa_asr)
	TEXTKEY(asr_provider)
	TEXTKEY(asr_prompt)
	NUMKEY(asr_threads, 1, 64)
	NUMKEY(asr_unload_after, 0, 1440)
	PATHKEY(tts_model)
	PATHKEY(tts_voice_tr)
	PATHKEY(tts_voice_en)
	TEXTKEY(tts_provider)
	NUMKEY(tts_sid, 0, 1000)
	NUMKEY(tts_speed, 0.5, 2.0)
	NUMKEY(tts_steps, 1, 32)
	NUMKEY(tts_threads, 1, 64)
	TEXTKEY(tts_command)
	PATHKEY(ardai_socket)
	TEXTKEY(fast_url)
	TEXTKEY(fast_model)
	NUMKEY(fast_max_tokens, 16, 4096)
	NUMKEY(max_spoken, 0, 100000)
	PATHKEY(commands)
	NUMKEY(command_idle, 0, 1440)
	PATHKEY(speaker_model)
	PATHKEY(speaker_profile)
	TEXTKEY(speaker_provider)
	NUMKEY(speaker_threshold, 0.05, 0.99)
	NUMKEY(speaker_threshold_approve, 0.05, 0.99)
	NUMKEY(approve_listen, 10, 300)
	TEXTKEY(approve_factor)
	NUMKEY(approve_factor_timeout, 5, 300)
#undef PATHKEY
#undef TEXTKEY
#undef NUMKEY
	if (!strcmp(k, "wake"))
		return pick(v, wake_names, &c->wake);
	if (!strcmp(k, "asr"))
		return pick(v, asr_names, &c->asr);
	if (!strcmp(k, "tts"))
		return pick(v, tts_names, &c->tts);
	if (!strcmp(k, "barge_in"))
		return pick(v, barge_names, &c->barge);
	if (!strcmp(k, "wake_confirm")) {
		static const char *const confirm_names[] = {"off", "late", "early", "auto", NULL};
		int b;

		if (boolean(v, &b) == 0) { /* 0 / 1 of older settings */
			c->wake_confirm = b ? CONFIRM_AUTO : CONFIRM_OFF;
			return 0;
		}
		return pick(v, confirm_names, &c->wake_confirm);
	}
	if (!strcmp(k, "keep_wake_clips"))
		return boolean(v, &c->keep_wake_clips);
	if (!strcmp(k, "whisper_gpu"))
		return boolean(v, &c->whisper_gpu);
	if (!strcmp(k, "new_conversation"))
		return boolean(v, &c->new_conversation);
	if (!strcmp(k, "fast"))
		return boolean(v, &c->fast);
	if (!strcmp(k, "earcon"))
		return boolean(v, &c->earcon);
	if (!strcmp(k, "voice_approve")) {
		static const char *const va_names[] = {"off", "auto", NULL};

		return pick(v, va_names, &c->voice_approve);
	}
	if (!strcmp(k, "approve_factor_unavailable")) {
		static const char *const fu_names[] = {"voice", "deny", NULL};

		return pick(v, fu_names, &c->approve_factor_unavailable);
	}
	if (!strcmp(k, "command_earcon"))
		return boolean(v, &c->command_earcon);
	if (!strcmp(k, "speaker_gate")) {
		static const char *const gate_names[] = {"auto", "on", "off", NULL};

		return pick(v, gate_names, &c->speaker_gate);
	}
	if (!strcmp(k, "start_mode")) {
		static const char *const start_names[] = {"wake", "command", NULL};

		return pick(v, start_names, &c->start_mode);
	}
	if (!strcmp(k, "wake_words")) {
		c->nwake_words = words(v, c->wake_words, CONF_MAX_WORDS);
		return c->nwake_words ? 0 : -1;
	}
	if (!strcmp(k, "stop_words")) {
		c->nstop_words = words(v, c->stop_words, CONF_MAX_WORDS);
		return 0;
	}
	if (!strcmp(k, "language")) {
		if (strcmp(v, "tr") && strcmp(v, "en") && strcmp(v, "auto"))
			return -1;
		S(c->language, v);
		return 0;
	}
	if (!strcmp(k, "speak_lang")) {
		if (strcmp(v, "tr") && strcmp(v, "en"))
			return -1;
		S(c->speak_lang, v);
		return 0;
	}
	return -2;
}

int
conf_load(struct conf *c, const char *path, char *err, size_t errlen)
{
	FILE *f;
	char line[2048], *k, *v, *eq;
	int ln = 0, rc;

	if (!path)
		path = conf_file();
	f = fopen(path, "r");
	if (!f) {
		if (errno == ENOENT)
			return 0;
		snprintf(err, errlen, "%s: %s", path, strerror(errno));
		return -1;
	}
	while (fgets(line, sizeof line, f)) {
		ln++;
		k = trim(line);
		if (!*k || *k == '#' || *k == ';')
			continue;
		eq = strchr(k, '=');
		if (!eq) {
			snprintf(err, errlen, "%s:%d: no '=' on the line", path, ln);
			fclose(f);
			return -1;
		}
		*eq = 0;
		v = trim(eq + 1);
		k = trim(k);
		rc = set(c, k, v);
		if (rc < 0) {
			snprintf(err, errlen, rc == -2 ? "%s:%d: unknown key %s"
						       : "%s:%d: bad value for %s",
				 path, ln, k);
			fclose(f);
			return -1;
		}
	}
	fclose(f);
	if (!c->fast)
		c->fast_url[0] = 0;
	if (c->vad_off >= c->vad_on) {
		snprintf(err, errlen, "%s: vad_off must be below vad_on", path);
		return -1;
	}
	return 0;
}
