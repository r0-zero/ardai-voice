#include "act.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "text.h"
#include "xin.h"

const char *
vmode_name(int m)
{
	return m == VMODE_COMMAND ? "command" : m == VMODE_DICTATE ? "dictate" : "wake";
}

static const char *
word(const char *s, char *w, size_t n)
{
	size_t i = 0;

	while (*s == ' ')
		s++;
	while (*s && *s != ' ' && i + 1 < n)
		w[i++] = *s++;
	w[i] = 0;
	while (*s == ' ')
		s++;
	return s;
}

int
act_parse(const char *line, struct act *a)
{
	char verb[16], w[32];
	const char *rest = word(line ? line : "", verb, sizeof verb);

	memset(a, 0, sizeof *a);
	snprintf(a->arg, sizeof a->arg, "%s", rest);
	if (!strcmp(verb, "mode")) {
		a->kind = ACT_MODE;
		if (!strcmp(rest, "wake"))
			a->mode = VMODE_WAKE;
		else if (!strcmp(rest, "command"))
			a->mode = VMODE_COMMAND;
		else if (!strcmp(rest, "dictate"))
			a->mode = VMODE_DICTATE;
		else
			return -1;
		return 0;
	}
	if (!strcmp(verb, "pdwm"))
		a->kind = ACT_PDWM;
	else if (!strcmp(verb, "spawn"))
		a->kind = ACT_SPAWN;
	else if (!strcmp(verb, "app"))
		a->kind = ACT_APP;
	else if (!strcmp(verb, "key"))
		a->kind = ACT_KEY;
	else if (!strcmp(verb, "type"))
		a->kind = ACT_TYPE;
	else if (!strcmp(verb, "say"))
		a->kind = ACT_SAY;
	else if (!strcmp(verb, "ardai"))
		a->kind = ACT_ASK;
	else if (!strcmp(verb, "click")) {
		a->kind = ACT_CLICK;
		a->n = 1;
		if (!*rest || !strcmp(rest, "left"))
			a->button = 1;
		else if (!strcmp(rest, "middle"))
			a->button = 2;
		else if (!strcmp(rest, "right"))
			a->button = 3;
		else if (!strcmp(rest, "double"))
			a->button = 1, a->n = 2;
		else
			return -1;
		return 0;
	} else if (!strcmp(verb, "scroll")) {
		const char *num = word(rest, w, sizeof w);
		long v = *num ? strtol(num, NULL, 10) : 5;

		a->kind = ACT_SCROLL;
		if (!strcmp(w, "up") || !strcmp(w, "down") || !strcmp(w, "left") || !strcmp(w, "right"))
			a->dir = w[0];
		else
			return -1;
		a->n = v < 1 ? 1 : v > 50 ? 50 : (int)v;
		return 0;
	} else {
		return -1;
	}
	return a->arg[0] ? 0 : -1;
}

/* ---- pdwm ---- */

static void
json_str(char *out, size_t n, size_t *o, const char *s)
{
	if (*o + 1 < n)
		out[(*o)++] = '"';
	for (; *s && *o + 7 < n; s++) {
		unsigned char c = (unsigned char)*s;

		if (c == '"' || c == '\\') {
			out[(*o)++] = '\\';
			out[(*o)++] = (char)c;
		} else if (c < 0x20) {
			*o += (size_t)snprintf(out + *o, n - *o, "\\u%04x", c);
		} else {
			out[(*o)++] = (char)c;
		}
	}
	if (*o + 1 < n)
		out[(*o)++] = '"';
	out[*o < n ? *o : n - 1] = 0;
}

static int
is_int(const char *v)
{
	if (*v == '-' || *v == '+')
		v++;
	if (!*v)
		return 0;
	for (; *v; v++)
		if (!isdigit((unsigned char)*v))
			return 0;
	return 1;
}

