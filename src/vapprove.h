#pragma once

#include <stddef.h>

/*
 * Approvals by voice. ardaid asks for an approval; ardai-voice reads it back with a fresh
 * random two-digit number, and only "onayla <that number>" from the owner's voice (the
 * speaker gate, at speaker_threshold_approve) answers it. A recording of an earlier "yes"
 * cannot, because the number is new each time. A step that needs the TOTP code asks for it
 * next: "kod" and six digits, said one by one. The code goes to ardaid (ardai-root checks
 * it) and nowhere else: not to a model, a log or a file.
 *
 * This file only reads what was said; voiced.c keeps the state.
 */

enum va_kind {
	VA_NONE,    /* not about the approval */
	VA_APPROVE, /* "onayla 42", "approve 42", "evet onayla 42": *num is the number */
	VA_DENY,    /* "reddet", "hayır", "onaylama", "deny", "reject", "no" */
	VA_CODE,    /* "kod 1 2 3 4 5 6", "code 123456": the six digits in code */
};

/* heard as ASR wrote it. code gets 7 bytes or more. */
int va_parse(const char *heard, long *num, char *code, size_t n);
