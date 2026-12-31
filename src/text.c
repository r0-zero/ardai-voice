#include "text.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- folding ---- */

/* length of the UTF-8 sequence that starts with c (1 for a stray byte) */
static int
u8len(unsigned char c)
{
	if (c >= 0xf0)
		return 4;
	if (c >= 0xe0)
		return 3;
	if (c >= 0xc0)
		return 2;
	return 1;
}

/*
 * one character of s folded into o (Turkish lower case); returns bytes consumed. Writes
 * nothing and sets *sep for a separator (space, punctuation, symbols, emoji).
 */
static int
fold_char(const char *s, char *o, int *olen, int *sep)
{
	const unsigned char *u = (const unsigned char *)s;
	int l = u8len(u[0]);

	*sep = 0;
	*olen = 0;
	if (l == 1) {
		if (isalnum(u[0])) {
			if (u[0] == 'I') { /* dotless ı */
				o[0] = (char)0xc4, o[1] = (char)0xb1, *olen = 2;
			} else {
				o[0] = (char)tolower(u[0]), *olen = 1;
			}
		} else {
			*sep = 1;
		}
		return 1;
	}
	if (l == 2 && u[1]) {
		unsigned a = u[0], b = u[1];

		if (a == 0xc4 && b == 0xb0) { /* İ */
			o[0] = 'i', *olen = 1;
			return 2;
		}
		if (a == 0xc3 && b >= 0x80 && b <= 0x9e && b != 0x97)
			b += 0x20; /* Latin-1 capitals: Ç Ö Ü ... */
		else if ((a == 0xc4 || a == 0xc5) && !(b & 1) && !(a == 0xc4 && b == 0xb0))
			b += 1; /* Ğ Ş and other Latin Extended-A pairs */
		if (a == 0xc2 || (a == 0xc3 && b == 0xb7)) { /* « » ° · ÷ ... */
			*sep = 1;
			return 2;
		}
		o[0] = (char)a, o[1] = (char)b, *olen = 2;
		return 2;
	}
	/* three and four byte sequences: quotes, dashes, ellipsis, emoji */
	*sep = 1;
	for (int i = 1; i < l; i++)
		if (!u[i])
			return i;
	return l;
}

void
text_fold(const char *in, char *out, size_t n)
{
	size_t o = 0;
	int space = 1, sep, l;
	char c[4];

	if (!n)
		return;
	while (*in && o + 5 < n) {
		in += fold_char(in, c, &l, &sep);
		if (sep) {
			if (!space)
				out[o++] = ' ';
			space = 1;
			continue;
		}
		memcpy(out + o, c, l);
		o += l;
		space = 0;
	}
	while (o && out[o - 1] == ' ')
		o--;
	out[o] = 0;
}

/* ---- wake and stop words ---- */

struct tok {
	int start, end; /* bytes in the original text */
	char fold[64];
};

static int
tokens(const char *s, struct tok *t, int max)
{
	int n = 0, i = 0, l, sep, in = 0;
	char c[4];

	while (s[i] && n < max) {
		int used = fold_char(s + i, c, &l, &sep);

		if (sep) {
			if (in)
				n++;
			in = 0;
		} else {
			if (!in) {
				t[n].start = i;
				t[n].fold[0] = 0;
			}
			in = 1;
			t[n].end = i + used;
			if (strlen(t[n].fold) + l < sizeof t[n].fold)
				strncat(t[n].fold, c, l);
		}
		i += used;
	}
	if (in && n < max)
		n++;
	return n;
}

static int
is_word(const char *w, char (*words)[64], int nwords)
{
	char f[64];

	for (int i = 0; i < nwords; i++) {
		text_fold(words[i], f, sizeof f);
		if (!strcmp(w, f))
			return 1;
	}
	return 0;
}

