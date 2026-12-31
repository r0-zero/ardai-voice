#pragma once

#include <stddef.h>

/*
 * Silero VAD through ONNX Runtime: the speech probability of each 32 ms frame (512 samples
 * at 16 kHz). Both exports work: sherpa-onnx's (inputs x, h, c) and Silero v5/v6's (input,
 * state, sr), which also gets the 64 samples before the frame as context.
 */

#define VAD_FRAME 512

struct vad;

struct vad *vad_open(const char *model, char *err, size_t errlen);
void vad_free(struct vad *v);
/* the probability that the frame (VAD_FRAME samples in [-1, 1]) is speech, -1 on error */
float vad_prob(struct vad *v, const float *frame);
void vad_reset(struct vad *v);
