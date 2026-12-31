#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Microphone and speaker. "" or "default" is the default PulseAudio/PipeWire device, any
 * other name a source or sink (pactl list short sources); "file:PATH" reads or writes a
 * 16-bit WAV instead (tests and `ardai-voice bench`); "null" plays nowhere.
 * Input is always 16 kHz mono; output runs at the rate of the speech model.
 */

struct audio_in;
struct audio_out;

struct audio_in *audio_in_open(const char *dev, int frame, char *err, size_t errlen);
/* exactly n samples (blocks): n, 0 at the end of a file, -1 on error */
int audio_in_read(struct audio_in *a, int16_t *pcm, int n);
void audio_in_close(struct audio_in *a);

struct audio_out *audio_out_open(const char *dev, int rate, char *err, size_t errlen);
int audio_out_rate(const struct audio_out *a);
/* plays n samples (blocks while the device buffer is full): 0 / -1 */
int audio_out_write(struct audio_out *a, const int16_t *pcm, size_t n);
/* waits until all written audio has been heard */
int audio_out_drain(struct audio_out *a);
/* drops what is buffered and not yet heard (barge-in, stop) */
int audio_out_flush(struct audio_out *a);
/* how long until audio written now is heard, microseconds */
long audio_out_latency(struct audio_out *a);
void audio_out_close(struct audio_out *a);