int
text_wake(const char *text, char (*words)[64], int nwords)
{
	struct tok t[8];
	int n = tokens(text, t, 8), end = -1;
	char two[130];

	/* "hey ardai", "tamam ardai": the name within the first three words */
	for (int i = 0; i < n && i < 3 && end < 0; i++) {
		if (i + 1 < n) {
			snprintf(two, sizeof two, "%s %s", t[i].fold, t[i + 1].fold);
			if (is_word(two, words, nwords))
				end = t[i + 1].end;
		}
		if (end < 0 && is_word(t[i].fold, words, nwords))
			end = t[i].end;
	}
	if (end < 0)
		return -1;
	/* the comma, dots or spaces after the name are not part of the question */
	while (text[end] && (text[end] == ',' || text[end] == '.' || text[end] == '!' ||
			     text[end] == '?' || text[end] == ':' || text[end] == ';' ||
			     isspace((unsigned char)text[end])))
		end++;
	return end;
}

int
text_is_stop(const char *text, char (*words)[64], int nwords)
{
	char f[256];

	text_fold(text, f, sizeof f);
	return *f && is_word(f, words, nwords);
}

/* ---- language ---- */

static int
has_word(const char *folded, const char *const *list)
{
	char w[48];
	int score = 0;
	const char *p = folded;

	while (*p) {
		size_t l = strcspn(p, " ");

		if (l < sizeof w) {
			memcpy(w, p, l);
			w[l] = 0;
			for (int i = 0; list[i]; i++)
				if (!strcmp(w, list[i]))
					score++;
		}
		p += l;
		while (*p == ' ')
			p++;
	}
	return score;
}

const char *
text_lang(const char *s, const char *fallback)
{
	static const char *const tr[] = {"ve", "bir", "bu", "için", "ile", "da", "de", "ne",
					 "değil", "var", "yok", "ama", "çok", "şu", "mi", "mı",
					 "evet", "hayır", "olarak", "gibi", "daha", "sonra", "şimdi",
					 "tamam", "ben", "sen", "biz", "onu", "bunu", NULL};
	static const char *const en[] = {"the", "and", "is", "are", "of", "to", "in", "it",
					 "you", "that", "this", "for", "with", "on", "was", "not",
					 "be", "have", "has", "what", "can", "will", "all", "okay",
					 NULL};
	char f[1024];
	const unsigned char *u = (const unsigned char *)s;
	int t = 0, e;

	/* letters only Turkish has here: ğ ı ş İ (and the common ç ö ü) */
	for (; *u; u++)
		if ((u[0] == 0xc4 && (u[1] == 0x9e || u[1] == 0x9f || u[1] == 0xb0 || u[1] == 0xb1)) ||
		    (u[0] == 0xc5 && (u[1] == 0x9e || u[1] == 0x9f)))
			t += 2;
		else if (u[0] == 0xc3 && (u[1] == 0xa7 || u[1] == 0xb6 || u[1] == 0xbc || u[1] == 0x87 ||
					  u[1] == 0x96 || u[1] == 0x9c))
			t += 1;
	text_fold(s, f, sizeof f);
	t += 2 * has_word(f, tr);
	e = 2 * has_word(f, en);
	if (t > e)
		return "tr";
	if (e > t)
		return "en";
	return fallback && !strcmp(fallback, "en") ? "en" : "tr";
}

/* ---- numbers ---- */

static size_t
add(char *out, size_t cap, size_t len, const char *w)
{
	size_t wl = strlen(w);

	if (len && len + 1 < cap)
		out[len++] = ' ';
	if (len + wl < cap) {
		memcpy(out + len, w, wl);
		len += wl;
	}
	out[len < cap ? len : cap - 1] = 0;
	return len;
}

/* 0..999 in Turkish; "bir yüz" is just "yüz" */
static size_t
tr_hundreds(int n, char *out, size_t cap, size_t len)
{
	static const char *const ones[] = {"", "bir", "iki", "üç", "dört", "beş", "altı", "yedi",
					   "sekiz", "dokuz"};
	static const char *const tens[] = {"", "on", "yirmi", "otuz", "kırk", "elli", "altmış",
					   "yetmiş", "seksen", "doksan"};

	if (n >= 100) {
		if (n / 100 > 1)
			len = add(out, cap, len, ones[n / 100]);
		len = add(out, cap, len, "yüz");
	}
	if (n % 100 >= 10)
		len = add(out, cap, len, tens[n % 100 / 10]);
	if (n % 10)
		len = add(out, cap, len, ones[n % 10]);
	return len;
}

