#include "cmd.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "text.h"

#define MAXTOK 64

/*
 * The built-in commands, in commands.conf syntax. Phrases in Turkish and English.
 * Actions (act.h): mode, pdwm, spawn, app, key, type, click, scroll, say, ardai.
 * "kes", "dur", "sus", "tamam" are stop words (they stop everything), so no command
 * uses them; "onayla" / "approve" are kept for approvals.
 */
static const char *const builtin[] = {
	"[commands]",
	"komut modu | command mode = mode command",
	"uyku modu | uyu | sleep | sleep mode = mode wake",
	"yazı modu | dikte | dikte modu | dictation | dictation mode = mode dictate",

	"tag {n} | etiket {n} | masa {n} | masaüstü {n} | workspace {n} | desktop {n} = pdwm view tag={n}",
	"taşı {n} | gönder {n} | move to {n} | send to {n} = pdwm movetag tag={n}",
	"sonraki tag | sonraki masa | next tag | next workspace = pdwm shiftview step=1",
	"önceki tag | önceki masa | previous tag | previous workspace = pdwm shiftview step=-1",
	"sonraki pencere | next window = pdwm focusstack step=1",
	"önceki pencere | previous window = pdwm focusstack step=-1",
	"ana pencere | ana yap | öne al | zoom | make master = pdwm zoom",
	"pencereyi kapat | kapat | close | close window = pdwm killclient",
	"tam ekran | fullscreen | full screen = pdwm togglefullscreen",
	"yüzdür | yüzen | serbest bırak | floating | toggle floating = pdwm togglefloating",
	"sonraki yerleşim | yerleşimi değiştir | next layout = pdwm cyclelayout step=1",
	"önceki yerleşim | previous layout = pdwm cyclelayout step=-1",
	"barı gizle | barı göster | bar | toggle bar = pdwm togglebar",

	"terminal aç | yeni terminal | open terminal | new terminal = spawn st",
	"{w} aç | aç {w} | {w} başlat | open {w} | start {w} | launch {w} = app {w}",

	"tuş {key} | bas {key} | tuşla {key} | press {key} | key {key} = key {key}",
	"kopyala | copy = key ctrl+c",
	"yapıştır | paste = key ctrl+v",
	"cut = key ctrl+x",
	"geri al | undo = key ctrl+z",
	"yinele | redo = key ctrl+shift+z",
	"hepsini seç | tümünü seç | select all = key ctrl+a",
	"kaydet | save = key ctrl+s",
	"yeni sekme | new tab = key ctrl+t",
	"sekmeyi kapat | close tab = key ctrl+w",
	"sonraki sekme | next tab = key ctrl+Tab",
	"önceki sekme | previous tab = key ctrl+shift+Tab",
	"enter | giriş | return = key Return",
	"escape | esc | iptal | vazgeç | cancel = key Escape",
	"boşluk | space = key space",
	"geri sil | backspace = key BackSpace",
	"yukarı | up = key Up",
	"aşağı | down = key Down",
	"sola | left = key Left",
	"sağa | right = key Right",
	"sayfa aşağı | page down = key Next",
	"sayfa yukarı | page up = key Prior",
	"başa git | home = key Home",
	"sona git | end = key End",

	"aşağı kaydır | scroll down = scroll down 5",
	"aşağı kaydır {n} | scroll down {n} = scroll down {n}",
	"yukarı kaydır | scroll up = scroll up 5",
	"yukarı kaydır {n} | scroll up {n} = scroll up {n}",
	"sola kaydır | scroll left = scroll left 5",
	"sağa kaydır | scroll right = scroll right 5",
	"tıkla | click = click left",
	"sağ tıkla | right click = click right",
	"orta tıkla | middle click = click middle",
	"çift tıkla | double click = click double",

	"yaz {text} | type {text} = type {text}",

	"[dictation]",
	"yazı bitti | dikte bitti | yazmayı bitir | stop dictation | dictation off | end dictation = mode command",
	"yeni satır | alt satır | new line | newline = key Return",
	"yeni paragraf | new paragraph = key Return Return",
	"son kelimeyi sil | kelimeyi sil | delete word = key ctrl+BackSpace",
	"geri sil | backspace = key BackSpace",
	"tab tuşu | tab key = key Tab",
	NULL,
};

const char *
cmds_file(void)
{
	static char path[512];
	const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");

	if (x && *x)
		snprintf(path, sizeof path, "%s/phyos/ardai-voice/commands.conf", x);
	else
		snprintf(path, sizeof path, "%s/.config/phyos/ardai-voice/commands.conf",
			 h && *h ? h : "/tmp");
	return path;
}

