/*
 * xin.c against a real X server: a window takes the focus, xin types and clicks, the
 * window must see the same keys and buttons. Run by tests/test_xin.sh under Xvfb; with
 * no X server it says so and passes.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <stdlib.h>
#include <unistd.h>

#include "t.h"
#include "xin.h"

static Display *d;
static Window w;

static void
drain(KeySym *keys, int *nk, int max, unsigned *buttons, int *nb, unsigned *state)
{
	XEvent ev;

	XSync(d, False);
	usleep(100000);
	while (XPending(d)) {
		XNextEvent(d, &ev);
		if (ev.type == KeyPress && *nk < max) {
			KeySym ks = XLookupKeysym(&ev.xkey, (ev.xkey.state & ShiftMask) ? 1 : 0);

			if (ks != XK_Shift_L && ks != XK_Control_L && ks != XK_Super_L && ks != XK_Alt_L) {
				state[*nk] = ev.xkey.state;
				keys[(*nk)++] = ks;
			}
		} else if (ev.type == ButtonPress && *nb < 16) {
			buttons[(*nb)++] = ev.xbutton.button;
		}
	}
}

static void
typing(void)
{
	KeySym k[64];
	unsigned st[64], b[16];
	int nk = 0, nb = 0;
	char err[200];

	CHECK(xin_text("Ab1 !", err, sizeof err) == 0);
	CHECK(xin_chord("ctrl+shift+t", err, sizeof err) == 0);
	CHECK(xin_chord("Return", err, sizeof err) == 0);
	CHECK(xin_chord("nosuchkey", err, sizeof err) < 0);
	CHECK(xin_click(1, 2, err, sizeof err) == 0);
	CHECK(xin_click(3, 1, err, sizeof err) == 0);
	CHECK(xin_scroll('d', 3, err, sizeof err) == 0);
	drain(k, &nk, 64, b, &nb, st);
	CHECK(nk == 7);
	if (nk == 7) {
		CHECK(k[0] == XK_A && (st[0] & ShiftMask));
		CHECK(k[1] == XK_b && !(st[1] & ShiftMask));
		CHECK(k[2] == XK_1);
		CHECK(k[3] == XK_space);
		CHECK(k[4] == XK_exclam);
		CHECK(k[5] == XK_T && (st[5] & ControlMask) && (st[5] & ShiftMask));
		CHECK(k[6] == XK_Return && !(st[6] & ControlMask));
	}
	CHECK(nb == 6);
	if (nb == 6)
		CHECK(b[0] == 1 && b[1] == 1 && b[2] == 3 && b[3] == 5 && b[4] == 5 && b[5] == 5);
}

static void
unmapped(void)
{
	KeySym k[64];
	unsigned st[64], b[16];
	int nk = 0, nb = 0;
	char err[200];

	/* ğ and ş are not on a US layout: a spare keycode carries them for a moment */
	CHECK(xin_text("ğş", err, sizeof err) == 0);
	drain(k, &nk, 64, b, &nb, st);
	CHECK(nk == 2);
}

int
main(void)
{
	XEvent ev;

	if (!(d = XOpenDisplay(NULL))) {
		printf("%s: no X server, skipped\n", __FILE__);
		return 0;
	}
	w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 200, 200, 0, 0, 0);
	XSelectInput(d, w, KeyPressMask | ButtonPressMask | ExposureMask | StructureNotifyMask);
	XMapRaised(d, w);
	do
		XNextEvent(d, &ev);
	while (ev.type != MapNotify);
	XSetInputFocus(d, w, RevertToParent, CurrentTime);
	XWarpPointer(d, None, w, 0, 0, 0, 0, 100, 100);
	XSync(d, False);
	RUN(typing);
	RUN(unmapped);
	XCloseDisplay(d);
	DONE();
}
