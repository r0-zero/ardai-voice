#include "xin.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libX11 and libXtst, loaded at the first call */
static struct {
	Display *(*open)(const char *);
	int (*flush)(Display *);
	int (*sync)(Display *, Bool);
	KeyCode (*keysym_to_keycode)(Display *, KeySym);
	KeySym (*string_to_keysym)(const char *);
	KeySym *(*get_mapping)(Display *, KeyCode, int, int *);
	int (*change_mapping)(Display *, int, int, KeySym *, int);
	int (*keycodes)(Display *, int *, int *);
	int (*free)(void *);
	XErrorHandler (*set_error_handler)(XErrorHandler);
	int (*fake_button)(Display *, unsigned, Bool, unsigned long);
	int (*fake_key)(Display *, unsigned, Bool, unsigned long);
	Bool (*query_ext)(Display *, int *, int *, int *, int *);
	void (*set_io_exit)(Display *, void (*)(Display *, void *), void *);
} x;

static int loaded;      /* 1 ok, -1 failed */
static const char *load_err;
static Display *dpy;
static Display *volatile dead; /* the X server went away (logout): open a new connection */

/* Xlib exits the process when the X connection breaks; this keeps ardai-voiced alive */
static void
on_io_exit(Display *d, void *ud)
{
	(void)ud;
	dead = d;
}

static int
on_xerror(Display *d, XErrorEvent *e)
{
	(void)d;
	(void)e;
	return 0; /* a failed request fails; the default handler would exit */
}

#define SYM(lib, field, name)                                       \
	do {                                                        \
		*(void **)&x.field = dlsym(lib, name);              \
		if (!x.field) {                                     \
			load_err = "kütüphane eksik: " name;        \
			return -1;                                  \
		}                                                   \
	} while (0)

static int
load(void)
{
	void *xl, *xt;

	if (!(xl = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL))) {
		load_err = "libX11 yok";
		return -1;
	}
	if (!(xt = dlopen("libXtst.so.6", RTLD_NOW | RTLD_LOCAL))) {
		load_err = "libXtst yok (pacman -S libxtst)";
		return -1;
	}
	SYM(xl, open, "XOpenDisplay");
	SYM(xl, flush, "XFlush");
	SYM(xl, sync, "XSync");
	SYM(xl, keysym_to_keycode, "XKeysymToKeycode");
	SYM(xl, string_to_keysym, "XStringToKeysym");
	SYM(xl, get_mapping, "XGetKeyboardMapping");
	SYM(xl, change_mapping, "XChangeKeyboardMapping");
	SYM(xl, keycodes, "XDisplayKeycodes");
	SYM(xl, free, "XFree");
	SYM(xl, set_error_handler, "XSetErrorHandler");
	SYM(xt, fake_button, "XTestFakeButtonEvent");
	SYM(xt, fake_key, "XTestFakeKeyEvent");
	SYM(xt, query_ext, "XTestQueryExtension");
	*(void **)&x.set_io_exit = dlsym(xl, "XSetIOErrorExitHandler"); /* libX11 1.7 */
	return 0;
}

static Display *
display(char *err, size_t n)
{
	const char *name = getenv("DISPLAY");
	int a, b, c, d;

	if (!loaded)
		loaded = load() == 0 ? 1 : -1;
	if (loaded < 0) {
		snprintf(err, n, "%s", load_err);
		return NULL;
	}
	if (dpy && dpy == dead)
		dpy = NULL; /* never used again; Xlib owns what is left of it */
	if (dpy)
		return dpy;
	x.set_error_handler(on_xerror);
	dpy = x.open(name && *name ? name : ":0");
	if (!dpy) {
		snprintf(err, n, "X ekranına bağlanamadım (%s)", name && *name ? name : ":0");
		return NULL;
	}
	if (x.set_io_exit)
		x.set_io_exit(dpy, on_io_exit, NULL);
	if (!x.query_ext(dpy, &a, &b, &c, &d)) {
		snprintf(err, n, "X sunucusunda XTEST yok");
		dpy = NULL;
		return NULL;
	}
	return dpy;
}

/* where a keysym sits on the layout: keycode, and whether Shift is needed */
static int
find_key(Display *d, KeySym sym, KeyCode *kc, int *shift)
{
	int lo, hi, per, i, j;
	KeySym *map;

	x.keycodes(d, &lo, &hi);
	if (!(map = x.get_mapping(d, (KeyCode)lo, hi - lo + 1, &per)))
		return -1;
	for (i = 0; i <= hi - lo; i++)
		for (j = 0; j < per && j < 2; j++)
			if (map[i * per + j] == sym) {
				*kc = (KeyCode)(lo + i);
				*shift = j == 1;
				x.free(map);
				return 0;
			}
	x.free(map);
	return -1;
}

/* a keycode with no keysym on it, borrowed for a character the layout lacks */
static int
spare_key(Display *d, KeyCode *kc)
{
	int lo, hi, per, i, j, empty;
	KeySym *map;

	x.keycodes(d, &lo, &hi);
	if (!(map = x.get_mapping(d, (KeyCode)lo, hi - lo + 1, &per)))
		return -1;
	for (i = hi - lo; i >= 0; i--) {
		for (empty = 1, j = 0; j < per; j++)
			if (map[i * per + j] != NoSymbol)
				empty = 0;
		if (empty) {
			*kc = (KeyCode)(lo + i);
			x.free(map);
			return 0;
		}
	}
	x.free(map);
	return -1;
}