static char *
trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		s++;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

static int
is_slot(const char *t)
{
	return !strcmp(t, "{n}") || !strcmp(t, "{key}") || !strcmp(t, "{w}") || !strcmp(t, "{text}");
}

/* one spelling: slots kept, every other word folded; 0 / -1 (bad slot or {text} not last) */
static int
fold_pattern(const char *in, char *out, size_t n, char *err, size_t errlen)
{
	char buf[CMD_PAT], *save, *t, f[CMD_PAT];
	size_t o = 0;

	snprintf(buf, sizeof buf, "%s", in);
	out[0] = 0;
	for (t = strtok_r(buf, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
		if (o && out[o - 1] != ' ' && o + 1 < n)
			out[o++] = ' ', out[o] = 0;
		if (strstr(out, "{text}")) {
			snprintf(err, errlen, "{text} must be the last word");
			return -1;
		}
		if (*t == '{') {
			if (!is_slot(t)) {
				snprintf(err, errlen, "unknown slot %s (use {n}, {key}, {w}, {text})", t);
				return -1;
			}
			snprintf(f, sizeof f, "%s", t);
		} else {
			text_fold(t, f, sizeof f);
		}
		if (o + strlen(f) + 1 >= n) {
			snprintf(err, errlen, "phrase too long");
			return -1;
		}
		memcpy(out + o, f, strlen(f) + 1);
		o += strlen(f);
	}
	while (o && out[o - 1] == ' ')
		out[--o] = 0;
	if (!o) {
		snprintf(err, errlen, "empty phrase");
		return -1;
	}
	return 0;
}

static int
add(struct cmds *c, const char *pat, const char *act, int line, int dict)
{
	if (c->n == c->cap) {
		int cap = c->cap ? c->cap * 2 : 128;
		struct cmd_rule *r = realloc(c->r, sizeof *r * (size_t)cap);

		if (!r)
			return -1;
		c->r = r;
		c->cap = cap;
	}
	snprintf(c->r[c->n].pat, sizeof c->r[c->n].pat, "%s", pat);
	snprintf(c->r[c->n].act, sizeof c->r[c->n].act, "%s", act);
	c->r[c->n].line = line;
	c->r[c->n].dictation = dict;
	c->n++;
	return 0;
}

/* one "phrase | phrase = action" line; *dict follows [dictation] / [commands] */
static int
parse_line(struct cmds *c, char *line, int ln, int *dict, char *err, size_t errlen)
{
	char *k = trim(line), *eq, *act, *save, *p, pat[CMD_PAT];

	if (!*k || *k == '#' || *k == ';')
		return 0;
	if (!strcmp(k, "[dictation]")) {
		*dict = 1;
		return 0;
	}
	if (!strcmp(k, "[commands]")) {
		*dict = 0;
		return 0;
	}
	if (!(eq = strchr(k, '='))) {
		snprintf(err, errlen, "no '=' on the line");
		return -1;
	}
	*eq = 0;
	act = trim(eq + 1);
	if (!*act) {
		snprintf(err, errlen, "no action after '='");
		return -1;
	}
	for (p = strtok_r(k, "|", &save); p; p = strtok_r(NULL, "|", &save)) {
		if (fold_pattern(trim(p), pat, sizeof pat, err, errlen) < 0)
			return -1;
		if (add(c, pat, act, ln, *dict) < 0) {
			snprintf(err, errlen, "out of memory");
			return -1;
		}
	}
	return 0;
}

int
cmds_load(struct cmds *c, const char *path, char *err, size_t errlen)
{
	char line[1024], e[200];
	int ln = 0, dict = 0;
	FILE *f;

	memset(c, 0, sizeof *c);
	if (!path)
		path = cmds_file();
	snprintf(c->path, sizeof c->path, "%s", path);
	f = fopen(path, "r");
	if (!f && errno != ENOENT) {
		snprintf(err, errlen, "%s: %s", path, strerror(errno));
		return -1;
	}
	while (f && fgets(line, sizeof line, f)) {
		ln++;
		if (parse_line(c, line, ln, &dict, e, sizeof e) < 0) {
			snprintf(err, errlen, "%s:%d: %s", path, ln, e);
			fclose(f);
			cmds_free(c);
			return -1;
		}
	}
	if (f)
		fclose(f);
	dict = 0;
	for (int i = 0; builtin[i]; i++) {
		snprintf(line, sizeof line, "%s", builtin[i]);
		if (parse_line(c, line, 0, &dict, e, sizeof e) < 0) {
			snprintf(err, errlen, "built-in command %d: %s", i, e);
			cmds_free(c);
			return -1;
		}
	}
	return 0;
}

void
cmds_free(struct cmds *c)
{
	free(c->r);
	c->r = NULL;
	c->n = c->cap = 0;
}

/* ---- numbers ---- */

enum { W_NONE, W_UNIT, W_TEEN, W_TENS, W_HUNDRED, W_THOUSAND, W_ZERO, W_AND };

static int
num_word(const char *t, int *v)
{
	static const struct {
		const char *w;
		int kind, v;
	} tab[] = {
		{"sıfır", W_ZERO, 0},    {"zero", W_ZERO, 0},       {"bir", W_UNIT, 1},
		{"iki", W_UNIT, 2},      {"üç", W_UNIT, 3},         {"dört", W_UNIT, 4},
		{"beş", W_UNIT, 5},      {"altı", W_UNIT, 6},       {"yedi", W_UNIT, 7},
		{"sekiz", W_UNIT, 8},    {"dokuz", W_UNIT, 9},      {"on", W_TENS, 10},
		{"yirmi", W_TENS, 20},   {"otuz", W_TENS, 30},      {"kırk", W_TENS, 40},
		{"elli", W_TENS, 50},    {"altmış", W_TENS, 60},    {"yetmiş", W_TENS, 70},
		{"seksen", W_TENS, 80},  {"doksan", W_TENS, 90},    {"yüz", W_HUNDRED, 100},
		{"bin", W_THOUSAND, 1000},
		{"one", W_UNIT, 1},      {"two", W_UNIT, 2},        {"three", W_UNIT, 3},
		{"four", W_UNIT, 4},     {"five", W_UNIT, 5},       {"six", W_UNIT, 6},
		{"seven", W_UNIT, 7},    {"eight", W_UNIT, 8},      {"nine", W_UNIT, 9},
		{"ten", W_TEEN, 10},     {"eleven", W_TEEN, 11},    {"twelve", W_TEEN, 12},
		{"thirteen", W_TEEN, 13}, {"fourteen", W_TEEN, 14}, {"fifteen", W_TEEN, 15},
		{"sixteen", W_TEEN, 16}, {"seventeen", W_TEEN, 17}, {"eighteen", W_TEEN, 18},
		{"nineteen", W_TEEN, 19}, {"twenty", W_TENS, 20},   {"thirty", W_TENS, 30},
		{"forty", W_TENS, 40},   {"fifty", W_TENS, 50},     {"sixty", W_TENS, 60},
		{"seventy", W_TENS, 70}, {"eighty", W_TENS, 80},    {"ninety", W_TENS, 90},
		{"hundred", W_HUNDRED, 100}, {"thousand", W_THOUSAND, 1000}, {"and", W_AND, 0},
	};

	for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++)
		if (!strcmp(t, tab[i].w)) {
			*v = tab[i].v;
			return tab[i].kind;
		}
	return W_NONE;
}

