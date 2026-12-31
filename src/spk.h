#pragma once

#include <stddef.h>

/*
 * The speaker gate: is it the owner who is speaking?
 *
 * A speaker embedding model (sherpa-onnx, default wespeaker CAM++ trained on VoxCeleb)
 * turns a stretch of speech into a vector. The owner's profile is the mean of the
 * vectors of their own clips (ardai-voice enroll). A turn passes when the cosine
 * between its vector and the profile reaches the threshold.
 *
 * The profile holds numbers only, no audio: DATA/speaker/owner.emb, mode 0600.
 * It never leaves the PC.
 */

struct spk;

/* model: an .onnx file; provider cpu | cuda. NULL on error (err set) */
struct spk *spk_open(const char *model, const char *provider, int threads, char *err,
		     size_t errlen);
void spk_free(struct spk *s);
int spk_dim(const struct spk *s);
/*
 * The vector of 16 kHz mono speech (at least 0.5 s), L2-normalized, into out (spk_dim
 * floats): 0 / -1 (too short, or the model failed).
 */
int spk_embed(struct spk *s, const float *pcm, size_t n, float *out);

/* ---- profiles (no model needed) ---- */

/* cosine of two vectors of dim floats (both normalized: their dot product) */
float spk_cos(const float *a, const float *b, int dim);

/*
 * The owner's profile from clip vectors: their mean, then once more without the clips
 * that sit far from it (cosine below drop: someone else's voice among the clips).
 * mean gets dim floats, normalized. Returns how many clips were kept, -1 when fewer
 * than 3 remain. stats (may be NULL): [0] lowest and [1] median cosine of the kept
 * clips to the profile.
 */
int spk_profile(const float *vecs, int nvec, int dim, float drop, float *mean, float *stats);

/* "AVSPK1 dim n_clips\n" then dim floats, one per line. 0 / -1 (errno) */
int spk_save(const char *path, const float *v, int dim, int nclips);
/* malloc'd vector into *v; 0 / -1 (err set) */
int spk_load(const char *path, float **v, int *dim, char *err, size_t errlen);