enum { M_SHIFT = 1, M_CTRL = 2, M_ALT = 4, M_SUPER = 8 };

static void
mods(Display *d, unsigned m, int down)
{
	static const KeySym s[] = {XK_Shift_L, XK_Control_L, XK_Alt_L, XK_Super_L};
	KeyCode kc;

	for (int i = 0; i < 4; i++)
		if (m & (1u << i) && (kc = x.keysym_to_keycode(d, s[i])))
			x.fake_key(d, kc, down ? True : False, 0);
}

static int
press(Display *d, KeySym sym, unsigned m, char *err, size_t n)
{
	KeyCode kc = 0, spare = 0;
	int shift = 0, remapped = 0;

	if (find_key(d, sym, &kc, &shift) < 0) {
		if (spare_key(d, &spare) < 0) {
			snprintf(err, n, "bu karakter yazılamıyor");
			return -1;
		}
		x.change_mapping(d, spare, 1, &sym, 1);
		x.sync(d, False);
		kc = spare;
		remapped = 1;
	}
	if (shift)
		m |= M_SHIFT;
	mods(d, m, 1);
	x.fake_key(d, kc, True, 0);
	x.fake_key(d, kc, False, 0);
	mods(d, m, 0);
	if (remapped) {
		KeySym none = NoSymbol;

		x.sync(d, False);
		x.change_mapping(d, spare, 1, &none, 1);
	}
	x.flush(d);
	return 0;
}

int
xin_chord(const char *chord, char *err, size_t n)
{
	Display *d = display(err, n);
	char buf[128], *save, *t, *last = NULL;
	unsigned m = 0;
	KeySym sym;

	if (!d)
		return -1;
	snprintf(buf, sizeof buf, "%s", chord ? chord : "");
	for (t = strtok_r(buf, "+", &save); t; t = strtok_r(NULL, "+", &save)) {
		if (last) {
			/* everything before the last part is a modifier */
			if (!strcmp(last, "ctrl"))
				m |= M_CTRL;
			else if (!strcmp(last, "shift"))
				m |= M_SHIFT;
			else if (!strcmp(last, "alt"))
				m |= M_ALT;
			else if (!strcmp(last, "super"))
				m |= M_SUPER;
			else {
				snprintf(err, n, "bilinmeyen değiştirici tuş: %s", last);
				return -1;
			}
		}
		last = t;
	}
	if (!last) {
		snprintf(err, n, "tuş yok");
		return -1;
	}
	sym = x.string_to_keysym(last);
	if (sym == NoSymbol) {
		snprintf(err, n, "bilinmeyen tuş: %s", last);
		return -1;
	}
	return press(d, sym, m, err, n);
}

int
xin_text(const char *s, char *err, size_t n)
{
	Display *d = display(err, n);
	const unsigned char *p = (const unsigned char *)s;
	unsigned cp;
	int len, count = 0;

	if (!d)
		return -1;
	while (p && *p) {
		if (*p < 0x80)
			cp = *p, len = 1;
		else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80)
			cp = (unsigned)(*p & 0x1f) << 6 | (p[1] & 0x3f), len = 2;
		else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80)
			cp = (unsigned)(*p & 0x0f) << 12 | (unsigned)(p[1] & 0x3f) << 6 | (p[2] & 0x3f),
			len = 3;
		else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80 &&
			 (p[3] & 0xc0) == 0x80)
			cp = (unsigned)(*p & 0x07) << 18 | (unsigned)(p[1] & 0x3f) << 12 |
			     (unsigned)(p[2] & 0x3f) << 6 | (p[3] & 0x3f),
			len = 4;
		else {
			p++;
			continue; /* broken UTF-8 */
		}
		p += len;
		if (++count > 4096)
			break;
		if (press(d, cp == '\n' ? XK_Return : cp == '\t' ? XK_Tab
				: cp < 0x100 ? cp : 0x1000000 | cp,
			  0, err, n) < 0)
			return -1;
	}
	return 0;
}

int
xin_click(int button, int count, char *err, size_t n)
{
	Display *d = display(err, n);

	if (!d)
		return -1;
	if (button < 1 || button > 3 || count < 1 || count > 2) {
		snprintf(err, n, "geçersiz tıklama");
		return -1;
	}
	for (int i = 0; i < count; i++) {
		x.fake_button(d, (unsigned)button, True, 0);
		x.fake_button(d, (unsigned)button, False, 0);
		x.flush(d);
		if (i + 1 < count)
			usleep(60000);
	}
	return 0;
}

int
xin_scroll(char dir, int steps, char *err, size_t n)
{
	Display *d = display(err, n);
	unsigned b = dir == 'u' ? 4 : dir == 'd' ? 5 : dir == 'l' ? 6 : dir == 'r' ? 7 : 0;

	if (!d)
		return -1;
	if (!b || steps < 1) {
		snprintf(err, n, "geçersiz kaydırma");
		return -1;
	}
	for (int i = 0; i < steps; i++) {
		x.fake_button(d, b, True, 0);
		x.fake_button(d, b, False, 0);
	}
	x.flush(d);
	return 0;
}