int
act_pdwm_json(const struct act *a, char *out, size_t n)
{
	char buf[CMD_ACT], *save, *t, cmd[64];
	const char *rest;
	size_t o = 0;

	if (n < 64)
		return -1;
	if (a->kind == ACT_SPAWN) {
		o = (size_t)snprintf(out, n, "{\"cmd\":\"spawn\",\"command\":");
		json_str(out, n - 1, &o, a->arg);
		out[o++] = '}';
		out[o] = 0;
		return 0;
	}
	if (a->kind != ACT_PDWM)
		return -1;
	rest = word(a->arg, cmd, sizeof cmd);
	if (!cmd[0])
		return -1;
	o = (size_t)snprintf(out, n, "{\"cmd\":");
	json_str(out, n, &o, cmd);
	snprintf(buf, sizeof buf, "%s", rest);
	for (t = strtok_r(buf, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
		char *eq = strchr(t, '=');

		if (!eq || eq == t)
			return -1;
		*eq = 0;
		if (o + 4 >= n)
			return -1;
		out[o++] = ',';
		json_str(out, n, &o, t);
		out[o++] = ':';
		out[o] = 0;
		if (is_int(eq + 1) || !strcmp(eq + 1, "true") || !strcmp(eq + 1, "false") ||
		    !strcmp(eq + 1, "null"))
			o += (size_t)snprintf(out + o, n - o, "%s", eq[1] == '+' ? eq + 2 : eq + 1);
		else
			json_str(out, n, &o, eq + 1);
		if (o + 2 >= n)
			return -1;
	}
	out[o++] = '}';
	out[o] = 0;
	return 0;
}

static int
pdwm_connect(char *err, size_t n)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	const char *env = getenv("PDWM_SOCKET"), *dir = getenv("XDG_RUNTIME_DIR");
	char path[sizeof sa.sun_path + 1];
	int fd;

	if (env && *env)
		snprintf(path, sizeof path, "%s", env);
	else
		snprintf(path, sizeof path, "%s/pdwm.sock", dir && *dir ? dir : "/tmp");
	if (strlen(path) >= sizeof sa.sun_path) {
		snprintf(err, n, "pdwm soket yolu çok uzun");
		return -1;
	}
	memcpy(sa.sun_path, path, strlen(path) + 1);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		snprintf(err, n, "pdwm'e bağlanamadım");
		if (fd >= 0)
			close(fd);
		return -1;
	}
	return fd;
}

int
act_pdwm_call(const char *json, char *err, size_t n)
{
	char resp[4096];
	size_t len = 0;
	int fd = pdwm_connect(err, n);
	struct pollfd p;

	if (fd < 0)
		return -1;
	if (dprintf(fd, "%s\n", json) < 0) {
		snprintf(err, n, "pdwm'e yazamadım");
		close(fd);
		return -1;
	}
	p = (struct pollfd){fd, POLLIN, 0};
	while (len + 1 < sizeof resp && !memchr(resp, '\n', len)) {
		ssize_t r;

		if (poll(&p, 1, 1500) <= 0)
			break;
		r = read(fd, resp + len, sizeof resp - 1 - len);
		if (r <= 0)
			break;
		len += (size_t)r;
	}
	close(fd);
	resp[len] = 0;
	if (strstr(resp, "\"ok\":true"))
		return 0;
	{
		/* pdwm's own error text, for the log */
		const char *e = strstr(resp, "\"error\":\"");

		if (e) {
			size_t k = 0;

			e += 9;
			while (e[k] && e[k] != '"' && k < 120)
				k++;
			snprintf(err, n, "pdwm: %.*s", (int)k, e);
		} else {
			snprintf(err, n, len ? "pdwm reddetti" : "pdwm cevap vermedi");
		}
	}
	return -1;
}

