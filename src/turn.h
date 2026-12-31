#pragma once

/*
 * Where a spoken turn starts and ends, from the VAD's speech probability of each frame.
 * Pure logic, no audio: the daemon feeds it one probability per 32 ms frame.
 *
 * Speech starts after min_speech ms above on; it ends after end_silence ms below off
 * (hysteresis: off < on, so a word's quiet consonant does not end it). A turn also ends
 * after max_turn ms; with no speech at all, wait ms after turn_begin it times out.
 */

enum turn_event {
	TURN_NONE,
	TURN_START,   /* speech began (turn.start_frame is where, pre-roll included) */
	TURN_END,     /* the endpoint: speech, then end_silence of quiet */
	TURN_MAX,     /* the turn ran max_turn ms; treat as an endpoint */
	TURN_TIMEOUT, /* listening and no speech for wait ms */
};

struct turn_params {
	float on, off;   /* probability thresholds */
	int frame_ms;    /* 32 */
	int min_speech;  /* ms above on before it counts as speech */
	int end_silence; /* ms below off that end the turn */
	int max_turn;    /* ms, longest turn */
	int wait;        /* ms of no speech before TURN_TIMEOUT, 0: never */
	int preroll;     /* ms of audio before the detected start that belongs to the turn */
};

struct turn {
	struct turn_params p;
	long frame;        /* frames fed since turn_begin */
	long start_frame;  /* first frame of the turn (pre-roll included), -1 before speech */
	long last_speech;  /* last frame above off */
	int above;         /* frames in a row above on */
	int speaking;      /* speech has started */
	int silence;       /* ms below off since the last speech */
};

void turn_defaults(struct turn_params *p);
void turn_begin(struct turn *t, const struct turn_params *p);
enum turn_event turn_feed(struct turn *t, float prob);
/* ms of speech so far (start to the last frame above off), 0 before speech */
int turn_speech_ms(const struct turn *t);