size_t
text_tr_number(long long n, char *out, size_t cap)
{
	static const char *const big[] = {"", "bin", "milyon", "milyar", "trilyon", "katrilyon"};
	int groups[7], ng = 0;
	size_t len = 0;

	if (!cap)
		return 0;
	out[0] = 0;
	if (n < 0) {
		len = add(out, cap, len, "eksi");
		n = -n;
	}
	if (n == 0)
		return add(out, cap, len, "sıfır");
	while (n && ng < 7) {
		groups[ng++] = (int)(n % 1000);
		n /= 1000;
	}
	for (int g = ng - 1; g >= 0; g--) {
		if (!groups[g])
			continue;
		if (!(g == 1 && groups[g] == 1)) /* "bin", not "bir bin" */
			len = tr_hundreds(groups[g], out, cap, len);
		if (g)
			len = add(out, cap, len, big[g]);
	}
	return len;
}

static size_t
en_hundreds(int n, char *out, size_t cap, size_t len)
{
	static const char *const ones[] = {"", "one", "two", "three", "four", "five", "six",
					   "seven", "eight", "nine", "ten", "eleven", "twelve",
					   "thirteen", "fourteen", "fifteen", "sixteen", "seventeen",
					   "eighteen", "nineteen"};
	static const char *const tens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty",
					   "seventy", "eighty", "ninety"};

	if (n >= 100) {
		len = add(out, cap, len, ones[n / 100]);
		len = add(out, cap, len, "hundred");
	}
	n %= 100;
	if (n >= 20) {
		len = add(out, cap, len, tens[n / 10]);
		if (n % 10)
			len = add(out, cap, len, ones[n % 10]);
	} else if (n) {
		len = add(out, cap, len, ones[n]);
	}
	return len;
}

static size_t
en_number(long long n, char *out, size_t cap)
{
	static const char *const big[] = {"", "thousand", "million", "billion", "trillion"};
	int groups[6], ng = 0;
	size_t len = 0;

	out[0] = 0;
	if (n < 0) {
		len = add(out, cap, len, "minus");
		n = -n;
	}
	if (n == 0)
		return add(out, cap, len, "zero");
	while (n && ng < 5) {
		groups[ng++] = (int)(n % 1000);
		n /= 1000;
	}
	for (int g = ng - 1; g >= 0; g--) {
		if (!groups[g])
			continue;
		len = en_hundreds(groups[g], out, cap, len);
		if (g)
			len = add(out, cap, len, big[g]);
	}
	return len;
}

static size_t
number(long long n, int tr, char *out, size_t cap)
{
	return tr ? text_tr_number(n, out, cap) : en_number(n, out, cap);
}

/* the digits of a fraction one by one when it starts with 0 ("0,05": sıfır virgül sıfır beş) */
static size_t
fraction(const char *d, size_t nd, int tr, char *out, size_t cap)
{
	char w[160];
	size_t len = 0;

	out[0] = 0;
	if (nd <= 3 && d[0] != '0') {
		long long v = strtoll(d, NULL, 10);

		number(v, tr, w, sizeof w);
		return add(out, cap, 0, w);
	}
	for (size_t i = 0; i < nd && i < 12; i++) {
		number(d[i] - '0', tr, w, sizeof w);
		len = add(out, cap, len, w);
	}
	return len;
}

/* ---- speakable text ---- */

struct sbuf {
	char *p;
	size_t n, len;
};

static void
sb_put(struct sbuf *b, const char *s, size_t l)
{
	if (b->len + l + 1 >= b->n)
		l = b->n > b->len + 1 ? b->n - b->len - 1 : 0;
	memcpy(b->p + b->len, s, l);
	b->len += l;
	b->p[b->len] = 0;
}

