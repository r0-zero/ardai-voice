#pragma once

#include <stddef.h>
#include <stdint.h>

#include "conf.h"

/*
 * Text to speech, one sentence at a time:
 *   supertonic  sherpa-onnx Supertonic 3, Turkish and English in one model (default)
 *   piper       sherpa-onnx VITS/Piper voices, one per language, phonemes by espeak-ng
 *   command     an outside program that stays running (see README, "TTS command"):
 *               it reads one JSON line per sentence, {"text":..,"lang":..}, and writes a
 *               first line "rate N", then per sentence [u32 bytes][PCM s16le]..., [u32 0]
 * Audio arrives in pieces through the callback while the sentence is made, so playback
 * can start before the whole sentence is done.
 */

struct tts;

/* returns 0 to stop making this sentence (barge-in) */
typedef int (*tts_cb)(const int16_t *pcm, size_t n, void *ud);

struct tts *tts_open(const struct conf *c, char *err, size_t errlen);
void tts_free(struct tts *t);
int tts_rate(const struct tts *t);
const char *tts_name(const struct tts *t);
/* lang "tr" or "en". 0, 1 when the callback stopped it, -1 on error (err set) */
int tts_say(struct tts *t, const char *text, const char *lang, tts_cb cb, void *ud, char *err,
	    size_t errlen);
