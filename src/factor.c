#include "factor.h"

#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int
factor_start(struct factor *f, const char *cmd, char *err, size_t errlen)
{
	int p[2];

	memset(f, 0, sizeof *f);
	f->fd = -1;
	if (pipe2(p, O_CLOEXEC) < 0) {
		snprintf(err, errlen, "pipe: %s", strerror(errno));
		return -1;
	}
	f->pid = fork();
	if (f->pid < 0) {
		snprintf(err, errlen, "fork: %s", strerror(errno));
		close(p[0]);
		close(p[1]);
		f->pid = 0;
		return -1;
	}
	if (f->pid == 0) {
		int null = open("/dev/null", O_RDONLY | O_CLOEXEC);

		setpgid(0, 0); /* its own group: a stop reaches what it started too */
		if (null >= 0)
			dup2(null, 0);
		dup2(p[1], 1);
		signal(SIGPIPE, SIG_DFL);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	setpgid(f->pid, f->pid);
	close(p[1]);
	f->fd = p[0];
	fcntl(f->fd, F_SETFL, fcntl(f->fd, F_GETFL) | O_NONBLOCK);
	return 0;
}

int
factor_fd(const struct factor *f)
{
	return f->pid > 0 ? f->fd : -1;
}

static void
line(struct factor *f, char *s, void (*say)(const char *, void *), void *ud)
{
	cJSON *j = cJSON_Parse(s), *ok;
	const char *t;

	if (!j)
		return; /* not JSON: ignored, as is stderr */
	ok = cJSON_GetObjectItem(j, "ok");
	t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "say"));
	if (ok) {
		f->have_last = 1;
		f->ok = cJSON_IsTrue(ok);
		f->unavailable = cJSON_IsTrue(cJSON_GetObjectItem(j, "unavailable"));
		snprintf(f->reason, sizeof f->reason, "%s",
			 cJSON_GetStringValue(cJSON_GetObjectItem(j, "reason")) ?: "");
		snprintf(f->last_say, sizeof f->last_say, "%s", t ? t : "");
	} else if (t && *t && say) {
		say(t, ud);
	}
	cJSON_Delete(j);
}

enum factor_result
factor_poll(struct factor *f, void (*say)(const char *, void *), void *ud)
{
	int st = 0, eof = 0;

	if (f->pid <= 0)
		return FACTOR_FAIL;
	for (;;) {
		ssize_t r = read(f->fd, f->buf + f->n, sizeof f->buf - 1 - f->n);
		char *nl;

		if (r < 0 && errno == EINTR)
			continue;
		if (r == 0)
			eof = 1;
		if (r <= 0)
			break;
		f->n += (size_t)r;
		f->buf[f->n] = 0;
		while ((nl = memchr(f->buf, '\n', f->n))) {
			*nl = 0;
			line(f, f->buf, say, ud);
			f->n -= (size_t)(nl + 1 - f->buf);
			memmove(f->buf, nl + 1, f->n);
		}
		if (f->n == sizeof f->buf - 1)
			f->n = 0; /* one overlong line: dropped */
	}
	if (!eof)
		return FACTOR_RUNNING;
	if (f->n) {
		f->buf[f->n] = 0;
		line(f, f->buf, say, ud);
		f->n = 0;
	}
	close(f->fd);
	f->fd = -1;
	while (waitpid(f->pid, &st, 0) < 0 && errno == EINTR)
		;
	f->pid = 0;
	if (!f->have_last)
		snprintf(f->reason, sizeof f->reason, "no result (exit %d)",
			 WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
	if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && f->have_last && f->ok)
		return FACTOR_OK;
	if (WIFEXITED(st) && WEXITSTATUS(st) == 2 && (!f->have_last || f->unavailable))
		return FACTOR_UNAVAILABLE;
	return FACTOR_FAIL;
}

void
factor_stop(struct factor *f)
{
	struct timespec ts = {0, 20 * 1000000};

	if (f->pid <= 0)
		return;
	kill(-f->pid, SIGTERM);
	for (int i = 0; i < 25; i++) {
		if (waitpid(f->pid, NULL, WNOHANG) == f->pid) {
			f->pid = 0;
			break;
		}
		nanosleep(&ts, NULL);
	}
	if (f->pid > 0) {
		kill(-f->pid, SIGKILL);
		waitpid(f->pid, NULL, 0);
		f->pid = 0;
	}
	if (f->fd >= 0)
		close(f->fd);
	f->fd = -1;
}
