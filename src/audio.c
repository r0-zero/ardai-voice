#include "audio.h"

#include <pulse/error.h>
#include <pulse/simple.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wav.h"

#define IN_RATE 16000

struct audio_in {
	pa_simple *pa;
	struct wav w; /* file: */
	size_t pos;
	int realtime; /* file: paced like a microphone ("file+rt:PATH") */
	struct timespec t0;
};

struct audio_out {
	pa_simple *pa;
	struct wav_out *w; /* file: */
	int null;
	int rate;
};

static int
is_default(const char *dev)
{
	return !dev || !*dev || !strcmp(dev, "default");
}

struct audio_in *
audio_in_open(const char *dev, int frame, char *err, size_t errlen)
{
	struct audio_in *a = calloc(1, sizeof *a);
	pa_sample_spec ss = {PA_SAMPLE_S16LE, IN_RATE, 1};
	pa_buffer_attr ba;
	int e;

	if (!a)
		return NULL;
	if (dev && (!strncmp(dev, "file:", 5) || !strncmp(dev, "file+rt:", 8))) {
		a->realtime = dev[4] == '+';
		if (wav_read(dev + (a->realtime ? 8 : 5), &a->w, err, errlen) < 0) {
			free(a);
			return NULL;
		}
		if (a->w.rate != IN_RATE) {
			snprintf(err, errlen, "%s: %d Hz, the input must be 16000 Hz mono", dev,
				 a->w.rate);
			wav_free(&a->w);
			free(a);
			return NULL;
		}
		clock_gettime(CLOCK_MONOTONIC, &a->t0);
		return a;
	}
	memset(&ba, 0xff, sizeof ba); /* -1: server default */
	ba.fragsize = (uint32_t)frame * 2; /* deliver each frame as soon as it is recorded */
	a->pa = pa_simple_new(NULL, "ardai-voice", PA_STREAM_RECORD, is_default(dev) ? NULL : dev,
			      "voice input", &ss, NULL, &ba, &e);
	if (!a->pa) {
		snprintf(err, errlen, "microphone %s: %s", is_default(dev) ? "(default)" : dev,
			 pa_strerror(e));
		free(a);
		return NULL;
	}
	return a;
}

int
audio_in_read(struct audio_in *a, int16_t *pcm, int n)
{
	int e;

	if (!a->pa) {
		if (a->pos + (size_t)n > a->w.n)
			return 0;
		memcpy(pcm, a->w.pcm + a->pos, sizeof(int16_t) * n);
		a->pos += (size_t)n;
		if (a->realtime) {
			/* sleep until this frame would have been recorded */
			struct timespec t = a->t0;
			long long ns = (long long)a->pos * 1000000000LL / IN_RATE;

			t.tv_sec += ns / 1000000000LL;
			t.tv_nsec += ns % 1000000000LL;
			if (t.tv_nsec >= 1000000000L) {
				t.tv_sec++;
				t.tv_nsec -= 1000000000L;
			}
			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
		}
		return n;
	}
	if (pa_simple_read(a->pa, pcm, sizeof(int16_t) * (size_t)n, &e) < 0)
		return -1;
	return n;
}

void
audio_in_close(struct audio_in *a)
{
	if (!a)
		return;
	if (a->pa)
		pa_simple_free(a->pa);
	wav_free(&a->w);
	free(a);
}

struct audio_out *
audio_out_open(const char *dev, int rate, char *err, size_t errlen)
{
	struct audio_out *o = calloc(1, sizeof *o);
	pa_sample_spec ss = {PA_SAMPLE_S16LE, (uint32_t)rate, 1};
	pa_buffer_attr ba;
	int e;

	if (!o)
		return NULL;
	o->rate = rate;
	if (dev && !strcmp(dev, "null")) {
		o->null = 1;
		return o;
	}
	if (dev && !strncmp(dev, "file:", 5)) {
		o->w = wav_out_open(dev + 5, rate);
		if (!o->w) {
			snprintf(err, errlen, "cannot write %s", dev + 5);
			free(o);
			return NULL;
		}
		return o;
	}
	memset(&ba, 0xff, sizeof ba);
	/* a short device buffer: a stop is heard within about 80 ms */
	ba.tlength = (uint32_t)(rate / 1000 * 80) * 2;
	ba.minreq = (uint32_t)(rate / 1000 * 20) * 2;
	ba.prebuf = ba.minreq;
	o->pa = pa_simple_new(NULL, "ardai-voice", PA_STREAM_PLAYBACK, is_default(dev) ? NULL : dev,
			      "ardai speaking", &ss, NULL, &ba, &e);
	if (!o->pa) {
		snprintf(err, errlen, "speaker %s: %s", is_default(dev) ? "(default)" : dev,
			 pa_strerror(e));
		free(o);
		return NULL;
	}
	return o;
}

int
audio_out_rate(const struct audio_out *o)
{
	return o->rate;
}

int
audio_out_write(struct audio_out *o, const int16_t *pcm, size_t n)
{
	int e;

	if (o->null)
		return 0;
	if (o->w)
		return wav_out_write(o->w, pcm, n);
	return pa_simple_write(o->pa, pcm, sizeof(int16_t) * n, &e) < 0 ? -1 : 0;
}

int
audio_out_drain(struct audio_out *o)
{
	int e;

	if (!o->pa)
		return 0;
	return pa_simple_drain(o->pa, &e) < 0 ? -1 : 0;
}

int
audio_out_flush(struct audio_out *o)
{
	int e;

	if (!o->pa)
		return 0;
	return pa_simple_flush(o->pa, &e) < 0 ? -1 : 0;
}

long
audio_out_latency(struct audio_out *o)
{
	int e;
	pa_usec_t l;

	if (!o->pa)
		return 0;
	l = pa_simple_get_latency(o->pa, &e);
	return l == (pa_usec_t)-1 ? 0 : (long)l;
}

void
audio_out_close(struct audio_out *o)
{
	if (!o)
		return;
	if (o->pa)
		pa_simple_free(o->pa);
	if (o->w)
		wav_out_close(o->w);
	free(o);
}
