#pragma once

#include <stddef.h>

/*
 * Text for and from speech: the wake word in what ASR heard, an answer cut into sentences
 * as it streams in, and each sentence made speakable (markdown out, numbers as Turkish
 * words, the language picked for the voice).
 */

/* lower case with Turkish rules (I -> ı, İ -> i), punctuation as spaces, single spaces */
void text_fold(const char *in, char *out, size_t n);

/*
 * Does the heard text start with the wake word (within its first three words)? Returns the
 * byte offset in text just after the wake word (and any comma after it): the question said
 * in the same breath. -1 when it does not.
 */
int text_wake(const char *text, char (*words)[64], int nwords);
/* the whole text (folded) is one of the stop words ("dur", "sus") */
int text_is_stop(const char *text, char (*words)[64], int nwords);

/* the language of a sentence for the voice: "tr" or "en"; fallback when it cannot tell */
const char *text_lang(const char *s, const char *fallback);

/* writes n as Turkish words ("iki bin yirmi altı"); returns the length */
size_t text_tr_number(long long n, char *out, size_t cap);

/*
 * Makes a sentence speakable: drops markdown marks, code and link targets, reads URLs as
 * "bağlantı" / "link", numbers (also 3,5 and %12 and 18:30) as words in the language.
 */
void text_speakable(const char *in, const char *lang, char *out, size_t n);

/*
 * Cuts streamed text into sentences. Feed each piece as it arrives; take ready sentences
 * with text_split_next; at the end, text_split_flush gives what is left.
 * Code blocks (```) are skipped and said once as a short note instead.
 */
struct text_split {
	char buf[8192];
	size_t len;
	int in_code;    /* inside ``` */
	int said_code;  /* the note for code was given once */
	int first_done; /* the first sentence went out (it may be cut early, at a comma) */
	char lang[8];   /* fallback language for the code note */
};

void text_split_init(struct text_split *s, const char *lang);
void text_split_feed(struct text_split *s, const char *piece);
/* the next whole sentence into out: 1, or 0 when none is ready */
int text_split_next(struct text_split *s, char *out, size_t n);
/* whatever is left, as a sentence: 1, or 0 when nothing */
int text_split_flush(struct text_split *s, char *out, size_t n);
