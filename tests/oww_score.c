/* prints the score of one openWakeWord classifier for every 80 ms step of a 16 kHz WAV */
#include <stdio.h>
#include <stdlib.h>

#include "oww.h"
#include "wav.h"

int
main(int argc, char **argv)
{
	char err[300];
	struct oww *o;
	struct wav w;
	size_t i;

	if (argc != 5) {
		fprintf(stderr, "usage: oww_score MELSPEC EMBEDDING CLASSIFIER WAV\n");
		return 2;
	}
	o = oww_open(argv[1], argv[2], "cpu", err, sizeof err);
	if (!o || oww_add(o, argv[3], err, sizeof err) < 0 || wav_read(argv[4], &w, err, sizeof err) < 0) {
		fprintf(stderr, "oww_score: %s\n", err);
		return 1;
	}
	for (i = 0; i + OWW_STEP <= w.n; i += OWW_STEP) {
		if (oww_feed(o, w.pcm + i, err, sizeof err) < 0) {
			fprintf(stderr, "oww_score: %s\n", err);
			return 1;
		}
		printf("%zu %.6f\n", i / OWW_STEP, oww_score(o, 0));
	}
	wav_free(&w);
	oww_free(o);
	return 0;
}
