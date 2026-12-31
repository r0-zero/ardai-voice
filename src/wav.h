#pragma once

#include <stddef.h>
#include <stdint.h>

/* 16-bit PCM WAV files: recordings, test clips and the bench's input and output */
struct wav {
	int16_t *pcm; /* mono: the first channel of a multi-channel file */
	size_t n;     /* samples */
	int rate;
};

/* 0 / -1 (err set); free with wav_free */
int wav_read(const char *path, struct wav *w, char *err, size_t errlen);
void wav_free(struct wav *w);
/* writes mono 16-bit PCM: 0 / -1 (errno) */
int wav_write(const char *path, const int16_t *pcm, size_t n, int rate);

/* streaming writer: header first, size fixed up on close */
struct wav_out;
struct wav_out *wav_out_open(const char *path, int rate);
int wav_out_write(struct wav_out *o, const int16_t *pcm, size_t n);
int wav_out_close(struct wav_out *o);