static int
all_digits(const char *t)
{
	size_t n = strlen(t);

	if (!n || n > 6)
		return 0;
	for (size_t i = 0; i < n; i++)
		if (!isdigit((unsigned char)t[i]))
			return 0;
	return 1;
}

int
cmd_number(char *const *tok, int ntok, int *used, long *val)
{
	long total = 0, cur = 0;
	int unit = 0, tens = 0, hundred = 0, thousand = 0, best = 0, v;
	long bestv = 0;

	if (ntok <= 0)
		return 0;
	if (all_digits(tok[0])) {
		*used = 1;
		*val = strtol(tok[0], NULL, 10);
		return 1;
	}
	for (int i = 0; i < ntok; i++) {
		int k = num_word(tok[i], &v);

		if (k == W_NONE)
			break;
		if (k == W_ZERO) {
			if (i == 0) {
				best = 1;
				bestv = 0;
			}
			break; /* zero is a number alone */
		}
		if (k == W_AND) {
			if (!best)
				break;
			continue; /* "two hundred and five": it only counts with what follows */
		}
		if (k == W_UNIT) {
			if (unit)
				break; /* "üç dört" is two numbers */
			cur += v;
			unit = 1;
		} else if (k == W_TEEN) {
			if (unit || tens)
				break;
			cur += v;
			unit = tens = 1;
		} else if (k == W_TENS) {
			if (unit || tens)
				break;
			cur += v;
			tens = 1;
		} else if (k == W_HUNDRED) {
			if (hundred || tens)
				break;
			cur = (cur ? cur : 1) * 100;
			hundred = 1;
			unit = tens = 0;
		} else if (k == W_THOUSAND) {
			if (thousand)
				break;
			total += (cur ? cur : 1) * 1000;
			cur = 0;
			thousand = 1;
			unit = tens = hundred = 0;
		}
		best = i + 1;
		bestv = total + cur;
	}
	if (!best)
		return 0;
	*used = best;
	*val = bestv;
	return 1;
}

