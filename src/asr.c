#include "asr.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "text.h"

#ifdef HAVE_WHISPER
#include <ggml-backend.h>
#include <whisper.h>
#endif
#ifdef HAVE_SHERPA
#include <sherpa-onnx/c-api/c-api.h>
#endif

struct asr {
	int engine; /* ASR_WHISPERCPP / ASR_SHERPA */
	int threads;
	int gpu;
	char name[CONF_PATH + 64];
#ifdef HAVE_WHISPER
	struct whisper_context *w;
#endif
#ifdef HAVE_SHERPA
	const SherpaOnnxOfflineRecognizer *rec[3]; /* by language: tr, en, auto */
	char sdir[CONF_PATH];
	char provider[16];
#endif
};

int
asr_is_hallucination(const char *text)
{
	/* the subtitles and outros Whisper learned from video; folded, as the whole text */
	static const char *const bad[] = {
		"altyazı m k", "altyazı mk", "izlediğiniz için teşekkür ederim",
		"izlediğiniz için teşekkürler", "abone olmayı unutmayın",
		"videoyu beğenmeyi ve abone olmayı unutmayın", "thank you for watching",
		"thanks for watching", "subtitles by the amara org community", "you",
		"teşekkür ederim", "teşekkürler", "müzik", "music", NULL};
	char f[256];

	text_fold(text, f, sizeof f);
	if (!*f)
		return 1;
	for (int i = 0; bad[i]; i++)
		if (!strcmp(f, bad[i]))
			return 1;
	return 0;
}

#ifdef HAVE_WHISPER
static void
quiet_log(enum ggml_log_level level, const char *text, void *ud)
{
	if (level >= GGML_LOG_LEVEL_WARN)
		fputs(text, stderr);
}
#endif

struct asr *
asr_open(const struct conf *c, char *err, size_t errlen)
{
	struct asr *a = calloc(1, sizeof *a);
	char path[CONF_PATH];
	int engine = c->asr;

	(void)path; /* unused when built without whisper.cpp */
	if (!a)
		return NULL;
	a->threads = c->asr_threads;
	if (engine == ASR_AUTO) {
#ifdef HAVE_WHISPER
		conf_model_path(c, c->whisper_model, path, sizeof path);
		engine = access(path, R_OK) == 0 ? ASR_WHISPERCPP : ASR_SHERPA;
#else
		engine = ASR_SHERPA;
#endif
	}
	a->engine = engine;
	if (engine == ASR_WHISPERCPP) {
#ifdef HAVE_WHISPER
		struct whisper_context_params cp = whisper_context_default_params();

		whisper_log_set(quiet_log, NULL);
		cp.use_gpu = c->whisper_gpu;
		cp.flash_attn = c->whisper_gpu;
		conf_model_path(c, c->whisper_model, path, sizeof path);
		a->w = whisper_init_from_file_with_params(path, cp);
		if (!a->w) {
			snprintf(err, errlen, "whisper.cpp cannot load %s", path);
			free(a);
			return NULL;
		}
		/* use_gpu is only a wish: a whisper.cpp built without CUDA runs on the CPU */
		a->gpu = c->whisper_gpu &&
			 ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU) != NULL;
		snprintf(a->name, sizeof a->name, "whisper.cpp %s%s",
			 strrchr(path, '/') ? strrchr(path, '/') + 1 : path, a->gpu ? " (gpu)" : " (cpu)");
		return a;
#else
		snprintf(err, errlen, "asr=whispercpp, but ardai-voice was built without whisper.cpp");
		free(a);
		return NULL;
#endif
	}
#ifdef HAVE_SHERPA
	conf_model_path(c, c->sherpa_asr, a->sdir, sizeof a->sdir);
	snprintf(a->provider, sizeof a->provider, "%s", c->asr_provider);
	a->gpu = !strcmp(a->provider, "cuda");
	snprintf(a->name, sizeof a->name, "sherpa-onnx %s (%s)",
		 strrchr(a->sdir, '/') ? strrchr(a->sdir, '/') + 1 : a->sdir, a->provider);
	/* the recognizer for the configured language now, others when first asked */
	{
		char e[CONF_PATH + 64];

		if (access(a->sdir, R_OK) != 0) {
			snprintf(e, sizeof e, "no speech recognition model at %s", a->sdir);
			snprintf(err, errlen, "%s", e);
			free(a);
			return NULL;
		}
	}
	return a;
#else
	snprintf(err, errlen, "ardai-voice was built without sherpa-onnx and without whisper.cpp");
	free(a);
	return NULL;
#endif
}

