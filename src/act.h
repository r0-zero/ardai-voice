#pragma once

#include <stddef.h>

#include "cmd.h"

/*
 * What a spoken command does. An action is one line (commands.conf's right side):
 *
 *   mode wake|command|dictate     how ardai-voice listens (voiced.c)
 *   pdwm CMD [key=value ...]      one request to pdwm's IPC socket (pdwm-msg syntax)
 *   spawn COMMAND LINE            pdwm starts it (sh -c), so it gets pdwm's environment
 *   app NAME                      the program whose .desktop entry is called NAME
 *   key CHORD [CHORD ...]         "ctrl+shift+t", "super+Return", "F5" (XTEST)
 *   type TEXT                     TEXT typed into the focused window (XTEST)
 *   click left|right|middle|double
 *   scroll up|down|left|right [N] N wheel steps (1..50, default 5)
 *   say TEXT                      read TEXT aloud (voiced.c)
 *   ardai TEXT                    ask ardaid, as if TEXT were said after the name
 *
 * Only commands.conf and the built-in table hold actions: what someone says fills slots
 * ({n} {key} {w} {text}), it never picks the action.
 */

enum vmode {
	VMODE_WAKE,    /* the name first; then a question for ardai, or a command */
	VMODE_COMMAND, /* no name needed: every phrase is tried as a command, the rest dropped */
	VMODE_DICTATE, /* everything said is typed; dictation phrases end it */
};

enum act_kind {
	ACT_MODE,
	ACT_PDWM,
	ACT_SPAWN,
	ACT_APP,
	ACT_KEY,
	ACT_TYPE,
	ACT_CLICK,
	ACT_SCROLL,
	ACT_SAY,
	ACT_ASK,
};

struct act {
	int kind;          /* enum act_kind */
	int mode;          /* ACT_MODE: enum vmode */
	char arg[CMD_ACT]; /* the rest of the line */
	int n;             /* ACT_SCROLL: steps; ACT_CLICK: clicks */
	char dir;          /* ACT_SCROLL: u d l r */
	int button;        /* ACT_CLICK: 1 left, 2 middle, 3 right */
};

const char *vmode_name(int m);

/* 0 / -1 (an unknown action, or bad arguments) */
int act_parse(const char *line, struct act *a);

/* ACT_PDWM or ACT_SPAWN as one line of pdwm IPC JSON: 0 / -1 */
int act_pdwm_json(const struct act *a, char *out, size_t n);

/*
 * The Exec line (field codes taken out) of the visible application whose .desktop file
 * or Name is name: XDG_DATA_HOME, then XDG_DATA_DIRS. 0 / -1 (none).
 */
int act_find_app(const char *name, char *exec, size_t n);

/*
 * Runs pdwm, spawn, app, key, type, click and scroll actions. mode, say and ardai are
 * for the caller (they return -1 here). 0 / -1 with err set (in Turkish, for speaking).
 */
int act_run(const struct act *a, char *err, size_t n);

/* one request to pdwm: 0 when it answered "ok":true, -1 (err set) */
int act_pdwm_call(const char *json, char *err, size_t n);