/* ---- keys ---- */

const char *
cmd_keyname(const char *t, int *modifier)
{
	static const struct {
		const char *w, *k;
		int mod;
	} tab[] = {
		{"ctrl", "ctrl", 1},      {"control", "ctrl", 1},    {"kontrol", "ctrl", 1},
		{"kontrolü", "ctrl", 1},  {"shift", "shift", 1},     {"şift", "shift", 1},
		{"alt", "alt", 1},        {"super", "super", 1},     {"süper", "super", 1},
		{"windows", "super", 1},  {"win", "super", 1},       {"mod", "super", 1},
		{"meta", "super", 1},
		{"enter", "Return", 0},   {"return", "Return", 0},   {"giriş", "Return", 0},
		{"tab", "Tab", 0},        {"esc", "Escape", 0},      {"escape", "Escape", 0},
		{"space", "space", 0},    {"boşluk", "space", 0},    {"backspace", "BackSpace", 0},
		{"delete", "Delete", 0},  {"del", "Delete", 0},      {"sil", "Delete", 0},
		{"up", "Up", 0},          {"yukarı", "Up", 0},       {"down", "Down", 0},
		{"aşağı", "Down", 0},     {"left", "Left", 0},       {"sol", "Left", 0},
		{"right", "Right", 0},    {"sağ", "Right", 0},       {"home", "Home", 0},
		{"end", "End", 0},        {"insert", "Insert", 0},   {"print", "Print", 0},
		/* Turkish letter names, as Whisper writes them */
		{"be", "b", 0},  {"ce", "c", 0},  {"de", "d", 0},  {"fe", "f", 0},  {"ge", "g", 0},
		{"he", "h", 0},  {"je", "j", 0},  {"ke", "k", 0},  {"le", "l", 0},  {"me", "m", 0},
		{"ne", "n", 0},  {"pe", "p", 0},  {"re", "r", 0},  {"se", "s", 0},  {"te", "t", 0},
		{"ve", "v", 0},  {"ye", "y", 0},  {"ze", "z", 0},  {"ku", "q", 0},
		/* digits said as words */
		{"sıfır", "0", 0}, {"bir", "1", 0}, {"iki", "2", 0}, {"üç", "3", 0}, {"dört", "4", 0},
		{"beş", "5", 0}, {"altı", "6", 0}, {"yedi", "7", 0}, {"sekiz", "8", 0},
		{"dokuz", "9", 0}, {"zero", "0", 0}, {"one", "1", 0}, {"two", "2", 0},
		{"three", "3", 0}, {"four", "4", 0}, {"five", "5", 0}, {"six", "6", 0},
		{"seven", "7", 0}, {"eight", "8", 0}, {"nine", "9", 0},
	};
	static char one[4];
	size_t n = strlen(t);

	*modifier = 0;
	for (size_t i = 0; i < sizeof tab / sizeof tab[0]; i++)
		if (!strcmp(t, tab[i].w)) {
			*modifier = tab[i].mod;
			return tab[i].k;
		}
	/* a single letter or digit */
	if (n == 1 && (islower((unsigned char)t[0]) || isdigit((unsigned char)t[0]))) {
		one[0] = t[0];
		one[1] = 0;
		return one;
	}
	/* f1 .. f12 */
	if ((t[0] == 'f') && n >= 2 && n <= 3 && isdigit((unsigned char)t[1]) &&
	    (n == 2 || isdigit((unsigned char)t[2]))) {
		int k = atoi(t + 1);

		if (k >= 1 && k <= 12) {
			snprintf(one, sizeof one, "F%d", k);
			return one;
		}
	}
	return NULL;
}

/*
 * tok[0..k) as a chord: modifiers, then exactly one key at the end (or one key alone).
 * Into out as "ctrl+shift+t". 0 / -1.
 */
