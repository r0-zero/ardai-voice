#include "vapprove.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "cmd.h"
#include "text.h"

#define MAXTOK 32

static int
digit_word(const char *t)
{
	static const char *const tr[] = {"sıfır", "bir", "iki", "üç", "dört", "beş", "altı",
					 "yedi", "sekiz", "dokuz"};
	static const char *const en[] = {"zero", "one", "two", "three", "four", "five", "six",
					 "seven", "eight", "nine"};

	for (int i = 0; i < 10; i++)
		if (!strcmp(t, tr[i]) || !strcmp(t, en[i]))
			return i;
	if (!strcmp(t, "oh"))
		return 0;
	return -1;
}

int
va_parse(const char *heard, long *num, char *code, size_t n)
{
	char folded[512], *tok[MAXTOK], *save, *t;
	int nt = 0, i = 0;

	code[0] = 0;
	text_fold(heard ? heard : "", folded, sizeof folded);
	for (t = strtok_r(folded, " ", &save); t && nt < MAXTOK; t = strtok_r(NULL, " ", &save))
		tok[nt++] = t;
	if (!nt)
		return VA_NONE;
	/* deny: a whole short phrase */
	if (nt <= 2 && (!strcmp(tok[0], "reddet") || !strcmp(tok[0], "hayır") ||
			!strcmp(tok[0], "onaylama") || !strcmp(tok[0], "deny") ||
			!strcmp(tok[0], "reject") || (nt == 1 && !strcmp(tok[0], "no"))))
		return VA_DENY;
	/* approve: [evet] onayla|approve <number>, the whole utterance */
	if (i < nt && (!strcmp(tok[i], "evet") || !strcmp(tok[i], "yes")))
		i++;
	if (i < nt && (!strcmp(tok[i], "onayla") || !strcmp(tok[i], "approve"))) {
		int used;
		long v;

		if (i + 1 < nt && cmd_number(tok + i + 1, nt - i - 1, &used, &v) &&
		    i + 1 + used == nt) {
			*num = v;
			return VA_APPROVE;
		}
		return VA_NONE;
	}
	/* the code: kod|code, then digits (words or figures), exactly six */
	if (!strcmp(tok[0], "kod") || !strcmp(tok[0], "kodu") || !strcmp(tok[0], "code")) {
		size_t o = 0;

		for (i = 1; i < nt; i++) {
			int d = digit_word(tok[i]);

			if (d >= 0) {
				if (o + 1 >= n)
					goto bad;
				code[o++] = (char)('0' + d);
				continue;
			}
			for (const char *p = tok[i]; *p; p++) {
				if (!isdigit((unsigned char)*p) || o + 1 >= n)
					goto bad;
				code[o++] = *p;
			}
		}
		code[o] = 0;
		if (o == 6)
			return VA_CODE;
bad:
		memset(code, 0, n);
		return VA_NONE;
	}
	return VA_NONE;
}