static void
sb_word(struct sbuf *b, const char *w)
{
	if (b->len && b->p[b->len - 1] != ' ')
		sb_put(b, " ", 1);
	sb_put(b, w, strlen(w));
}

/* reads a number at s (digits with . , : inside) and writes it as words; returns bytes used */
static size_t
speak_number(const char *s, int tr, struct sbuf *b)
{
	char w[256], w2[256];
	size_t i = 0, a, dl;
	long long v;

	while (isdigit((unsigned char)s[i]))
		i++;
	a = i;
	/* 18:30 */
	if (s[i] == ':' && isdigit((unsigned char)s[i + 1]) && isdigit((unsigned char)s[i + 2]) &&
	    !isdigit((unsigned char)s[i + 3]) && a <= 2) {
		number(strtoll(s, NULL, 10), tr, w, sizeof w);
		sb_word(b, w);
		v = strtoll(s + i + 1, NULL, 10);
		if (v || !tr) {
			if (v < 10 && !tr)
				sb_word(b, "oh");
			number(v, tr, w, sizeof w);
			sb_word(b, w);
		}
		return i + 3;
	}
	/* Turkish thousands: 1.250.000; English thousands: 1,250,000 */
	char tsep = tr ? '.' : ',', dsep = tr ? ',' : '.';
	if (a <= 3 && s[i] == tsep && isdigit((unsigned char)s[i + 1])) {
		char digits[32];
		size_t nd = 0, j = 0, ok = 1;

		while (j < a)
			digits[nd++] = s[j++];
		while (s[j] == tsep) {
			int k;

			for (k = 1; k <= 3; k++)
				if (!isdigit((unsigned char)s[j + k]))
					break;
			if (k != 4 || isdigit((unsigned char)s[j + 4])) {
				ok = 0;
				break;
			}
			if (nd + 3 >= sizeof digits) {
				ok = 0;
				break;
			}
			memcpy(digits + nd, s + j + 1, 3);
			nd += 3;
			j += 4;
		}
		if (ok) {
			digits[nd] = 0;
			number(strtoll(digits, NULL, 10), tr, w, sizeof w);
			sb_word(b, w);
			i = j;
			a = 0; /* the fraction below is read from i */
			if (s[i] == dsep && isdigit((unsigned char)s[i + 1])) {
				dl = strspn(s + i + 1, "0123456789");
				fraction(s + i + 1, dl, tr, w2, sizeof w2);
				sb_word(b, tr ? "virgül" : "point");
				sb_word(b, w2);
				i += 1 + dl;
			}
			return i;
		}
	}
	v = a > 15 ? 0 : strtoll(s, NULL, 10);
	if (a > 15) { /* a long id: digit by digit */
		for (size_t k = 0; k < a; k++) {
			number(s[k] - '0', tr, w, sizeof w);
			sb_word(b, w);
		}
	} else {
		number(v, tr, w, sizeof w);
		sb_word(b, w);
	}
	/* 3,5 (tr) / 3.5 (en); 1.2.3 versions as "nokta" / "point" */
	while ((s[i] == '.' || s[i] == ',') && isdigit((unsigned char)s[i + 1])) {
		const char *word = s[i] == dsep ? (tr ? "virgül" : "point") : (tr ? "nokta" : "point");

		dl = strspn(s + i + 1, "0123456789");
		if (s[i] == dsep)
			fraction(s + i + 1, dl, tr, w2, sizeof w2);
		else
			number(dl > 15 ? 0 : strtoll(s + i + 1, NULL, 10), tr, w2, sizeof w2);
		sb_word(b, word);
		sb_word(b, w2);
		i += 1 + dl;
	}
	return i;
}

