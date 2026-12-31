#include "spk.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef HAVE_SHERPA
#include <sherpa-onnx/c-api/c-api.h>
#endif

#define RATE 16000

struct spk {
#ifdef HAVE_SHERPA
	const SherpaOnnxSpeakerEmbeddingExtractor *ex;
#endif
	int dim;
};

static void
normalize(float *v, int dim)
{
	double s = 0;

	for (int i = 0; i < dim; i++)
		s += (double)v[i] * v[i];
	s = sqrt(s);
	if (s > 0)
		for (int i = 0; i < dim; i++)
			v[i] = (float)(v[i] / s);
}

struct spk *
spk_open(const char *model, const char *provider, int threads, char *err, size_t errlen)
{
#ifdef HAVE_SHERPA
	SherpaOnnxSpeakerEmbeddingExtractorConfig c;
	struct spk *s;

	if (access(model, R_OK) < 0) {
		snprintf(err, errlen, "speaker model %s: %s (ardai-voice-models)", model,
			 strerror(errno));
		return NULL;
	}
	memset(&c, 0, sizeof c);
	c.model = model;
	c.num_threads = threads > 0 ? threads : 1;
	c.provider = provider && *provider ? provider : "cpu";
	s = calloc(1, sizeof *s);
	if (!s) {
		snprintf(err, errlen, "out of memory");
		return NULL;
	}
	s->ex = SherpaOnnxCreateSpeakerEmbeddingExtractor(&c);
	if (!s->ex) {
		snprintf(err, errlen, "speaker model %s could not be loaded", model);
		free(s);
		return NULL;
	}
	s->dim = SherpaOnnxSpeakerEmbeddingExtractorDim(s->ex);
	return s;
#else
	snprintf(err, errlen, "built without sherpa-onnx");
	return NULL;
#endif
}

void
spk_free(struct spk *s)
{
	if (!s)
		return;
#ifdef HAVE_SHERPA
	SherpaOnnxDestroySpeakerEmbeddingExtractor(s->ex);
#endif
	free(s);
}

int
spk_dim(const struct spk *s)
{
	return s ? s->dim : 0;
}

int
spk_embed(struct spk *s, const float *pcm, size_t n, float *out)
{
#ifdef HAVE_SHERPA
	const SherpaOnnxOnlineStream *st;
	const float *v;
	int rc = -1;

	if (!s || n < RATE / 2)
		return -1;
	st = SherpaOnnxSpeakerEmbeddingExtractorCreateStream(s->ex);
	if (!st)
		return -1;
	SherpaOnnxOnlineStreamAcceptWaveform(st, RATE, pcm, (int32_t)n);
	SherpaOnnxOnlineStreamInputFinished(st);
	if (SherpaOnnxSpeakerEmbeddingExtractorIsReady(s->ex, st) &&
	    (v = SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(s->ex, st))) {
		memcpy(out, v, sizeof(float) * (size_t)s->dim);
		SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(v);
		normalize(out, s->dim);
		rc = 0;
	}
	SherpaOnnxDestroyOnlineStream(st);
	return rc;
#else
	(void)s, (void)pcm, (void)n, (void)out;
	return -1;
#endif
}

float
spk_cos(const float *a, const float *b, int dim)
{
	double d = 0, na = 0, nb = 0;

	for (int i = 0; i < dim; i++) {
		d += (double)a[i] * b[i];
		na += (double)a[i] * a[i];
		nb += (double)b[i] * b[i];
	}
	if (na <= 0 || nb <= 0)
		return -1;
	return (float)(d / sqrt(na * nb));
}

static int
cmpf(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : x > y;
}

static int
mean_of(const float *vecs, const unsigned char *keep, int nvec, int dim, float *mean)
{
	int k = 0;

	memset(mean, 0, sizeof(float) * (size_t)dim);
	for (int i = 0; i < nvec; i++) {
		if (!keep[i])
			continue;
		for (int j = 0; j < dim; j++)
			mean[j] += vecs[(size_t)i * dim + j];
		k++;
	}
	if (k)
		normalize(mean, dim);
	return k;
}

int
spk_profile(const float *vecs, int nvec, int dim, float drop, float *mean, float *stats)
{
	unsigned char *keep = malloc((size_t)(nvec > 0 ? nvec : 1));
	float *c = malloc(sizeof(float) * (size_t)(nvec > 0 ? nvec : 1));
	int k = 0;

	if (!keep || !c || nvec < 3 || dim < 1) {
		free(keep);
		free(c);
		return -1;
	}
	memset(keep, 1, (size_t)nvec);
	mean_of(vecs, keep, nvec, dim, mean);
	for (int i = 0; i < nvec; i++)
		if (spk_cos(vecs + (size_t)i * dim, mean, dim) < drop)
			keep[i] = 0;
	if (mean_of(vecs, keep, nvec, dim, mean) >= 3) {
		for (int i = 0; i < nvec; i++)
			if (keep[i])
				c[k++] = spk_cos(vecs + (size_t)i * dim, mean, dim);
		qsort(c, (size_t)k, sizeof *c, cmpf);
		if (stats) {
			stats[0] = c[0];
			stats[1] = c[k / 2];
		}
	} else {
		k = -1;
	}
	free(keep);
	free(c);
	return k;
}

int
spk_save(const char *path, const float *v, int dim, int nclips)
{
	char tmp[1024];
	int fd;
	FILE *f;

	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0 || !(f = fdopen(fd, "w"))) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	fprintf(f, "AVSPK1 %d %d\n", dim, nclips);
	for (int i = 0; i < dim; i++)
		fprintf(f, "%.7g\n", v[i]);
	if (fclose(f) != 0) {
		unlink(tmp);
		return -1;
	}
	return rename(tmp, path);
}

int
spk_load(const char *path, float **v, int *dim, char *err, size_t errlen)
{
	FILE *f = fopen(path, "r");
	int d, nc;
	float *x;

	*v = NULL;
	if (!f) {
		snprintf(err, errlen, "%s: %s", path, strerror(errno));
		return -1;
	}
	if (fscanf(f, "AVSPK1 %d %d", &d, &nc) != 2 || d < 16 || d > 4096) {
		snprintf(err, errlen, "%s: not a speaker profile", path);
		fclose(f);
		return -1;
	}
	x = malloc(sizeof(float) * (size_t)d);
	if (!x) {
		fclose(f);
		snprintf(err, errlen, "out of memory");
		return -1;
	}
	for (int i = 0; i < d; i++)
		if (fscanf(f, "%f", &x[i]) != 1) {
			snprintf(err, errlen, "%s: cut short", path);
			free(x);
			fclose(f);
			return -1;
		}
	fclose(f);
	normalize(x, d);
	*v = x;
	*dim = d;
	return 0;
}
