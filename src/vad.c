#include "vad.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ort.h"

#define CTX 64 /* Silero v5 context samples */

struct vad {
	struct ort_model *m;
	int v5;               /* inputs (input, state, sr), else (x, h, c) */
	float state[2 * 128]; /* v5: [2,1,128] */
	float h[2 * 64], c[2 * 64];
	float ctx[CTX];
	char err[200];
};

struct vad *
vad_open(const char *model, char *err, size_t errlen)
{
	struct vad *v = calloc(1, sizeof *v);
	const char *n0;

	if (!v)
		return NULL;
	v->m = ort_load(model, "cpu", 1, err, errlen);
	if (!v->m) {
		free(v);
		return NULL;
	}
	n0 = ort_input_name(v->m, 0);
	if (ort_num_inputs(v->m) == 3 && !strcmp(n0, "input")) {
		v->v5 = 1;
	} else if (ort_num_inputs(v->m) != 3 || strcmp(n0, "x")) {
		snprintf(err, errlen, "%s is not a Silero VAD model", model);
		vad_free(v);
		return NULL;
	}
	return v;
}

void
vad_free(struct vad *v)
{
	if (!v)
		return;
	ort_free(v->m);
	free(v);
}

void
vad_reset(struct vad *v)
{
	memset(v->state, 0, sizeof v->state);
	memset(v->h, 0, sizeof v->h);
	memset(v->c, 0, sizeof v->c);
	memset(v->ctx, 0, sizeof v->ctx);
}

float
vad_prob(struct vad *v, const float *frame)
{
	float p = -1.0f;

	if (v->v5) {
		float x[CTX + VAD_FRAME];
		int64_t xs[2] = {1, CTX + VAD_FRAME}, ss[3] = {2, 1, 128}, rs[1] = {1};
		int64_t sr = 16000;
		struct ort_in in[3] = {{x, xs, 2}, {v->state, ss, 3}, {&sr, rs, 0}};
		float st[2 * 128];
		struct ort_out out[2] = {{.data = &p, .cap = 1}, {.data = st, .cap = 256}};

		memcpy(x, v->ctx, sizeof v->ctx);
		memcpy(x + CTX, frame, sizeof(float) * VAD_FRAME);
		if (ort_run(v->m, in, 3, out, 2, v->err, sizeof v->err) < 0)
			return -1.0f;
		memcpy(v->state, st, sizeof st);
		memcpy(v->ctx, frame + VAD_FRAME - CTX, sizeof v->ctx);
	} else {
		int64_t xs[2] = {1, VAD_FRAME}, hs[3] = {2, 1, 64};
		struct ort_in in[3] = {{frame, xs, 2}, {v->h, hs, 3}, {v->c, hs, 3}};
		float h[128], c[128];
		struct ort_out out[3] = {
			{.data = &p, .cap = 1}, {.data = h, .cap = 128}, {.data = c, .cap = 128}};

		if (ort_run(v->m, in, 3, out, 3, v->err, sizeof v->err) < 0)
			return -1.0f;
		memcpy(v->h, h, sizeof h);
		memcpy(v->c, c, sizeof c);
	}
	return p;
}
