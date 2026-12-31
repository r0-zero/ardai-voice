#pragma once

#include <stddef.h>

#include "conf.h"

/*
 * Speech to text for a whole turn, after its endpoint: whisper.cpp (on the GPU when it was
 * built with CUDA) or a sherpa-onnx Whisper model. The words in asr_prompt= (names,
 * programs) are given to Whisper as its prompt, so "pdwm" comes out as pdwm.
 */

struct asr;

struct asr *asr_open(const struct conf *c, char *err, size_t errlen);
void asr_free(struct asr *a);
const char *asr_name(const struct asr *a);
/*
 * pcm: 16 kHz mono in [-1, 1]. lang "tr", "en" or "auto"; prompt may be NULL.
 * Writes the text (empty when nothing was said) and the language heard ("tr"/"en"/...)
 * into lang_out when not NULL. 0 / -1 (err set).
 */
int asr_run(struct asr *a, const float *pcm, size_t n, const char *lang, const char *prompt,
	    char *out, size_t cap, char *lang_out, size_t lang_cap, char *err, size_t errlen);

/* Whisper's well-known inventions on silence or noise ("Altyazı M.K."): 1 when text is one */
int asr_is_hallucination(const char *text);
/* 1 when the recognizer runs on the GPU (whisper.cpp with use_gpu, sherpa-onnx with cuda) */
int asr_on_gpu(const struct asr *a);
/* a phrase the decoder repeated in a loop, said once (in place) */
void asr_drop_repeats(char *text);
