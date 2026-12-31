#include "fifo.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int
fifo_init(struct fifo *f, size_t cap)
{
	memset(f, 0, sizeof *f);
	f->buf = malloc(sizeof(int16_t) * cap);
	if (!f->buf)
		return -1;
	f->cap = cap;
	pthread_mutex_init(&f->mu, NULL);
	pthread_cond_init(&f->cv, NULL);
	return 0;
}

void
fifo_destroy(struct fifo *f)
{
	free(f->buf);
	pthread_mutex_destroy(&f->mu);
	pthread_cond_destroy(&f->cv);
}

size_t
fifo_put(struct fifo *f, const int16_t *s, size_t n, unsigned gen)
{
	size_t done = 0;

	pthread_mutex_lock(&f->mu);
	/* waits for room while the player plays; a clear or close ends the wait */
	while (done < n && gen == f->gen && !f->closed) {
		while (done < n && f->len < f->cap) {
			f->buf[(f->head + f->len) % f->cap] = s[done++];
			f->len++;
		}
		pthread_cond_broadcast(&f->cv);
		if (done < n)
			pthread_cond_wait(&f->cv, &f->mu);
	}
	pthread_mutex_unlock(&f->mu);
	return done;
}

size_t
fifo_get(struct fifo *f, int16_t *out, size_t n, int ms)
{
	struct timespec t;
	size_t k = 0;

	clock_gettime(CLOCK_REALTIME, &t);
	if (ms >= 0) {
		t.tv_sec += ms / 1000;
		t.tv_nsec += (long)(ms % 1000) * 1000000L;
		if (t.tv_nsec >= 1000000000L) {
			t.tv_sec++;
			t.tv_nsec -= 1000000000L;
		}
	}
	pthread_mutex_lock(&f->mu);
	while (!f->len && !f->closed) {
		if (ms < 0)
			pthread_cond_wait(&f->cv, &f->mu);
		else if (pthread_cond_timedwait(&f->cv, &f->mu, &t) == ETIMEDOUT)
			break;
	}
	while (k < n && f->len) {
		out[k++] = f->buf[f->head];
		f->head = (f->head + 1) % f->cap;
		f->len--;
	}
	pthread_cond_broadcast(&f->cv);
	pthread_mutex_unlock(&f->mu);
	return k;
}

void
fifo_clear(struct fifo *f)
{
	pthread_mutex_lock(&f->mu);
	f->len = 0;
	f->head = 0;
	f->gen++;
	pthread_cond_broadcast(&f->cv);
	pthread_mutex_unlock(&f->mu);
}

unsigned
fifo_gen(struct fifo *f)
{
	unsigned g;

	pthread_mutex_lock(&f->mu);
	g = f->gen;
	pthread_mutex_unlock(&f->mu);
	return g;
}

size_t
fifo_len(struct fifo *f)
{
	size_t l;

	pthread_mutex_lock(&f->mu);
	l = f->len;
	pthread_mutex_unlock(&f->mu);
	return l;
}

void
fifo_close(struct fifo *f)
{
	pthread_mutex_lock(&f->mu);
	f->closed = 1;
	pthread_cond_broadcast(&f->cv);
	pthread_mutex_unlock(&f->mu);
}
