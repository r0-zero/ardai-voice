#pragma once

#include <stddef.h>

/*
 * The command grammar: short spoken commands that run at once, with no model in between.
 *
 * ~/.config/phyos/ardai-voice/commands.conf holds "phrase = action" lines. A phrase is
 * words; " | " separates spellings of the same command. Slots take part of what was said:
 *
 *   {n}     a number: digits ("14") or words in Turkish or English ("on dört", "fourteen")
 *   {key}   a key chord: "ctrl shift t", "süper enter", "f5" -> ctrl+shift+t, super+Return
 *   {w}     one word
 *   {text}  the rest of what was said (at least one word; only at the end of a phrase)
 *
 * The action is one line; each slot's name in braces is replaced by what the slot took.
 * Lines of the file are tried first, in file order, then the built-in commands, so a
 * line in the file overrides a built-in phrase. "phrase = -" turns a phrase off.
 *
 * Matching is on the folded text (text_fold: lower case with Turkish rules, punctuation
 * dropped) and takes the whole utterance: "tag üç lütfen" is not "tag {n}".
 */

#define CMD_PAT 256
#define CMD_ACT 512

struct cmd_rule {
	char pat[CMD_PAT]; /* folded, one spelling */
	char act[CMD_ACT]; /* "-": turned off */
	int line;          /* in commands.conf, 0 for a built-in */
	int dictation;     /* 1: only in dictation mode; 0: only outside it */
};

struct cmds {
	struct cmd_rule *r;
	int n, cap;
	char path[512];
};

/* the default file: $XDG_CONFIG_HOME/phyos/ardai-voice/commands.conf */
const char *cmds_file(void);
/*
 * The built-in commands, then path's lines in front of them (path NULL: the default file;
 * a missing file is fine). 0 / -1 (err names the line). Free with cmds_free.
 */
int cmds_load(struct cmds *c, const char *path, char *err, size_t errlen);
void cmds_free(struct cmds *c);

/*
 * Does the whole of heard match a command? 1 with the action (slots filled in) in act,
 * 0 when nothing matches or the matching phrase is turned off. dictation: the mode, which
 * picks the rules that apply.
 */
int cmds_match(const struct cmds *c, const char *heard, int dictation, char *act, size_t n);

/* ---- the slot parsers (for tests) ---- */

/*
 * A number at the start of tok[0..ntok): 1 with the value and how many tokens it took
 * (the longest that reads as one number), 0 when tok[0] starts none. Tokens are folded.
 */
int cmd_number(char *const *tok, int ntok, int *used, long *val);
/* one spoken key name ("kontrol", "enter", "te") as a chord part ("ctrl", "Return", "t") */
const char *cmd_keyname(const char *tok, int *modifier);