void
asr_free(struct asr *a)
{
	if (!a)
		return;
#ifdef HAVE_WHISPER
	if (a->w)
		whisper_free(a->w);
#endif
#ifdef HAVE_SHERPA
	for (int i = 0; i < 3; i++)
		if (a->rec[i])
			SherpaOnnxDestroyOfflineRecognizer(a->rec[i]);
#endif
	free(a);
}

const char *
asr_name(const struct asr *a)
{
	return a->name;
}

int
asr_on_gpu(const struct asr *a)
{
	return a->gpu;
}

/* the starts of the words of s, at most max */
static int
split_words(char *s, char **w, int max)
{
	int n = 0;
	char *p = s;

	while (*p && n < max) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		w[n++] = p;
		while (*p && *p != ' ')
			p++;
	}
	return n;
}

static int
same_word(const char *a, const char *b)
{
	/* "olacak?" and "olacak." are the same word; case does not matter */
	while (*a && *a != ' ' && *b && *b != ' ') {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			break;
		a++, b++;
	}
	while (*a && *a != ' ' && ispunct((unsigned char)*a))
		a++;
	while (*b && *b != ' ' && ispunct((unsigned char)*b))
		b++;
	return (!*a || *a == ' ') && (!*b || *b == ' ');
}

void
asr_drop_repeats(char *s)
{
	char buf[4096], *w[512];
	int n, i, k, len;

	snprintf(buf, sizeof buf, "%s", s);
	n = split_words(buf, w, 512);
	/* a phrase of 3+ words said again right after itself, or of 2 words three times:
	 * people don't, a decoder stuck in a loop does */
	for (len = 2; len <= n / 2; len++)
		for (i = 0; i + 2 * len <= n; i++) {
			int run = 1, end;

			for (k = 0; k < len && same_word(w[i + k], w[i + len + k]); k++)
				;
			if (k < len)
				continue;
			end = i + 2 * len;
			run = 2;
			while (end + len <= n) {
				for (k = 0; k < len && same_word(w[i + k], w[end + k]); k++)
					;
				if (k < len)
					break;
				end += len;
				run++;
			}
			if (len == 2 && run < 3)
				continue;
			/* a cut-off start of the phrase after the run goes too */
			for (k = 0; end + k < n && k < len && same_word(w[i + k], w[end + k]); k++)
				;
			if (end + k == n)
				end = n;
			/* keep words [0, i + len) and [end, n) */
			{
				char out[4096];
				size_t o = 0;

				for (k = 0; k < n; k++) {
					const char *p;

					if (k >= i + len && k < end)
						continue;
					for (p = w[k]; *p && *p != ' ' && o + 2 < sizeof out; p++)
						out[o++] = *p;
					out[o++] = ' ';
				}
				while (o && out[o - 1] == ' ')
					o--;
				out[o] = 0;
				strcpy(s, out);
			}
			return;
		}
}

static void
clean(char *s)
{
	/* leading spaces Whisper puts before each segment, and spaces at the end */
	char *p = s;
	size_t l;

	while (isspace((unsigned char)*p))
		p++;
	memmove(s, p, strlen(p) + 1);
	l = strlen(s);
	while (l && isspace((unsigned char)s[l - 1]))
		s[--l] = 0;
}

#ifdef HAVE_SHERPA
/* "prefix" files in the folder: large-v3-encoder.int8.onnx or encoder.int8.onnx ... */
static int
find(const char *dir, const char *what, char *out, size_t n)
{
	static const char *const pre[] = {"large-v3-turbo-", "large-v3-", "turbo-", "medium-",
					  "small-", "base-", "tiny-", "", NULL};
	static const char *const suf[] = {".int8.onnx", ".onnx", ".txt", NULL};

	for (int i = 0; pre[i]; i++)
		for (int k = 0; suf[k]; k++) {
			snprintf(out, n, "%s/%s%s%s", dir, pre[i], what, suf[k]);
			if (access(out, R_OK) == 0)
				return 0;
		}
	return -1;
}

static const SherpaOnnxOfflineRecognizer *
sherpa_rec(struct asr *a, const char *lang, char *err, size_t errlen)
{
	int li = !strcmp(lang, "tr") ? 0 : !strcmp(lang, "en") ? 1 : 2;
	SherpaOnnxOfflineRecognizerConfig c;
	char enc[CONF_PATH + 64], dec[CONF_PATH + 64], tok[CONF_PATH + 64];

	if (a->rec[li])
		return a->rec[li];
	if (find(a->sdir, "encoder", enc, sizeof enc) < 0 ||
	    find(a->sdir, "decoder", dec, sizeof dec) < 0 ||
	    find(a->sdir, "tokens", tok, sizeof tok) < 0) {
		snprintf(err, errlen, "%s has no Whisper encoder, decoder and tokens", a->sdir);
		return NULL;
	}
	memset(&c, 0, sizeof c);
	c.model_config.whisper.encoder = enc;
	c.model_config.whisper.decoder = dec;
	c.model_config.whisper.language = li == 2 ? "" : lang;
	c.model_config.whisper.task = "transcribe";
	c.model_config.whisper.tail_paddings = -1;
	/* as above for whisper.cpp: without segment timestamps turbo repeats itself */
	c.model_config.whisper.enable_segment_timestamps = 1;
	c.model_config.tokens = tok;
	c.model_config.num_threads = a->threads;
	c.model_config.provider = a->provider;
	c.decoding_method = "greedy_search";
	a->rec[li] = SherpaOnnxCreateOfflineRecognizer(&c);
	if (!a->rec[li])
		snprintf(err, errlen, "sherpa-onnx cannot load %s", enc);
	return a->rec[li];
}
#endif

