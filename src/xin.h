#pragma once

#include <stddef.h>

/*
 * Keyboard and mouse input for the focused X window through XTEST. libX11 and libXtst
 * are loaded when first used, so ardai-voiced runs without an X display (tests, bench).
 * The display is $DISPLAY, else :0. Every call: 0 / -1 with err set (in Turkish).
 */

/* "ctrl+shift+t", "super+Return", "F5": modifiers down, the key, modifiers up */
int xin_chord(const char *chord, char *err, size_t n);
/* UTF-8 text, character by character; characters missing from the layout are mapped to
 * a spare keycode for the moment they are typed (as xdotool does). At most 4096. */
int xin_text(const char *utf8, char *err, size_t n);
/* button 1 left, 2 middle, 3 right; count 1 or 2 */
int xin_click(int button, int count, char *err, size_t n);
/* dir u d l r, steps wheel clicks */
int xin_scroll(char dir, int steps, char *err, size_t n);