void
text_speakable(const char *in, const char *lang, char *out, size_t n)
{
	struct sbuf b = {out, n, 0};
	int tr = !lang || strcmp(lang, "en");
	int line_start = 1;
	const char *s = in;

	if (!n)
		return;
	out[0] = 0;
	while (*s) {
		unsigned char c = (unsigned char)*s;

		/* markdown at the start of a line: # headings, - * + bullets, 1. numbers, > quotes */
		if (line_start) {
			const char *p = s;

			while (*p == ' ' || *p == '\t')
				p++;
			while (*p == '#' || *p == '>')
				p++;
			if ((*p == '-' || *p == '*' || *p == '+') && p[1] == ' ')
				p += 2;
			else if (isdigit((unsigned char)*p)) {
				const char *q = p;

				while (isdigit((unsigned char)*q))
					q++;
				if ((*q == '.' || *q == ')') && q[1] == ' ')
					p = q + 2;
			}
			while (*p == ' ')
				p++;
			s = p;
			line_start = 0;
			continue;
		}
		if (c == '\n') {
			/* a line break is a pause */
			if (b.len && !strchr(".!?:;,", b.p[b.len - 1]))
				sb_put(&b, ",", 1);
			sb_put(&b, " ", 1);
			s++;
			line_start = 1;
			continue;
		}
		/* [text](url) -> text */
		if (c == '[') {
			const char *close = strchr(s, ']');

			if (close && close[1] == '(' && strchr(close, ')')) {
				sb_put(&b, s + 1, (size_t)(close - s - 1));
				s = strchr(close, ')') + 1;
				continue;
			}
		}
		if (!strncmp(s, "http://", 7) || !strncmp(s, "https://", 8) || !strncmp(s, "www.", 4)) {
			sb_word(&b, tr ? "bağlantı" : "a link");
			while (*s && !isspace((unsigned char)*s) && *s != ')')
				s++;
			continue;
		}
		if (c == '*' || c == '_' || c == '`' || c == '~' || c == '|' || c == '#') {
			/* emphasis and code marks; a table's | is a pause; _ inside a word is a space */
			if (c == '|' && b.len && b.p[b.len - 1] != ',')
				sb_put(&b, ",", 1);
			else if (c == '_' && b.len && isalnum((unsigned char)b.p[b.len - 1]) &&
				 isalnum((unsigned char)s[1]))
				sb_put(&b, " ", 1);
			s++;
			continue;
		}
		if (c == '%' && isdigit((unsigned char)s[1]) && tr) {
			sb_word(&b, "yüzde");
			sb_put(&b, " ", 1);
			s++;
			continue;
		}
		if (isdigit(c) && (!b.len || !isalpha((unsigned char)b.p[b.len - 1]))) {
			s += speak_number(s, tr, &b);
			if (*s == '%' && !tr) {
				sb_word(&b, "percent");
				s++;
			} else if (*s == '%') {
				s++;
			}
			/* 12'de -> "on iki de" reads as one word to the voice */
			if (*s == '\'' && isalpha((unsigned char)s[1]))
				s++;
			continue;
		}
		if (c >= 0xf0) { /* emoji and other symbols outside the BMP */
			s += 4;
			continue;
		}
		if (c == 0xe2 && (unsigned char)s[1] >= 0x86 && (unsigned char)s[1] <= 0x9f) {
			/* arrows, boxes, dingbats, ✓ ✗ ... */
			if (!strncmp(s, "\xe2\x86\x92", 3)) /* → */
				sb_word(&b, tr ? "sonra" : "then");
			s += 3;
			continue;
		}
		if (c == ' ' && b.len && b.p[b.len - 1] == ' ') {
			s++;
			continue;
		}
		sb_put(&b, s, 1);
		s++;
	}
	/* trailing spaces and commas */
	while (b.len && (b.p[b.len - 1] == ' ' || b.p[b.len - 1] == ','))
		b.p[--b.len] = 0;
}

/* ---- sentences ---- */

void
text_split_init(struct text_split *s, const char *lang)
{
	memset(s, 0, sizeof *s);
	snprintf(s->lang, sizeof s->lang, "%s", lang && *lang ? lang : "tr");
}

static void
append(struct text_split *s, const char *p, size_t l)
{
	if (s->len + l >= sizeof s->buf)
		l = sizeof s->buf - 1 - s->len;
	memcpy(s->buf + s->len, p, l);
	s->len += l;
	s->buf[s->len] = 0;
}

