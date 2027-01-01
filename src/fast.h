#pragma once

#include <stddef.h>

#include "conf.h"

/*
 * The fast lane: a question goes straight to the local model (ardai-llm's llama-server,
 * OpenAI API, streamed) for a short spoken answer, without Claude Code's start-up and
 * tools. The model has no tools here, so nothing on the PC can change through it. When a
 * question needs the PC (files, commands, apps, anything current), the model answers only
 * "[[ardai]]" and the question goes to ardaid as usual, with its tools and approvals.
 *
 * It is used only while the model is already loaded in llama-server (no 20 s load for a
 * spoken question); otherwise every question goes to ardaid.
 */

struct fast;

/* a piece of the answer as it streams; return 0 to stop */
typedef int (*fast_cb)(const char *piece, void *ud);

enum fast_result { FAST_ANSWERED, FAST_HANDOFF, FAST_UNAVAILABLE, FAST_STOPPED };

struct fast *fast_open(const struct conf *c);
void fast_free(struct fast *f);
/* 1 when fast_url= is set and its model is loaded now (checked at most every 5 s) */
int fast_ready(struct fast *f);
/*
 * Asks; blocks until the answer is done (run it on a worker thread). lang "tr"/"en".
 * The exchange is kept for the next question (last few turns, forgotten after 10 min).
 */
enum fast_result fast_ask(struct fast *f, const char *question, const char *lang, fast_cb cb,
			  void *ud, char *err, size_t errlen);
/* forgets the kept exchanges (after a hand-off to ardaid, which has the conversation) */
void fast_forget(struct fast *f);

/*
 * The memory every model on this PC gets: Claude Code's CLAUDE.md in claude_dir (NULL:
 * $CLAUDE_CONFIG_DIR, else ~/.local/claude) with the files its "@path" lines import
 * (ardai-sync's MODEL.md, ...), so the fast lane knows what ardai and Claude know. Read for
 * every question; malloc'd, "" when there is none.
 */
char *fast_memory(const char *claude_dir);

/* the marker the model answers with to hand the question to ardaid */
#define FAST_HANDOFF_MARK "[[ardai]]"
