#include "oww.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ort.h"

#define MEL_BINS 32
#define MEL_WIN 76       /* mel frames per embedding */
#define MEL_PER_STEP 8   /* mel frames one step adds */
#define RAW_KEEP (OWW_STEP + 480)
#define EMB 96
#define FEAT_MAX 120     /* embeddings kept, as in openWakeWord */
#define WARMUP 5         /* the first scores after a reset are 0 */

struct oww {
	struct ort_model *mel, *emb, *cls[OWW_MAX_MODELS];
	int frames[OWW_MAX_MODELS]; /* embeddings each classifier reads */
	float score[OWW_MAX_MODELS];
	int nmodels;
	float raw[RAW_KEEP];
	int raw_n;
	float melbuf[MEL_WIN][MEL_BINS];
	float feat[FEAT_MAX][EMB];
	int nfeat;
	int steps;
};

static int
mel_run(struct oww *o, const float *x, int n, float *out, size_t cap, int *frames, char *err,
	size_t errlen)
{
	int64_t shape[2] = {1, n};
	struct ort_in in = {x, shape, 2};
	struct ort_out ou = {.data = out, .cap = cap};
	size_t i;

	if (ort_run(o->mel, &in, 1, &ou, 1, err, errlen) < 0)
		return -1;
	*frames = (int)(ou.n / MEL_BINS);
	for (i = 0; i < ou.n; i++)
		out[i] = out[i] / 10.0f + 2.0f; /* openWakeWord's melspec_transform */
	return 0;
}

static int
emb_run(struct oww *o, const float (*win)[MEL_BINS], float *out, char *err, size_t errlen)
{
	int64_t shape[4] = {1, MEL_WIN, MEL_BINS, 1};
	struct ort_in in = {win, shape, 4};
	struct ort_out ou = {.data = out, .cap = EMB};

	if (ort_run(o->emb, &in, 1, &ou, 1, err, errlen) < 0)
		return -1;
	if (ou.n != EMB) {
		snprintf(err, errlen, "embedding model gave %zu values, not %d", ou.n, EMB);
		return -1;
	}
	return 0;
}

static void
feat_push(struct oww *o, const float *e)
{
	if (o->nfeat == FEAT_MAX) {
		memmove(o->feat[0], o->feat[1], sizeof o->feat[0] * (FEAT_MAX - 1));
		o->nfeat--;
	}
	memcpy(o->feat[o->nfeat++], e, sizeof o->feat[0]);
}

/* the start state of openWakeWord: mel frames of ones, embeddings of 4 s of quiet noise */
static int
prime(struct oww *o, char *err, size_t errlen)
{
	enum { N = 16000 * 4 };
	static float noise[N];
	float *mel, e[EMB];
	unsigned seed = 1;
	int frames, i, k;

	for (i = 0; i < MEL_WIN; i++)
		for (k = 0; k < MEL_BINS; k++)
			o->melbuf[i][k] = 1.0f;
	for (i = 0; i < N; i++) {
		seed = seed * 1103515245u + 12345u;
		noise[i] = (float)((int)((seed >> 16) % 2000) - 1000);
	}
	mel = malloc(sizeof(float) * MEL_BINS * 512);
	if (!mel)
		return -1;
	if (mel_run(o, noise, N, mel, MEL_BINS * 512, &frames, err, errlen) < 0) {
		free(mel);
		return -1;
	}
	o->nfeat = 0;
	for (i = 0; i + MEL_WIN <= frames; i += MEL_PER_STEP) {
		if (emb_run(o, (const float (*)[MEL_BINS])(mel + (size_t)i * MEL_BINS), e, err,
			    errlen) < 0) {
			free(mel);
			return -1;
		}
		feat_push(o, e);
	}
	free(mel);
	o->raw_n = 0;
	o->steps = 0;
	memset(o->score, 0, sizeof o->score);
	return 0;
}