void
text_split_feed(struct text_split *s, const char *piece)
{
	const char *p = piece;

	/* ``` toggles code; a fence split across pieces is caught by keeping "``" pending */
	while (*p) {
		const char *f = strstr(p, "```");

		if (!f) {
			if (!s->in_code)
				append(s, p, strlen(p));
			break;
		}
		if (!s->in_code) {
			append(s, p, (size_t)(f - p));
			if (!s->said_code) {
				const char *note = strcmp(s->lang, "en") ? "\nKodu ekranda gösteriyorum.\n"
									 : "\nThe code is on the screen.\n";
				append(s, note, strlen(note));
				s->said_code = 1;
			}
		}
		s->in_code = !s->in_code;
		p = f + 3;
	}
}

static int
is_abbrev(const char *buf, size_t dot)
{
	static const char *const ab[] = {"vb", "vs", "örn", "dr", "mr", "mrs", "bkz", "sn",
					 "no", "yy", "inc", "etc", "eg", "ie", "st", "prof", NULL};
	size_t st = dot;
	char w[16], f[32];

	while (st && !isspace((unsigned char)buf[st - 1]) && buf[st - 1] != '(')
		st--;
	if (dot - st == 0 || dot - st >= sizeof w)
		return 0;
	memcpy(w, buf + st, dot - st);
	w[dot - st] = 0;
	if (dot - st == 1 && isupper((unsigned char)w[0])) /* initials: A. Yılmaz */
		return 1;
	text_fold(w, f, sizeof f);
	for (int i = 0; ab[i]; i++)
		if (!strcmp(f, ab[i]))
			return 1;
	return 0;
}

static int
take(struct text_split *s, size_t end, char *out, size_t n)
{
	size_t st = 0, l;

	while (st < end && isspace((unsigned char)s->buf[st]))
		st++;
	l = end - st;
	while (l && isspace((unsigned char)s->buf[st + l - 1]))
		l--;
	if (l >= n)
		l = n - 1;
	memcpy(out, s->buf + st, l);
	out[l] = 0;
	memmove(s->buf, s->buf + end, s->len - end + 1);
	s->len -= end;
	if (!l)
		return 0;
	s->first_done = 1;
	return 1;
}

int
text_split_next(struct text_split *s, char *out, size_t n)
{
	for (;;) {
		size_t i, cut = 0;

		for (i = 0; i < s->len && !cut; i++) {
			char c = s->buf[i];

			if (c == '\n') {
				cut = i + 1;
			} else if ((c == '.' || c == '!' || c == '?' || c == ':' || c == ';') &&
				   i + 1 < s->len && isspace((unsigned char)s->buf[i + 1])) {
				if (c == '.' && is_abbrev(s->buf, i))
					continue;
				if (c == ':' && s->buf[i + 1] != '\n')
					continue; /* "Not: ..." goes on in the same sentence */
				cut = i + 1;
			} else if ((unsigned char)c == 0xe2 && i + 3 < s->len &&
				   (unsigned char)s->buf[i + 1] == 0x80 &&
				   (unsigned char)s->buf[i + 2] == 0xa6 &&
				   isspace((unsigned char)s->buf[i + 3])) { /* … */
				cut = i + 3;
			}
		}
		/* the first sentence goes early, at a comma, so ardai starts speaking sooner */
		if (!cut && !s->first_done && s->len >= 70) {
			for (i = 30; i + 1 < s->len; i++)
				if (s->buf[i] == ',' && s->buf[i + 1] == ' ') {
					cut = i + 1;
					break;
				}
		}
		/* a very long run without an end mark: cut at the last space */
		if (!cut && s->len > 280) {
			for (i = 280; i > 40; i--)
				if (s->buf[i] == ' ') {
					cut = i;
					break;
				}
			if (!cut)
				cut = 280;
		}
		if (!cut)
			return 0;
		if (take(s, cut, out, n))
			return 1;
		/* an empty line: look again */
	}
}

int
text_split_flush(struct text_split *s, char *out, size_t n)
{
	if (text_split_next(s, out, n))
		return 1;
	return take(s, s->len, out, n);
}
