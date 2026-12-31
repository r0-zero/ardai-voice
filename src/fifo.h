#pragma once

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The audio between speech synthesis and the speaker: one thread writes, the player reads.
 * A clear (barge-in, stop) drops everything at once and bumps the generation, so samples
 * of the sentence being made when it came are dropped too.
 */
struct fifo {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int16_t *buf;
	size_t cap, head, len;
	unsigned gen;
	int closed;
};

int fifo_init(struct fifo *f, size_t cap);
void fifo_destroy(struct fifo *f);
/* appends, waiting for room, while gen is the current generation: samples taken */
size_t fifo_put(struct fifo *f, const int16_t *s, size_t n, unsigned gen);
/* waits up to ms for samples (ms < 0: forever); up to n into out: count, 0 on timeout/close */
size_t fifo_get(struct fifo *f, int16_t *out, size_t n, int ms);
void fifo_clear(struct fifo *f);
unsigned fifo_gen(struct fifo *f);
size_t fifo_len(struct fifo *f);
void fifo_close(struct fifo *f);