int
asr_run(struct asr *a, const float *pcm, size_t n, const char *lang, const char *prompt,
	char *out, size_t cap, char *lang_out, size_t lang_cap, char *err, size_t errlen)
{
	if (!cap)
		return -1;
	out[0] = 0;
	if (lang_out && lang_cap)
		snprintf(lang_out, lang_cap, "%s", strcmp(lang, "auto") ? lang : "");
#ifdef HAVE_WHISPER
	if (a->engine == ASR_WHISPERCPP) {
		struct whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
		size_t len = 0;
		int segs;

		p.n_threads = a->threads;
		p.language = strcmp(lang, "auto") ? lang : "auto";
		p.detect_language = 0;
		p.translate = 0;
		p.no_context = 1;
		/* with timestamps Whisper ends a segment where the speech ends; without them
		 * turbo can read the same sentence again and again */
		p.no_timestamps = 0;
		p.single_segment = 0;
		p.print_progress = 0;
		p.print_realtime = 0;
		p.print_special = 0;
		p.print_timestamps = 0;
		p.suppress_blank = 1;
		p.suppress_nst = 1;
		/* the default fallback: a decode that repeats itself is tried again warmer */
		p.temperature_inc = 0.2f;
		p.initial_prompt = prompt && *prompt ? prompt : NULL;
		if (whisper_full(a->w, p, pcm, (int)n) != 0) {
			snprintf(err, errlen, "whisper.cpp failed");
			return -1;
		}
		segs = whisper_full_n_segments(a->w);
		for (int i = 0; i < segs; i++) {
			const char *t = whisper_full_get_segment_text(a->w, i);

			/* a segment Whisper itself thinks is silence */
			if (whisper_full_get_segment_no_speech_prob(a->w, i) > 0.8f)
				continue;
			if (t && len + strlen(t) + 1 < cap) {
				memcpy(out + len, t, strlen(t));
				len += strlen(t);
				out[len] = 0;
			}
		}
		if (lang_out && lang_cap) {
			int id = whisper_full_lang_id(a->w);

			if (id >= 0)
				snprintf(lang_out, lang_cap, "%s", whisper_lang_str(id));
		}
		clean(out);
		asr_drop_repeats(out);
		if (asr_is_hallucination(out))
			out[0] = 0;
		return 0;
	}
#endif
#ifdef HAVE_SHERPA
	{
		const SherpaOnnxOfflineRecognizer *r = sherpa_rec(a, lang, err, errlen);
		const SherpaOnnxOfflineStream *s;
		const SherpaOnnxOfflineRecognizerResult *res;

		if (!r)
			return -1;
		s = SherpaOnnxCreateOfflineStream(r);
		/* sherpa-onnx stops a decode at 6 tokens a second against loops; Turkish words
		 * take several tokens each, so fast speech was cut. asr_drop_repeats guards loops */
		SherpaOnnxOfflineStreamSetOption(s, "max_tokens_per_second", "20");
		SherpaOnnxAcceptWaveformOffline(s, 16000, pcm, (int32_t)n);
		SherpaOnnxDecodeOfflineStream(r, s);
		res = SherpaOnnxGetOfflineStreamResult(s);
		snprintf(out, cap, "%s", res && res->text ? res->text : "");
		if (res && res->lang && *res->lang && lang_out && lang_cap) {
			/* "<|tr|>" or "tr" */
			const char *l = res->lang;
			size_t k = 0;

			while (*l && k + 1 < lang_cap) {
				if (isalpha((unsigned char)*l))
					lang_out[k++] = *l;
				l++;
			}
			lang_out[k] = 0;
		}
		SherpaOnnxDestroyOfflineRecognizerResult(res);
		SherpaOnnxDestroyOfflineStream(s);
		clean(out);
		asr_drop_repeats(out);
		if (asr_is_hallucination(out))
			out[0] = 0;
		return 0;
	}
#else
	snprintf(err, errlen, "no speech recognition engine");
	return -1;
#endif
}
