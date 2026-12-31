#include "wav.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t
le32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t
le16(const unsigned char *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

int
wav_read(const char *path, struct wav *w, char *err, size_t errlen)
{
	FILE *f = fopen(path, "rb");
	unsigned char h[12], ch[8], fmt[16];
	int channels = 0, bits = 0, have_fmt = 0;
	uint32_t sz;
	size_t i;

	memset(w, 0, sizeof *w);
	if (!f) {
		snprintf(err, errlen, "%s: %s", path, strerror(errno));
		return -1;
	}
	if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
		goto bad;
	while (fread(ch, 1, 8, f) == 8) {
		sz = le32(ch + 4);
		if (!memcmp(ch, "fmt ", 4)) {
			if (sz < 16 || fread(fmt, 1, 16, f) != 16)
				goto bad;
			if (le16(fmt) != 1 && le16(fmt) != 0xfffe)
				goto bad;
			channels = le16(fmt + 2);
			w->rate = (int)le32(fmt + 4);
			bits = le16(fmt + 14);
			have_fmt = 1;
			if (sz > 16 && fseek(f, sz - 16 + (sz & 1), SEEK_CUR) < 0)
				goto bad;
		} else if (!memcmp(ch, "data", 4)) {
			int16_t *all;
			size_t frames;

			if (!have_fmt || bits != 16 || channels < 1)
				goto bad;
			all = malloc(sz ? sz : 2);
			if (!all)
				goto bad;
			sz = (uint32_t)fread(all, 1, sz, f);
			frames = sz / (2 * (size_t)channels);
			for (i = 0; i < frames; i++)
				all[i] = all[i * channels];
			w->pcm = all;
			w->n = frames;
			fclose(f);
			return 0;
		} else if (fseek(f, sz + (sz & 1), SEEK_CUR) < 0) {
			goto bad;
		}
	}
bad:
	fclose(f);
	snprintf(err, errlen, "%s: not a 16-bit PCM WAV file", path);
	return -1;
}

void
wav_free(struct wav *w)
{
	free(w->pcm);
	memset(w, 0, sizeof *w);
}

static void
put32(unsigned char *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static void
header(unsigned char *h, int rate, uint32_t bytes)
{
	memcpy(h, "RIFF", 4);
	put32(h + 4, 36 + bytes);
	memcpy(h + 8, "WAVEfmt ", 8);
	put32(h + 16, 16);
	h[20] = 1, h[21] = 0;   /* PCM */
	h[22] = 1, h[23] = 0;   /* mono */
	put32(h + 24, (uint32_t)rate);
	put32(h + 28, (uint32_t)rate * 2);
	h[32] = 2, h[33] = 0;   /* block align */
	h[34] = 16, h[35] = 0;  /* bits */
	memcpy(h + 36, "data", 4);
	put32(h + 40, bytes);
}

struct wav_out {
	FILE *f;
	int rate;
	uint32_t bytes;
};

struct wav_out *
wav_out_open(const char *path, int rate)
{
	struct wav_out *o = calloc(1, sizeof *o);
	unsigned char h[44];

	if (!o)
		return NULL;
	o->f = fopen(path, "wb");
	o->rate = rate;
	header(h, rate, 0);
	if (!o->f || fwrite(h, 1, 44, o->f) != 44) {
		if (o->f)
			fclose(o->f);
		free(o);
		return NULL;
	}
	return o;
}

int
wav_out_write(struct wav_out *o, const int16_t *pcm, size_t n)
{
	if (fwrite(pcm, 2, n, o->f) != n)
		return -1;
	o->bytes += (uint32_t)(n * 2);
	return 0;
}

int
wav_out_close(struct wav_out *o)
{
	unsigned char h[44];
	int rc = 0;

	header(h, o->rate, o->bytes);
	if (fseek(o->f, 0, SEEK_SET) < 0 || fwrite(h, 1, 44, o->f) != 44)
		rc = -1;
	if (fclose(o->f) != 0)
		rc = -1;
	free(o);
	return rc;
}

int
wav_write(const char *path, const int16_t *pcm, size_t n, int rate)
{
	struct wav_out *o = wav_out_open(path, rate);

	if (!o)
		return -1;
	if (wav_out_write(o, pcm, n) < 0) {
		wav_out_close(o);
		return -1;
	}
	return wav_out_close(o);
}
