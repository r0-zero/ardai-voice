/* tiny test macros */
#pragma once

#include <stdio.h>
#include <string.h>

static int t_fail;
static const char *t_name;

#define CHECK(c)                                                                \
	do {                                                                    \
		if (!(c)) {                                                     \
			fprintf(stderr, "  FAIL %s:%d %s: %s\n", __FILE__,       \
				__LINE__, t_name, #c);                          \
			t_fail++;                                               \
		}                                                               \
	} while (0)

#define CHECK_STR(a, b)                                                         \
	do {                                                                    \
		const char *_a = (a), *_b = (b);                                \
		if (!_a || !_b || strcmp(_a, _b)) {                             \
			fprintf(stderr, "  FAIL %s:%d %s: \"%s\" != \"%s\"\n",   \
				__FILE__, __LINE__, t_name, _a ? _a : "(null)",  \
				_b ? _b : "(null)");                            \
			t_fail++;                                               \
		}                                                               \
	} while (0)

#define RUN(fn)                                                                 \
	do {                                                                    \
		t_name = #fn;                                                   \
		fn();                                                           \
	} while (0)

#define DONE()                                                                  \
	do {                                                                    \
		printf("%s: %s\n", __FILE__, t_fail ? "FAIL" : "ok");           \
		return t_fail ? 1 : 0;                                          \
	} while (0)
