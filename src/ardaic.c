#include "ardaic.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct ardaic {
	int fd;
	char *buf;
	size_t len, cap;
};

const char *
ardaic_default_path(void)
{
	static char p[256];
	const char *r = getenv("XDG_RUNTIME_DIR");

	if (r && *r)
		snprintf(p, sizeof p, "%s/ardai.sock", r);
	else
		snprintf(p, sizeof p, "/run/user/%d/ardai.sock", (int)getuid());
	return p;
}

struct ardaic *
ardaic_connect(const char *path, char *err, size_t errlen)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	struct ardaic *a;
	int fd;

	if (!path || !*path)
		path = ardaic_default_path();
	if (strlen(path) >= sizeof sa.sun_path) {
		snprintf(err, errlen, "socket path too long");
		return NULL;
	}
	strcpy(sa.sun_path, path);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		snprintf(err, errlen, "ardaid is not running (%s: %s)", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return NULL;
	}
	a = calloc(1, sizeof *a);
	if (!a) {
		close(fd);
		return NULL;
	}
	a->fd = fd;
	return a;
}

void
ardaic_close(struct ardaic *a)
{
	if (!a)
		return;
	close(a->fd);
	free(a->buf);
	free(a);
}

int
ardaic_fd(const struct ardaic *a)
{
	return a->fd;
}

int
ardaic_send(struct ardaic *a, cJSON *obj)
{
	char *s = cJSON_PrintUnformatted(obj);
	size_t n, off = 0;
	int rc = 0;

	cJSON_Delete(obj);
	if (!s)
		return -1;
	n = strlen(s);
	s[n++] = '\n'; /* PrintUnformatted leaves room: it ends in a NUL we overwrite */
	while (off < n) {
		ssize_t w = send(a->fd, s + off, n - off, MSG_NOSIGNAL);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			rc = -1;
			break;
		}
		off += (size_t)w;
	}
	free(s);
	return rc;
}

int
ardaic_read(struct ardaic *a, void (*on)(cJSON *msg, void *ud), void *ud)
{
	char tmp[8192];
	ssize_t r;
	char *nl;

	r = recv(a->fd, tmp, sizeof tmp, MSG_DONTWAIT);
	if (r == 0)
		return -1;
	if (r < 0)
		return errno == EAGAIN || errno == EINTR ? 0 : -1;
	if (a->len + (size_t)r + 1 > a->cap) {
		size_t cap = (a->len + (size_t)r + 1) * 2;
		char *b = realloc(a->buf, cap);

		if (!b)
			return -1;
		a->buf = b;
		a->cap = cap;
	}
	memcpy(a->buf + a->len, tmp, (size_t)r);
	a->len += (size_t)r;
	a->buf[a->len] = 0;
	while ((nl = memchr(a->buf, '\n', a->len))) {
		cJSON *j;

		*nl = 0;
		j = cJSON_Parse(a->buf);
		if (j) {
			on(j, ud);
			cJSON_Delete(j);
		}
		a->len -= (size_t)(nl + 1 - a->buf);
		memmove(a->buf, nl + 1, a->len + 1);
	}
	return 0;
}

struct one {
	cJSON *got;
};

static void
keep_first(cJSON *msg, void *ud)
{
	struct one *o = ud;

	if (!o->got)
		o->got = cJSON_Duplicate(msg, 1);
}

cJSON *
ardaic_call(const char *path, cJSON *req, int timeout_ms, char *err, size_t errlen)
{
	struct ardaic *a = ardaic_connect(path, err, errlen);
	struct one o = {NULL};
	struct pollfd p;

	if (!a) {
		cJSON_Delete(req);
		return NULL;
	}
	if (ardaic_send(a, req) < 0) {
		snprintf(err, errlen, "cannot write to ardaid");
		ardaic_close(a);
		return NULL;
	}
	p.fd = a->fd;
	p.events = POLLIN;
	while (!o.got) {
		if (poll(&p, 1, timeout_ms) <= 0) {
			snprintf(err, errlen, "ardaid did not answer");
			break;
		}
		if (ardaic_read(a, keep_first, &o) < 0)
			break;
	}
	ardaic_close(a);
	return o.got;
}
