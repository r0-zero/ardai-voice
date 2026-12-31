#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * openWakeWord in C. The audio goes through two fixed models from the openWakeWord project
 * (melspectrogram.onnx and embedding_model.onnx, Apache-2.0); each wake word is a small
 * classifier on the last 16 (or so) embeddings, trained with tools/wakeword.
 *
 * Audio: 16 kHz mono int16, fed in steps of OWW_STEP samples (80 ms). Each step adds 8 mel
 * frames and one 96-value embedding; then every classifier gives a score in [0, 1].
 * This follows openwakeword/utils.py (AudioFeatures._streaming_features) step for step,
 * so a classifier scores the same here as in Python.
 */

#define OWW_STEP 1280
#define OWW_MAX_MODELS 4

struct oww;

/* provider: "cpu" or "cuda"; NULL on error (err set) */
struct oww *oww_open(const char *melspec, const char *embedding, const char *provider,
		     char *err, size_t errlen);
void oww_free(struct oww *o);
/* adds a classifier: its index, or -1 (err set) */
int oww_add(struct oww *o, const char *classifier, char *err, size_t errlen);
int oww_models(const struct oww *o);
/* one step of audio: 0, or -1 when a model failed (err set) */
int oww_feed(struct oww *o, const int16_t *x, char *err, size_t errlen);
/* the score of classifier i after the last step (0 for the first 5 steps after a reset) */
float oww_score(const struct oww *o, int i);
/* forgets the audio heard so far (after a detection, so it does not fire twice) */
void oww_reset(struct oww *o);
