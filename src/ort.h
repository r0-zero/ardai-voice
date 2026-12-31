#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * A thin layer over the ONNX Runtime C API for the small models ardai-voiced runs itself
 * (Silero VAD, the openWakeWord feature models and wake word classifiers). The bigger
 * models (speech recognition, speech synthesis) go through sherpa-onnx or whisper.cpp.
 */

struct ort_model;

/* provider: "cpu" (default for NULL/"") or "cuda"; threads 0 = 1. NULL on error (err set) */
struct ort_model *ort_load(const char *path, const char *provider, int threads, char *err,
			   size_t errlen);
void ort_free(struct ort_model *m);

int ort_num_inputs(const struct ort_model *m);
int ort_num_outputs(const struct ort_model *m);
const char *ort_input_name(const struct ort_model *m, int i);
const char *ort_output_name(const struct ort_model *m, int i);
/* the shape of input i: up to 8 dims, -1 for a dynamic one; returns the rank, -1 on error */
int ort_input_shape(const struct ort_model *m, int i, int64_t *dims, int max);
/* 1 when input i holds int64 values (Silero v5's "sr"), else 0 (float) */
int ort_input_is_int64(const struct ort_model *m, int i);

/* one float (or int64, see ort_input_is_int64) input tensor */
struct ort_in {
	const void *data;
	const int64_t *shape;
	int rank;
};

/* one float output tensor, written into the caller's buffer (cap floats) */
struct ort_out {
	float *data;
	size_t cap;
	size_t n;        /* filled in: number of floats */
	int64_t shape[8];
	int rank;        /* filled in */
};

/* runs the model with all inputs in order and the first nout outputs: 0 / -1 (err set) */
int ort_run(struct ort_model *m, const struct ort_in *in, int nin, struct ort_out *out, int nout,
	    char *err, size_t errlen);
