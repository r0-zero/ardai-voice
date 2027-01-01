#pragma once

#include <stddef.h>
#include <sys/types.h>

/*
 * approve_factor: an outside program that checks one more thing before an approval by
 * voice is sent (ardai-face, for the owner's face). It runs with sh -c, stdin /dev/null,
 * and writes JSON lines on stdout:
 *
 *   {"say": "Look at the camera."}          a prompt: ardai says it
 *   {"ok": true}                             the last line: passed
 *   {"ok": false, "reason": "...", "say": "..."}            not passed
 *   {"ok": false, "unavailable": true, "reason": "..."}     could not check
 *
 * Passed needs both the last line's ok and exit status 0; exit 2 is "could not check"
 * too. Anything else (a crash, no last line, a timeout) is not passed.
 */

enum factor_result { FACTOR_RUNNING, FACTOR_OK, FACTOR_FAIL, FACTOR_UNAVAILABLE };

struct factor {
	pid_t pid; /* 0: not running */
	int fd;
	char buf[4096];
	size_t n;
	int ok, unavailable, have_last;
	char reason[64];
	char last_say[512];
};

/* 0, -1 (err set) */
int factor_start(struct factor *f, const char *cmd, char *err, size_t errlen);
/* the pipe to poll while it runs, -1 otherwise */
int factor_fd(const struct factor *f);
/*
 * Reads what is there; say() gets each prompt line. Once the program is done: the result,
 * with reason (and the last line's say, in f->last_say) filled in.
 */
enum factor_result factor_poll(struct factor *f, void (*say)(const char *s, void *ud), void *ud);
/* ends it (SIGTERM to its process group, then SIGKILL) and waits for it */
void factor_stop(struct factor *f);