/* pdwm starts it; without pdwm, a detached sh -c */
static int
spawn(const char *cmdline, char *err, size_t n)
{
	struct act a = {.kind = ACT_SPAWN};
	char json[CMD_ACT * 2 + 64];
	pid_t pid;

	snprintf(a.arg, sizeof a.arg, "%s", cmdline);
	if (act_pdwm_json(&a, json, sizeof json) == 0 && act_pdwm_call(json, err, n) == 0)
		return 0;
	pid = fork();
	if (pid < 0) {
		snprintf(err, n, "başlatamadım: %s", strerror(errno));
		return -1;
	}
	if (pid == 0) {
		/* a grandchild, so nobody has to wait for it */
		if (fork() == 0) {
			setsid();
			signal(SIGPIPE, SIG_DFL);
			execl("/bin/sh", "sh", "-c", cmdline, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	waitpid(pid, NULL, 0);
	return 0;
}

/* ---- .desktop entries ---- */

/* Exec without %f %u ... (%% is a %) */
static void
strip_codes(const char *in, char *out, size_t n)
{
	size_t o = 0;

	for (; *in && o + 1 < n; in++) {
		if (*in == '%' && in[1]) {
			if (in[1] == '%')
				out[o++] = '%';
			in++;
			continue;
		}
		out[o++] = *in;
	}
	while (o && out[o - 1] == ' ')
		o--;
	out[o] = 0;
}

/* 2: the Name, or the file name (or its last dotted part), is name; 1: the Name's first
   word is; 0: no. exec filled for a visible application. */
static int
desktop_score(const char *path, const char *base, const char *want, char *exec, size_t n)
{
	char line[1024], fname[256], fw[256], b[256], *dot;
	int in_entry = 0, hidden = 0, app = 0, score = 0;
	FILE *f = fopen(path, "r");

	if (!f)
		return 0;
	fname[0] = exec[0] = 0;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			in_entry = !strcmp(line, "[Desktop Entry]");
			continue;
		}
		if (!in_entry)
			continue;
		if (!strncmp(line, "Name=", 5))
			text_fold(line + 5, fname, sizeof fname);
		else if (!strncmp(line, "Exec=", 5))
			strip_codes(line + 5, exec, n);
		else if (!strcmp(line, "NoDisplay=true") || !strcmp(line, "Hidden=true"))
			hidden = 1;
		else if (!strcmp(line, "Type=Application"))
			app = 1;
	}
	fclose(f);
	if (!app || hidden || !exec[0])
		return 0;
	snprintf(b, sizeof b, "%s", base);
	if ((dot = strstr(b, ".desktop")))
		*dot = 0;
	text_fold(b, fw, sizeof fw); /* org.telegram.desktop -> "org telegram desktop" */
	if (!strcmp(fname, want) || !strcmp(fw, want))
		score = 2;
	else {
		char *sp, *last;

		if ((sp = strchr(fname, ' ')) && (size_t)(sp - fname) == strlen(want) &&
		    !strncmp(fname, want, strlen(want)))
			score = 1;
		/* any dotted part of the file name: org.telegram.desktop -> telegram */
		for (last = strtok_r(fw, " ", &sp); last && !score; last = strtok_r(NULL, " ", &sp))
			if (!strcmp(last, want) && strcmp(last, "org") && strcmp(last, "desktop") &&
			    strcmp(last, "com"))
				score = 1;
	}
	return score;
}

int
act_find_app(const char *name, char *exec, size_t n)
{
	char want[128], dirs[4096], *save, *d, cand[CMD_ACT];
	const char *dh = getenv("XDG_DATA_HOME"), *dd = getenv("XDG_DATA_DIRS"), *h = getenv("HOME");
	int best = 0;

	text_fold(name, want, sizeof want);
	if (!want[0])
		return -1;
	if (dh && *dh)
		snprintf(dirs, sizeof dirs, "%s", dh);
	else
		snprintf(dirs, sizeof dirs, "%s/.local/share", h && *h ? h : "/tmp");
	snprintf(dirs + strlen(dirs), sizeof dirs - strlen(dirs), ":%s",
		 dd && *dd ? dd : "/usr/local/share:/usr/share");
	for (d = strtok_r(dirs, ":", &save); d && best < 2; d = strtok_r(NULL, ":", &save)) {
		char path[1024];
		DIR *dir;
		struct dirent *e;

		snprintf(path, sizeof path, "%s/applications", d);
		if (!(dir = opendir(path)))
			continue;
		while ((e = readdir(dir)) && best < 2) {
			size_t l = strlen(e->d_name);
			int s;

			if (l < 9 || strcmp(e->d_name + l - 8, ".desktop"))
				continue;
			snprintf(path, sizeof path, "%s/applications/%s", d, e->d_name);
			s = desktop_score(path, e->d_name, want, cand, sizeof cand);
			if (s > best) {
				best = s;
				snprintf(exec, n, "%s", cand);
			}
		}
		closedir(dir);
	}
	return best ? 0 : -1;
}

/* ---- running ---- */

int
act_run(const struct act *a, char *err, size_t n)
{
	char json[CMD_ACT * 2 + 64], exec[CMD_ACT];

	switch (a->kind) {
	case ACT_PDWM:
		if (act_pdwm_json(a, json, sizeof json) < 0) {
			snprintf(err, n, "geçersiz pdwm komutu");
			return -1;
		}
		return act_pdwm_call(json, err, n);
	case ACT_SPAWN:
		return spawn(a->arg, err, n);
	case ACT_APP:
		if (act_find_app(a->arg, exec, sizeof exec) < 0) {
			snprintf(err, n, "%s diye bir uygulama bulamadım", a->arg);
			return -1;
		}
		return spawn(exec, err, n);
	case ACT_KEY: {
		char buf[CMD_ACT], *save, *t;

		snprintf(buf, sizeof buf, "%s", a->arg);
		for (t = strtok_r(buf, " ", &save); t; t = strtok_r(NULL, " ", &save))
			if (xin_chord(t, err, n) < 0)
				return -1;
		return 0;
	}
	case ACT_TYPE:
		return xin_text(a->arg, err, n);
	case ACT_CLICK:
		return xin_click(a->button, a->n, err, n);
	case ACT_SCROLL:
		return xin_scroll(a->dir, a->n, err, n);
	default:
		snprintf(err, n, "bu eylem burada çalışmaz");
		return -1;
	}
}
