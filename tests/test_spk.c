/* the speaker gate's profile maths and file (no model needed) */
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

#include "spk.h"
#include "t.h"

#define DIM 32

/* a unit vector near axis k, nudged by a small deterministic noise */
static void
near(float *v, int k, unsigned seed, float noise)
{
	double s = 0;

	for (int i = 0; i < DIM; i++) {
		seed = seed * 1103515245u + 12345u;
		v[i] = (i == k ? 1.0f : 0.0f) + noise * (((seed >> 8) & 0xffff) / 65535.0f - 0.5f);
		s += (double)v[i] * v[i];
	}
	for (int i = 0; i < DIM; i++)
		v[i] = (float)(v[i] / sqrt(s));
}

static void
profile(void)
{
	float vecs[12 * DIM], mean[DIM], st[2], probe[DIM];
	int kept;

	/* ten clips of the owner (axis 0) and two of someone else (axis 5) */
	for (int i = 0; i < 10; i++)
		near(vecs + i * DIM, 0, 100u + (unsigned)i, 0.4f);
	near(vecs + 10 * DIM, 5, 7u, 0.4f);
	near(vecs + 11 * DIM, 5, 9u, 0.4f);
	kept = spk_profile(vecs, 12, DIM, 0.35f, mean, st);
	CHECK(kept == 10); /* the other voice is dropped */
	CHECK(st[0] > 0.6f && st[1] >= st[0]);
	near(probe, 0, 999u, 0.4f);
	CHECK(spk_cos(probe, mean, DIM) > 0.8f);
	near(probe, 5, 998u, 0.4f);
	CHECK(spk_cos(probe, mean, DIM) < 0.3f);
	CHECK(spk_profile(vecs, 2, DIM, 0.35f, mean, st) < 0); /* too few */
}

static void
file(void)
{
	char path[] = "/tmp/ardai-voice-spk-XXXXXX", err[300];
	float v[DIM], *back;
	int fd = mkstemp(path), dim;
	FILE *f;

	CHECK(fd >= 0);
	close(fd);
	near(v, 3, 1u, 0.2f);
	CHECK(spk_save(path, v, DIM, 10) == 0);
	CHECK(spk_load(path, &back, &dim, err, sizeof err) == 0 && dim == DIM);
	CHECK(spk_cos(v, back, DIM) > 0.9999f);
	free(back);
	f = fopen(path, "w");
	fputs("not a profile\n", f);
	fclose(f);
	CHECK(spk_load(path, &back, &dim, err, sizeof err) < 0 && back == NULL);
	unlink(path);
}

int
main(void)
{
	RUN(profile);
	RUN(file);
	DONE();
}