struct oww *
oww_open(const char *melspec, const char *embedding, const char *provider, char *err,
	 size_t errlen)
{
	struct oww *o = calloc(1, sizeof *o);

	if (!o)
		return NULL;
	o->mel = ort_load(melspec, provider, 1, err, errlen);
	if (o->mel)
		o->emb = ort_load(embedding, provider, 1, err, errlen);
	if (!o->emb || prime(o, err, errlen) < 0) {
		oww_free(o);
		return NULL;
	}
	return o;
}

void
oww_free(struct oww *o)
{
	int i;

	if (!o)
		return;
	ort_free(o->mel);
	ort_free(o->emb);
	for (i = 0; i < o->nmodels; i++)
		ort_free(o->cls[i]);
	free(o);
}

int
oww_add(struct oww *o, const char *classifier, char *err, size_t errlen)
{
	int64_t dims[8];
	int rank;
	struct ort_model *m;

	if (o->nmodels == OWW_MAX_MODELS) {
		snprintf(err, errlen, "at most %d wake word models", OWW_MAX_MODELS);
		return -1;
	}
	m = ort_load(classifier, "cpu", 1, err, errlen);
	if (!m)
		return -1;
	rank = ort_input_shape(m, 0, dims, 8);
	if (rank != 3 || dims[2] != EMB || dims[1] < 1 || dims[1] > FEAT_MAX) {
		snprintf(err, errlen, "%s is not an openWakeWord classifier (input [1, N, %d])",
			 classifier, EMB);
		ort_free(m);
		return -1;
	}
	o->cls[o->nmodels] = m;
	o->frames[o->nmodels] = (int)dims[1];
	return o->nmodels++;
}

int
oww_models(const struct oww *o)
{
	return o->nmodels;
}

int
oww_feed(struct oww *o, const int16_t *x, char *err, size_t errlen)
{
	float mel[MEL_BINS * 16], e[EMB], s;
	int frames, i, keep;

	/* the last 480 samples of the step before, then this step */
	keep = o->raw_n < 480 ? o->raw_n : 480;
	memmove(o->raw, o->raw + o->raw_n - keep, sizeof(float) * keep);
	for (i = 0; i < OWW_STEP; i++)
		o->raw[keep + i] = (float)x[i];
	o->raw_n = keep + OWW_STEP;
	if (mel_run(o, o->raw, o->raw_n, mel, sizeof mel / sizeof mel[0], &frames, err, errlen) <
	    0)
		return -1;
	if (frames > MEL_WIN)
		frames = MEL_WIN;
	memmove(o->melbuf[0], o->melbuf[frames], sizeof o->melbuf[0] * (MEL_WIN - frames));
	memcpy(o->melbuf[MEL_WIN - frames], mel, sizeof o->melbuf[0] * frames);
	if (emb_run(o, (const float (*)[MEL_BINS])o->melbuf, e, err, errlen) < 0)
		return -1;
	feat_push(o, e);
	o->steps++;
	for (i = 0; i < o->nmodels; i++) {
		int n = o->frames[i] < o->nfeat ? o->frames[i] : o->nfeat;
		int64_t shape[3] = {1, o->frames[i], EMB};
		float in[FEAT_MAX * EMB];
		struct ort_in ti = {in, shape, 3};
		struct ort_out to = {.data = &s, .cap = 1};

		/* fewer embeddings than the classifier reads cannot happen after prime() */
		memcpy(in, o->feat[o->nfeat - n], sizeof(float) * EMB * n);
		if (ort_run(o->cls[i], &ti, 1, &to, 1, err, errlen) < 0)
			return -1;
		o->score[i] = o->steps <= WARMUP ? 0.0f : s;
	}
	return 0;
}

float
oww_score(const struct oww *o, int i)
{
	return i >= 0 && i < o->nmodels ? o->score[i] : 0.0f;
}

void
oww_reset(struct oww *o)
{
	char err[200];

	if (prime(o, err, sizeof err) < 0)
		fprintf(stderr, "ardai-voiced: wake word reset: %s\n", err);
}
