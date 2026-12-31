#include "turn.h"

#include <string.h>

void
turn_defaults(struct turn_params *p)
{
	p->on = 0.5f;
	p->off = 0.35f;
	p->frame_ms = 32;
	p->min_speech = 96;
	p->end_silence = 480;
	p->max_turn = 20000;
	p->wait = 6000;
	p->preroll = 300;
}

void
turn_begin(struct turn *t, const struct turn_params *p)
{
	memset(t, 0, sizeof *t);
	t->p = *p;
	t->start_frame = -1;
	t->last_speech = -1;
}

enum turn_event
turn_feed(struct turn *t, float prob)
{
	long f = t->frame++;
	int ms = t->p.frame_ms;

	if (!t->speaking) {
		t->above = prob >= t->p.on ? t->above + 1 : 0;
		if (t->above * ms >= t->p.min_speech) {
			long back = t->above - 1 + t->p.preroll / ms;

			t->speaking = 1;
			t->start_frame = f - back < 0 ? 0 : f - back;
			t->last_speech = f;
			return TURN_START;
		}
		if (t->p.wait > 0 && (f + 1) * ms >= t->p.wait)
			return TURN_TIMEOUT;
		return TURN_NONE;
	}
	if (prob >= t->p.off) {
		t->last_speech = f;
		t->silence = 0;
	} else {
		t->silence += ms;
	}
	if ((f - t->start_frame + 1) * ms >= t->p.max_turn)
		return TURN_MAX;
	if (t->silence >= t->p.end_silence)
		return TURN_END;
	return TURN_NONE;
}

int
turn_speech_ms(const struct turn *t)
{
	if (!t->speaking)
		return 0;
	return (int)((t->last_speech - t->start_frame + 1) * t->p.frame_ms);
}