static int
chord(char *const *tok, int k, char *out, size_t n)
{
	size_t o = 0;

	out[0] = 0;
	for (int i = 0; i < k; i++) {
		int mod;
		const char *name = cmd_keyname(tok[i], &mod);

		if (!name || (mod && i == k - 1 && k > 1) || (!mod && i != k - 1))
			return -1;
		if (o + strlen(name) + 2 >= n)
			return -1;
		if (o)
			out[o++] = '+';
		memcpy(out + o, name, strlen(name) + 1);
		o += strlen(name);
	}
	return k ? 0 : -1;
}

/* ---- matching ---- */

struct slots {
	char n[24], key[96], w[64], text[CMD_ACT];
};

static int
split(char *s, char **tok, int max)
{
	int n = 0;
	char *save, *t;

	for (t = strtok_r(s, " ", &save); t && n < max; t = strtok_r(NULL, " ", &save))
		tok[n++] = t;
	return n;
}

static int
match(char **p, int np, char **t, int nt, struct slots *s)
{
	if (!np)
		return nt == 0;
	if (!strcmp(p[0], "{n}")) {
		int used;
		long v;

		if (!cmd_number(t, nt, &used, &v))
			return 0;
		/* the longest number first, then shorter ones ("on" of "on beş" ...) */
		for (int k = used; k >= 1; k--) {
			int u2;
			long v2;

			if (k != used && !(cmd_number(t, k, &u2, &v2) && u2 == k))
				continue;
			if (k != used)
				v = v2;
			snprintf(s->n, sizeof s->n, "%ld", v);
			if (match(p + 1, np - 1, t + k, nt - k, s))
				return 1;
		}
		return 0;
	}
	if (!strcmp(p[0], "{key}")) {
		for (int k = nt < 6 ? nt : 6; k >= 1; k--)
			if (chord(t, k, s->key, sizeof s->key) == 0 &&
			    match(p + 1, np - 1, t + k, nt - k, s))
				return 1;
		return 0;
	}
	if (!strcmp(p[0], "{w}")) {
		if (!nt)
			return 0;
		snprintf(s->w, sizeof s->w, "%s", t[0]);
		return match(p + 1, np - 1, t + 1, nt - 1, s);
	}
	if (!strcmp(p[0], "{text}")) {
		size_t o = 0;

		if (!nt)
			return 0;
		s->text[0] = 0;
		for (int i = 0; i < nt; i++) {
			size_t l = strlen(t[i]);

			if (o + l + 2 >= sizeof s->text)
				break;
			if (o)
				s->text[o++] = ' ';
			memcpy(s->text + o, t[i], l + 1);
			o += l;
		}
		return 1;
	}
	if (!nt || strcmp(p[0], t[0]))
		return 0;
	return match(p + 1, np - 1, t + 1, nt - 1, s);
}

static void
expand(const char *act, const struct slots *s, char *out, size_t n)
{
	size_t o = 0;

	while (*act && o + 1 < n) {
		const char *v = NULL;
		size_t skip = 0;

		if (!strncmp(act, "{n}", 3))
			v = s->n, skip = 3;
		else if (!strncmp(act, "{key}", 5))
			v = s->key, skip = 5;
		else if (!strncmp(act, "{w}", 3))
			v = s->w, skip = 3;
		else if (!strncmp(act, "{text}", 6))
			v = s->text, skip = 6;
		if (v) {
			size_t l = strlen(v);

			if (o + l >= n)
				l = n - o - 1;
			memcpy(out + o, v, l);
			o += l;
			act += skip;
		} else {
			out[o++] = *act++;
		}
	}
	out[o] = 0;
}

int
cmds_match(const struct cmds *c, const char *heard, int dictation, char *act, size_t n)
{
	char folded[1024], *t[MAXTOK];
	int nt;

	text_fold(heard, folded, sizeof folded);
	nt = split(folded, t, MAXTOK);
	if (!nt)
		return 0;
	for (int i = 0; i < c->n; i++) {
		char pat[CMD_PAT], *p[MAXTOK];
		struct slots s;
		int np;

		if (c->r[i].dictation != (dictation != 0))
			continue;
		memset(&s, 0, sizeof s);
		snprintf(pat, sizeof pat, "%s", c->r[i].pat);
		np = split(pat, p, MAXTOK);
		if (!match(p, np, t, nt, &s))
			continue;
		if (!strcmp(c->r[i].act, "-"))
			return 0;
		expand(c->r[i].act, &s, act, n);
		return 1;
	}
	return 0;
}
