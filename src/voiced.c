/*
 * ardai-voiced: talk to ardai.
 *
 *   microphone -> VAD + wake word (openWakeWord, or ASR on short speech)
 *              -> the turn until its endpoint -> Whisper (whisper.cpp / sherpa-onnx)
 *              -> ardaid (the same conversation, tools and approvals as Mod+A)
 *              -> the answer as it streams, sentence by sentence -> speech -> speaker
 *
 * Threads: proc (audio frames: VAD, wake word, endpoint), asr (one recognition at a time),
 * tts (one sentence at a time), player (the speaker), and main (state, ardaid, the control
 * socket). Everything runs on this PC; no audio leaves it.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <dirent.h>
#include <sys/random.h>

#include "act.h"
#include "ardaic.h"
#include "asr.h"
#include "audio.h"
#include "conf.h"
#include "cmd.h"
#include "factor.h"
#include "fast.h"
#include "fifo.h"
#include "oww.h"
#include "spk.h"
#include "text.h"
#include "tts.h"
#include "turn.h"
#include "vapprove.h"
#include "vad.h"
#include "wav.h"
#include "xin.h"

#define RATE 16000
#define FRAME VAD_FRAME               /* 32 ms */
#define HIST_SEC 32                   /* audio kept for pre-roll and the turn */
#define HIST (RATE * HIST_SEC)
#define WAKE_BACK (RATE * 18 / 10)    /* audio before a detection that holds the name */
#define CHECK_SEC 3                   /* asr wake: the start of a segment that is checked */
#define MAX_CLIENTS 16

enum mode { M_IDLE, M_LISTEN, M_THINK, M_SPEAK, M_MUTED };
static const char *const mode_names[] = {"idle", "listening", "thinking", "speaking", "muted"};

enum ev_type {
	EV_WAKE,     /* openWakeWord fired; the proc thread already listens */
	EV_SPEECH,   /* listening: speech started */
	EV_TURN,     /* listening: the turn ended (pcm: from before the name to the end) */
	EV_TIMEOUT,  /* listening: nobody spoke */
	EV_SEGMENT,  /* idle: a stretch of speech that may start with the name (asr wake) */
	EV_BARGE,    /* speech while ardai talks (barge_in=vad) */
	EV_ASR,      /* a recognition finished */
	EV_PLAYED,   /* the speaker has played everything */
	EV_FAST_TEXT, /* a piece of the fast lane's answer (text) */
	EV_FAST_END,  /* the fast lane is done (kind: enum fast_result) */
	EV_AUDIO_ERR,
};

/* A_WAKE: the name the classifier fired on, checked before ardai reacts (early confirm) */
enum asr_kind { A_TURN, A_CHECK, A_SEGMENT, A_WAKE };

struct ev {
	enum ev_type type;
	float *pcm;
	size_t n;
	int kind;          /* EV_ASR: enum asr_kind */
	int by_oww;        /* EV_WAKE, EV_TURN, EV_ASR: 0, or the number of the classifier's wake
			      the turn began with (1, 2, ...) */
	int followup;      /* EV_SEGMENT, EV_TURN, EV_ASR: heard in the follow-up window (no name
			      needed) */
	int voiced;        /* EV_TIMEOUT: the wake's audio holds speech, so maybe the name */
	long long t_end;   /* ms when the speech ended (for latency) */
	long long t_asr;   /* EV_ASR: ms the recognition took */
	char *text;        /* EV_ASR, EV_FAST_TEXT, EV_FAST_END: the question */
	unsigned gen;      /* EV_FAST_*: the question it belongs to */
	float spk;         /* EV_ASR, A_TURN: cosine to the owner's voice; < -1 not measured */
	char lang[8];
	struct ev *next;
};

/* ---- shared state ---- */

static struct conf cf;
static struct vad *vad;
static struct oww *ww;
static int ww_on;               /* a wake word classifier is loaded */
static int asr_wake;            /* wake by ASR on short speech */
static int early_confirm;       /* Whisper checks the name before ardai reacts to a wake */
static atomic_int wake_seq;     /* the number of the classifier's last wake */
static int wake_ok;             /* main thread: the last wake Whisper confirmed early */
static struct asr *asr;
static struct tts *tts;
static struct audio_in *ain;
static struct audio_out *aout;
static struct fifo play;
static atomic_int mode = M_IDLE;
static atomic_llong followup_until; /* ms: speech before this needs no wake word */
static atomic_llong approve_until;  /* ms: an approval read out waits for its answer */
/* main thread: the approval being answered by voice (vapprove.h) */
static struct {
	long id;       /* ardaid's approval id; 0: none */
	int challenge; /* the number to say: 10..99, new for every approval */
	int needs_code;
	int stage;     /* 1: waiting for "onayla N", 2: waiting for the code,
			  3: approve_factor is checking (the face) */
	int tries;     /* wrong numbers */
	int quiet;     /* the read-out is playing: go idle once it is over */
} vap;
static struct factor fx = {.fd = -1}; /* main thread: approve_factor while it runs */
static long long factor_deadline;
static int wrong_codes;           /* main thread: TOTP codes ardaid sent back as wrong */
static long long wrong_since, sudo_voice_locked_until;
static atomic_int quit;
static atomic_int listen_now;   /* ctl "listen": the proc thread starts a turn */
static int evfd = -1;
static pthread_mutex_t evmu = PTHREAD_MUTEX_INITIALIZER;
static struct ev *evhead, *evtail;
static int no_ardai;            /* --echo: answer with what was heard (tests, bench) */
static int bench;               /* --bench: one turn, then print timings and exit */
static int input_ended;         /* a file input ran out */

/* hands-free: how ardai-voice listens (act.h enum vmode), the command grammar */
static atomic_int vmode = VMODE_WAKE;
static struct cmds cmds;
static long long last_cmd_ms;   /* main thread: the last command or dictated text */
static long long last_typed_ms; /* main thread: dictation, for the space between pieces */

/* the speaker gate (spk.h): the model and the owner's profile, under spkmu */
static pthread_mutex_t spkmu = PTHREAD_MUTEX_INITIALIZER;
static struct spk *spk;
static float *owner;
static int owner_dim;
static atomic_int gate_on;      /* turns are measured, and only the owner's pass */

static long long
now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void
logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void
logf_(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("ardai-voiced: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static void
post(struct ev *e)
{
	uint64_t one = 1;

	e->next = NULL;
	pthread_mutex_lock(&evmu);
	if (evtail)
		evtail->next = e;
	else
		evhead = e;
	evtail = e;
	pthread_mutex_unlock(&evmu);
	if (write(evfd, &one, sizeof one) < 0) {
		/* the counter cannot overflow here */
	}
}

static struct ev *
take_ev(void)
{
	struct ev *e;

	pthread_mutex_lock(&evmu);
	e = evhead;
	if (e) {
		evhead = e->next;
		if (!evhead)
			evtail = NULL;
	}
	pthread_mutex_unlock(&evmu);
	return e;
}

static struct ev *
ev_new(enum ev_type t)
{
	struct ev *e = calloc(1, sizeof *e);

	if (e)
		e->type = t;
	return e;
}

static void
ev_free(struct ev *e)
{
	if (!e)
		return;
	free(e->pcm);
	free(e->text);
	free(e);
}

/* ---- proc thread: frames ---- */

static int16_t hist[HIST];
static long long hist_pos; /* samples recorded so far */

static void
hist_put(const int16_t *s, int n)
{
	for (int i = 0; i < n; i++)
		hist[(hist_pos + i) % HIST] = s[i];
	hist_pos += n;
}

/* samples [from, hist_pos) as floats; from is clipped to what is kept */
static float *
hist_copy(long long from, size_t *n)
{
	float *p;

	if (from < hist_pos - HIST + FRAME)
		from = hist_pos - HIST + FRAME;
	if (from < 0)
		from = 0;
	*n = (size_t)(hist_pos - from);
	p = malloc(sizeof(float) * (*n ? *n : 1));
	if (!p)
		return NULL;
	for (size_t i = 0; i < *n; i++)
		p[i] = hist[(from + (long long)i) % HIST] / 32768.0f;
	return p;
}

static void
post_audio(enum ev_type t, long long from, int by_oww, int followup, long long t_end)
{
	struct ev *e = ev_new(t);

	if (!e)
		return;
	e->pcm = hist_copy(from, &e->n);
	e->by_oww = by_oww;
	e->followup = followup;
	e->t_end = t_end;
	post(e);
}

static struct turn_params
listen_params(void)
{
	struct turn_params p;

	turn_defaults(&p);
	p.on = cf.vad_on;
	p.off = cf.vad_off;
	p.end_silence = cf.end_silence;
	p.max_turn = cf.max_turn;
	p.wait = cf.listen_wait;
	return p;
}

/* idle speech that needs no name: a follow-up, or command and dictation modes */
static int
no_name_needed(void)
{
	return now_ms() < followup_until || vmode != VMODE_WAKE;
}

static void *
proc_main(void *arg)
{
	int16_t fr[FRAME], owbuf[OWW_STEP];
	float ff[FRAME];
	int own = 0, listening = 0, by_oww = 0, barge_frames = 0;
	int from_idle = 0, turn_fu = 0, voiced = 0;
	long long listen_from = 0, seg_from = -1, last_voice = -WAKE_BACK;
	struct turn t, idle_t;
	struct turn_params lp = listen_params(), ip = lp;
	char err[300];

	ip.wait = 0;
	ip.end_silence = cf.end_silence;
	turn_begin(&idle_t, &ip);
	while (!quit) {
		int r = audio_in_read(ain, fr, FRAME), m;
		float prob;

		if (r <= 0) {
			struct ev *e = ev_new(EV_AUDIO_ERR);

			if (e)
				post(e);
			break;
		}
		hist_put(fr, FRAME);
		for (int i = 0; i < FRAME; i++)
			ff[i] = fr[i] / 32768.0f;
		prob = vad_prob(vad, ff);
		if (prob < 0)
			prob = 0;
		if (prob >= cf.vad_on)
			last_voice = hist_pos;
		m = mode;
		if (m == M_MUTED) {
			listening = 0;
			continue;
		}
		/* push to talk */
		if (atomic_exchange(&listen_now, 0) && !listening) {
			listening = 1;
			by_oww = 0;
			from_idle = turn_fu = 0;
			listen_from = hist_pos - FRAME;
			turn_begin(&t, &lp);
			mode = M_LISTEN;
			m = M_LISTEN;
		}
		/* wake word: idle, and (stricter) while ardai thinks or talks */
		if (ww_on && !listening) {
			int take = FRAME;
			const int16_t *src = fr;

			while (take) {
				int k = OWW_STEP - own < take ? OWW_STEP - own : take;

				memcpy(owbuf + own, src, sizeof(int16_t) * k);
				own += k, src += k, take -= k;
				if (own == OWW_STEP) {
					own = 0;
					if (oww_feed(ww, owbuf, err, sizeof err) < 0) {
						logf_("wake word: %s", err);
						continue;
					}
					float thr = m == M_IDLE ? cf.wake_threshold
								: cf.wake_threshold_speaking;
					if (oww_score(ww, 0) >= thr) {
						struct ev *e = early_confirm ? NULL : ev_new(EV_WAKE);

						oww_reset(ww);
						listening = 1;
						by_oww = atomic_fetch_add(&wake_seq, 1) + 1;
						listen_from = hist_pos - WAKE_BACK;
						if (early_confirm) /* the name, for Whisper */
							post_audio(EV_WAKE, listen_from, by_oww, 0,
								   now_ms());
						voiced = hist_pos - last_voice < WAKE_BACK;
						/* the window may still be open when ardai answers again */
						from_idle = m == M_IDLE;
						turn_fu = from_idle && no_name_needed();
						/* it fired inside a follow-up question: that is the turn */
						int in_seg = turn_fu && seg_from >= 0;
						if (in_seg && seg_from < listen_from)
							listen_from = seg_from;
						seg_from = -1;
						turn_begin(&idle_t, &ip);
						turn_begin(&t, &lp);
						/* still speaking: "ardai, ..." in one breath */
						if (prob >= cf.vad_on || in_seg) {
							t.speaking = 1;
							t.start_frame = 0;
							t.last_speech = 0;
						}
						mode = M_LISTEN;
						m = M_LISTEN;
						if (e)
							post(e);
						break;
					}
				}
			}
		}
		if (listening) {
			enum turn_event te = turn_feed(&t, prob);

			if (te == TURN_START) {
				struct ev *e = ev_new(EV_SPEECH);

				turn_fu = from_idle && no_name_needed();
				if (e)
					post(e);
			} else if (te == TURN_END || te == TURN_MAX) {
				listening = 0;
				mode = M_THINK;
				post_audio(EV_TURN, listen_from, by_oww, turn_fu,
					   now_ms() - (te == TURN_END ? cf.end_silence : 0));
			} else if (te == TURN_TIMEOUT) {
				struct ev *e = ev_new(EV_TIMEOUT);

				listening = 0;
				mode = M_IDLE;
				if (e) {
					e->by_oww = by_oww;
					e->voiced = voiced;
					if (by_oww)
						e->pcm = hist_copy(listen_from, &e->n);
					post(e);
				}
			}
			continue;
		}
		/* idle speech: the name by ASR, or a follow-up question without it */
		{
			/* command and dictation modes need no name, but never while ardai talks:
			   its own voice must not become a command */
			int fu = now_ms() < followup_until || now_ms() < approve_until ||
				 (vmode != VMODE_WAKE && m == M_IDLE);

			if ((asr_wake || fu) && (m == M_IDLE || (asr_wake && m == M_SPEAK))) {
				enum turn_event te = turn_feed(&idle_t, prob);

				if (te == TURN_START) {
					/* the start frame, pre-roll included, in samples */
					seg_from = hist_pos -
						   (long long)(idle_t.frame - idle_t.start_frame) * FRAME;
				} else if ((te == TURN_END || te == TURN_MAX) && seg_from >= 0) {
					post_audio(EV_SEGMENT, seg_from, 0, fu,
						   now_ms() - (te == TURN_END ? cf.end_silence : 0));
					seg_from = -1;
					turn_begin(&idle_t, &ip);
				}
			} else if (idle_t.frame) {
				seg_from = -1;
				turn_begin(&idle_t, &ip);
			}
		}
		/* barge-in by voice (only with headphones or echo cancellation) */
		if (cf.barge == BARGE_VAD && m == M_SPEAK) {
			barge_frames = prob >= cf.vad_on ? barge_frames + 1 : 0;
			if (barge_frames * 32 >= 400) {
				struct ev *e = ev_new(EV_BARGE);

				barge_frames = 0;
				listening = 1;
				by_oww = 0;
				from_idle = turn_fu = 0;
				listen_from = hist_pos - (long long)RATE * 6 / 10;
				turn_begin(&t, &lp);
				t.speaking = 1;
				t.start_frame = 0;
				t.last_speech = 0;
				mode = M_LISTEN;
				if (e)
					post(e);
			}
		}
	}
	return NULL;
}

/* ---- asr thread ---- */

struct job {
	float *pcm;
	size_t n, n_check; /* A_CHECK: only the first n_check samples are recognized */
	int kind, by_oww, followup;
	long long t_end;
	struct job *next;
};

static pthread_mutex_t jmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jcv = PTHREAD_COND_INITIALIZER;
static struct job *jhead;
static int asr_running; /* under jmu: a job is being recognized */
static long long asr_used;    /* under jmu: ms when the last job ended */
static long long asr_idle_ms; /* unload Whisper after this long without a job, 0: never */
static int asr_loaded = 1;    /* under jmu: asr is open (it is set to NULL when unloaded) */
static char asr_label[160];   /* asr_name(), kept while asr is unloaded */

static void
asr_submit(float *pcm, size_t n, int kind, int by_oww, int followup, long long t_end)
{
	struct job *j = calloc(1, sizeof *j), **p;

	if (!j) {
		free(pcm);
		return;
	}
	j->pcm = pcm;
	j->n = n;
	j->n_check = kind == A_CHECK && n > (size_t)RATE * CHECK_SEC ? (size_t)RATE * CHECK_SEC : n;
	j->kind = kind;
	j->by_oww = by_oww;
	j->followup = followup;
	j->t_end = t_end;
	pthread_mutex_lock(&jmu);
	for (p = &jhead; *p; p = &(*p)->next)
		;
	*p = j;
	pthread_cond_signal(&jcv);
	pthread_mutex_unlock(&jmu);
}

static void *
asr_main(void *arg)
{
	char text[4096], lang[8], err[300];

	while (!quit) {
		struct job *j;
		struct ev *e;
		long long t0;

		pthread_mutex_lock(&jmu);
		while (!jhead && !quit) {
			if (asr && asr_idle_ms > 0) {
				/* nothing to recognize for a while: free the GPU, load again on use */
				struct timespec ts;
				long long until = asr_used + asr_idle_ms;

				clock_gettime(CLOCK_REALTIME, &ts);
				ts.tv_sec += (until - now_ms()) / 1000 + 1;
				if (pthread_cond_timedwait(&jcv, &jmu, &ts) == ETIMEDOUT && !jhead &&
				    now_ms() >= until) {
					struct asr *old = asr;

					asr = NULL;
					asr_loaded = 0;
					pthread_mutex_unlock(&jmu);
					asr_free(old);
					logf_("speech recognition unloaded after %d idle minutes",
					      cf.asr_unload_after);
					pthread_mutex_lock(&jmu);
				}
				continue;
			}
			pthread_cond_wait(&jcv, &jmu);
		}
		j = jhead;
		if (j) {
			jhead = j->next;
			asr_running = 1;
		}
		pthread_mutex_unlock(&jmu);
		if (!j)
			break;
		t0 = now_ms();
		if (!asr) {
			struct asr *a = asr_open(&cf, err, sizeof err);

			if (a) {
				logf_("speech recognition loaded again (%lld ms)", now_ms() - t0);
				pthread_mutex_lock(&jmu);
				asr = a;
				asr_loaded = 1;
				pthread_mutex_unlock(&jmu);
			} else {
				logf_("speech recognition: %s", err);
			}
		}
		if (!asr) {
			text[0] = 0;
			lang[0] = 0;
		} else if (asr_run(asr, j->pcm, j->kind == A_CHECK ? j->n_check : j->n, cf.language,
				   /* the prompt holds "ardai": it would make "Arda" look like it */
				   j->kind == A_WAKE || j->kind == A_CHECK ? NULL : cf.asr_prompt,
				   text, sizeof text, lang, sizeof lang, err, sizeof err) < 0) {
			logf_("speech recognition: %s", err);
			text[0] = 0;
		}
		e = ev_new(EV_ASR);
		if (e) {
			e->spk = -2;
			if (gate_on && text[0] &&
			    (j->kind == A_TURN ||
			     (j->kind == A_CHECK && j->n_check >= j->n &&
			      text_wake(text, cf.wake_words, cf.nwake_words) >= 0))) {
				pthread_mutex_lock(&spkmu);
				if (spk && owner) {
					float *v = malloc(sizeof(float) * (size_t)owner_dim);

					e->spk = -1.5f; /* too short or failed: does not pass */
					if (v && spk_dim(spk) == owner_dim &&
					    spk_embed(spk, j->pcm, j->n, v) == 0)
						e->spk = spk_cos(v, owner, owner_dim);
					free(v);
				}
				pthread_mutex_unlock(&spkmu);
			}
			e->kind = j->kind;
			e->by_oww = j->by_oww;
			e->t_end = j->t_end;
			e->t_asr = now_ms() - t0;
			e->text = strdup(text);
			e->followup = j->followup;
			snprintf(e->lang, sizeof e->lang, "%s", lang);
			/* a long segment whose start holds the name is recognized again whole; a
			   wake word turn's audio is kept for the wake clips */
			if ((j->kind == A_CHECK && j->n_check < j->n) || j->by_oww) {
				e->pcm = j->pcm;
				e->n = j->n;
				j->pcm = NULL;
			}
			e->type = EV_ASR;
			post(e);
		}
		free(j->pcm);
		free(j);
		pthread_mutex_lock(&jmu);
		asr_used = now_ms();
		asr_running = 0;
		pthread_mutex_unlock(&jmu);
	}
	return NULL;
}

/* ---- fast lane thread ---- */

static struct fast *fl;
static atomic_uint fast_gen;
static pthread_mutex_t fmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fcv = PTHREAD_COND_INITIALIZER;
static char *fq_text;
static char fq_lang[8];
static unsigned fq_gen;

static void
fast_submit(const char *q, const char *lang, unsigned gen)
{
	pthread_mutex_lock(&fmu);
	free(fq_text);
	fq_text = strdup(q);
	snprintf(fq_lang, sizeof fq_lang, "%s", lang);
	fq_gen = gen;
	pthread_cond_signal(&fcv);
	pthread_mutex_unlock(&fmu);
}

static int
fast_piece(const char *piece, void *ud)
{
	unsigned gen = *(unsigned *)ud;
	struct ev *e;

	if (gen != fast_gen)
		return 0;
	e = ev_new(EV_FAST_TEXT);
	if (e) {
		e->text = strdup(piece);
		e->gen = gen;
		post(e);
	}
	return 1;
}

static void *
fast_main(void *arg)
{
	char err[300];

	while (!quit) {
		char *q;
		char lang[8];
		unsigned gen;
		enum fast_result r;
		struct ev *e;

		pthread_mutex_lock(&fmu);
		while (!fq_text && !quit)
			pthread_cond_wait(&fcv, &fmu);
		q = fq_text;
		fq_text = NULL;
		snprintf(lang, sizeof lang, "%s", fq_lang);
		gen = fq_gen;
		pthread_mutex_unlock(&fmu);
		if (!q)
			break;
		err[0] = 0;
		r = fast_ask(fl, q, lang, fast_piece, &gen, err, sizeof err);
		if (err[0])
			logf_("%s", err);
		e = ev_new(EV_FAST_END);
		if (e) {
			e->kind = (int)r;
			e->gen = gen;
			e->text = q;
			snprintf(e->lang, sizeof e->lang, "%s", lang);
			post(e);
		} else {
			free(q);
		}
	}
	return NULL;
}

/* ---- tts and player threads ---- */

struct line {
	char *text;
	char lang[8];
	unsigned gen;
	struct line *next;
};

static pthread_mutex_t tmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tcv = PTHREAD_COND_INITIALIZER;
static struct line *thead;
static atomic_int tts_busy;     /* lines queued or being made */
static atomic_llong first_audio; /* ms when the answer's first audio reached the speaker */

static void
tts_queue(const char *text, const char *lang)
{
	struct line *l = calloc(1, sizeof *l), **p;

	if (!l)
		return;
	l->text = strdup(text);
	snprintf(l->lang, sizeof l->lang, "%s", lang);
	l->gen = fifo_gen(&play);
	pthread_mutex_lock(&tmu);
	for (p = &thead; *p; p = &(*p)->next)
		;
	*p = l;
	tts_busy++;
	pthread_cond_signal(&tcv);
	pthread_mutex_unlock(&tmu);
}

static void
tts_drop_all(void)
{
	pthread_mutex_lock(&tmu);
	while (thead) {
		struct line *l = thead;

		thead = l->next;
		free(l->text);
		free(l);
		tts_busy--;
	}
	pthread_mutex_unlock(&tmu);
}

struct put {
	unsigned gen;
};

static int
put_audio(const int16_t *pcm, size_t n, void *ud)
{
	struct put *p = ud;

	return fifo_put(&play, pcm, n, p->gen) == n;
}

static void *
tts_main(void *arg)
{
	char err[300];

	while (!quit) {
		struct line *l;
		struct put p;

		pthread_mutex_lock(&tmu);
		while (!thead && !quit)
			pthread_cond_wait(&tcv, &tmu);
		l = thead;
		if (l)
			thead = l->next;
		pthread_mutex_unlock(&tmu);
		if (!l)
			break;
		p.gen = l->gen;
		if (p.gen == fifo_gen(&play) &&
		    tts_say(tts, l->text, l->lang, put_audio, &p, err, sizeof err) < 0)
			logf_("speech: %s", err);
		free(l->text);
		free(l);
		tts_busy--;
		/* wakes the player, which reports when everything has been heard */
		fifo_put(&play, NULL, 0, p.gen);
	}
	return NULL;
}

static atomic_int playing;

static void *
player_main(void *arg)
{
	int16_t buf[1024];
	size_t chunk = (size_t)audio_out_rate(aout) / 50; /* 20 ms */
	unsigned gen = fifo_gen(&play);

	if (chunk > sizeof buf / sizeof buf[0])
		chunk = sizeof buf / sizeof buf[0];
	while (!quit) {
		size_t n = fifo_get(&play, buf, chunk, 50);
		unsigned g = fifo_gen(&play);

		if (g != gen) {
			/* a stop: what the device still holds is dropped too */
			audio_out_flush(aout);
			gen = g;
		}
		if (n) {
			if (!first_audio)
				first_audio = now_ms() + audio_out_latency(aout) / 1000;
			playing = 1;
			if (audio_out_write(aout, buf, n) < 0) {
				struct ev *e = ev_new(EV_AUDIO_ERR);

				if (e)
					post(e);
				break;
			}
			continue;
		}
		if (playing && !tts_busy && !fifo_len(&play)) {
			struct ev *e;

			audio_out_drain(aout);
			if (fifo_len(&play) || tts_busy)
				continue;
			playing = 0;
			e = ev_new(EV_PLAYED);
			if (e)
				post(e);
		}
	}
	return NULL;
}

/* a short tone into the speaker queue: rising when listening starts, falling when it ends */
static void
earcon(int up)
{
	int rate = audio_out_rate(aout), n = rate * 9 / 100;
	int16_t *s;
	double f0 = up ? 660 : 880, f1 = up ? 990 : 550, ph = 0;

	if (!cf.earcon || !n)
		return;
	s = malloc(sizeof(int16_t) * (size_t)n);
	if (!s)
		return;
	for (int i = 0; i < n; i++) {
		double x = (double)i / n, f = f0 + (f1 - f0) * x;
		double env = sin(M_PI * x); /* no click at either end */

		ph += 2 * M_PI * f / rate;
		s[i] = (int16_t)(env * env * 0.18 * 32767 * sin(ph));
	}
	fifo_put(&play, s, (size_t)n, fifo_gen(&play));
	fifo_put(&play, NULL, 0, fifo_gen(&play));
	free(s);
}

/* a short tick: a command ran */
static void
tick(void)
{
	int rate = audio_out_rate(aout), n = rate * 4 / 100;
	int16_t *s;
	double ph = 0;

	if (!cf.earcon || !cf.command_earcon || !n)
		return;
	s = malloc(sizeof(int16_t) * (size_t)n);
	if (!s)
		return;
	for (int i = 0; i < n; i++) {
		double x = (double)i / n, env = sin(M_PI * x);

		ph += 2 * M_PI * 1320 / rate;
		s[i] = (int16_t)(env * env * 0.14 * 32767 * sin(ph));
	}
	fifo_put(&play, s, (size_t)n, fifo_gen(&play));
	fifo_put(&play, NULL, 0, fifo_gen(&play));
	free(s);
}

/* ---- control socket and watchers ---- */

static int ctl_fd = -1;
static struct client {
	int fd;
	int watch;
	char in[4096];
	size_t len;
} clients[MAX_CLIENTS];
static char last_heard[1024], last_answer[2048], last_error[300];
static char sock_path[256];

static void
client_send(struct client *c, cJSON *o)
{
	char *s = cJSON_PrintUnformatted(o);
	size_t n;

	if (!s)
		return;
	n = strlen(s);
	s[n++] = '\n';
	/* a watcher that does not read loses lines; it never blocks the voice */
	if (send(c->fd, s, n, MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && errno != EAGAIN) {
		close(c->fd);
		c->fd = -1;
	}
	free(s);
}

static cJSON *
state_obj(const char *type)
{
	cJSON *o = cJSON_CreateObject();

	cJSON_AddStringToObject(o, "type", type);
	cJSON_AddStringToObject(o, "state", mode_names[mode]);
	cJSON_AddStringToObject(o, "voice_mode", vmode_name(vmode));
	cJSON_AddStringToObject(o, "heard", last_heard);
	cJSON_AddStringToObject(o, "answer", last_answer);
	if (last_error[0])
		cJSON_AddStringToObject(o, "error", last_error);
	return o;
}

static void
broadcast(void)
{
	cJSON *o = state_obj("state");

	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i].fd >= 0 && clients[i].watch)
			client_send(&clients[i], o);
	cJSON_Delete(o);
}

static void
set_mode(int m)
{
	if (mode != m) {
		mode = m;
		broadcast();
	}
}

static int
ctl_open(void)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	const char *r = getenv("XDG_RUNTIME_DIR");
	int fd;

	snprintf(sock_path, sizeof sock_path, "%s/ardai-voice.sock",
		 r && *r ? r : "/tmp");
	if (strlen(sock_path) >= sizeof sa.sun_path) {
		logf_("control socket %s: path too long", sock_path);
		return -1;
	}
	memcpy(sa.sun_path, sock_path, strlen(sock_path) + 1);
	unlink(sock_path);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 8) < 0) {
		logf_("control socket %s: %s", sock_path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	chmod(sock_path, 0600);
	return fd;
}

static int
same_user(int fd)
{
	struct ucred cr;
	socklen_t len = sizeof cr;

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) < 0)
		return 0;
	return cr.uid == getuid();
}

/* ---- the conversation with ardaid ---- */

static struct ardaic *ac;      /* the question being answered */
static cJSON *ac_question;     /* the ask, kept for a retry next to a busy conversation */
static long ac_req;
static int ac_retried;
static int answer_done = 1;    /* ardaid sent done, closed, or nothing was asked */
static struct text_split split;
static size_t spoken_chars;
static int cut_note;           /* "the rest is on the screen" was said */
static char q_lang[8];
static struct {
	long long t_end, t_asr_done, t_sent, t_first_text, t_first_queued;
	long long asr_ms;
	int by_oww;
	const char *wake; /* "model", "name" (Whisper heard it), "followup", "key" (listen) */
	const char *lane; /* "fast", "ardai", "fast+ardai" (handed over), "command", "dictation" */
	float spk;        /* the speaker gate's cosine, < -1 not measured */
} tm;
static unsigned q_gen;          /* the question being answered (fast lane pieces carry it) */

static const char *
say_lang(void)
{
	return q_lang[0] ? q_lang : cf.speak_lang;
}

static int
en(void)
{
	return !strcmp(say_lang(), "en");
}

static void
speak(const char *raw)
{
	char sp[2048];
	const char *l = text_lang(raw, say_lang());

	if (cf.max_spoken && spoken_chars > (size_t)cf.max_spoken) {
		if (!cut_note) {
			cut_note = 1;
			tts_queue(en() ? "The rest is on the screen." : "Devamı ekranda.", say_lang());
		}
		return;
	}
	text_speakable(raw, l, sp, sizeof sp);
	if (!*sp)
		return;
	spoken_chars += strlen(sp);
	if (!tm.t_first_queued)
		tm.t_first_queued = now_ms();
	tts_queue(sp, l);
	if (mode == M_THINK)
		set_mode(M_SPEAK);
}

static void
drain_sentences(int all)
{
	char s[2048];

	while (text_split_next(&split, s, sizeof s))
		speak(s);
	if (all && text_split_flush(&split, s, sizeof s))
		speak(s);
}

static struct ardaic *ac_reading; /* the client ardaic_read is in, closed after it returns */
static struct ardaic *ac_closing;

static void
end_question(void)
{
	if (ac && ac == ac_reading)
		ac_closing = ac; /* on_ardai runs inside ardaic_read: close it there, after */
	else if (ac)
		ardaic_close(ac);
	ac = NULL;
	ac_req = 0;
}

/* stops speaking now: what is queued, what is being made and what the device holds */
static void
hush(void)
{
	tts_drop_all();
	fifo_clear(&play);
}

static void
stop_all(const char *why)
{
	char err[200];

	hush();
	fast_gen++; /* the fast lane's answer, if one streams, is dropped */
	if (ac && ac_req > 0 && !answer_done) {
		cJSON *r = cJSON_CreateObject();

		cJSON_AddStringToObject(r, "op", "stop");
		cJSON_AddNumberToObject(r, "req", (double)ac_req);
		cJSON_Delete(ardaic_call(cf.ardai_socket[0] ? cf.ardai_socket : NULL, r, 2000, err,
					 sizeof err));
	}
	end_question();
	answer_done = 1;
	factor_stop(&fx);
	vap.id = 0;
	approve_until = 0;
	logf_("stopped (%s)", why);
}

static void approval_asked(cJSON *d);

static void
on_ardai(cJSON *m, void *ud)
{
	const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(m, "type")) ?: "";
	cJSON *d = cJSON_GetObjectItem(m, "data");
	long req = (long)cJSON_GetNumberValue(cJSON_GetObjectItem(m, "req"));

	if (!ac)
		return; /* lines after the question ended, in the same read */
	if (!strcmp(type, "accepted")) {
		ac_req = req;
		return;
	}
	if (!strcmp(type, "busy") && !ac_retried && ac_question) {
		/* a question runs in the current conversation: ask in a new one next to it */
		cJSON *q = cJSON_Duplicate(ac_question, 1);

		ac_retried = 1;
		cJSON_DeleteItemFromObject(q, "conv");
		cJSON_AddNumberToObject(q, "conv", 0);
		if (ardaic_send(ac, q) == 0)
			return;
	}
	if (!strcmp(type, "busy") || (!strcmp(type, "error") && (!req || req == ac_req))) {
		const char *msg = cJSON_GetStringValue(cJSON_GetObjectItem(m, "msg"));

		if (!msg && d)
			msg = cJSON_GetStringValue(cJSON_GetObjectItem(d, "msg"));
		snprintf(last_error, sizeof last_error, "%s", msg ? msg : type);
		logf_("ardaid: %s", last_error);
		drain_sentences(1);
		speak(en() ? "Something went wrong; the details are on the screen."
			   : "Bir sorun oldu, ayrıntısı ekranda.");
		answer_done = 1;
		end_question();
		return;
	}
	if (ac_req && req && req != ac_req)
		return;
	if (!strcmp(type, "text")) {
		const char *t = d ? cJSON_GetStringValue(cJSON_GetObjectItem(d, "t")) : NULL;

		if (!t)
			return;
		if (!tm.t_first_text)
			tm.t_first_text = now_ms();
		if (strlen(last_answer) + strlen(t) < sizeof last_answer)
			strcat(last_answer, t);
		text_split_feed(&split, t);
		drain_sentences(0);
	} else if (!strcmp(type, "approval")) {
		drain_sentences(1);
		approval_asked(d);
	} else if (!strcmp(type, "done")) {
		drain_sentences(1);
		answer_done = 1;
		end_question();
	}
}

static const char *
voice_note(int english)
{
	if (english)
		return "[Voice: this question was spoken to ardai and the answer is read aloud. "
		       "Answer in English in a few short spoken sentences, without markdown, lists, "
		       "tables or code. Say what matters first.]\n";
	return "[Ses: bu soru ardai'ye sesli soruldu ve cevap sesli okunacak. Türkçe, birkaç kısa "
	       "konuşma cümlesiyle cevap ver; markdown, liste, tablo ya da kod yazma. Önemli olanı "
	       "önce söyle.]\n";
}

static void ask_ardai(const char *question);

/* what a new turn starts from: heard is what goes into the log (not dictated text) */
static void
begin_turn(const char *heard, const char *lang, const char *lane)
{
	snprintf(last_heard, sizeof last_heard, "%s", heard);
	last_answer[0] = 0;
	last_error[0] = 0;
	snprintf(q_lang, sizeof q_lang, "%s", !strcmp(lang, "en") ? "en" : "tr");
	text_split_init(&split, q_lang);
	spoken_chars = 0;
	cut_note = 0;
	answer_done = 0;
	ac_retried = 0;
	first_audio = 0;
	tm.t_first_text = tm.t_first_queued = 0;
	tm.t_sent = now_ms();
	tm.lane = lane;
	q_gen = ++fast_gen;
	set_mode(M_THINK);
}

static void
ask(const char *question, const char *lang)
{
	begin_turn(question, lang, "ardai");
	logf_("heard (%s): %s", q_lang, question);
	if (no_ardai) {
		/* --echo: the answer is what was heard */
		tm.t_first_text = now_ms();
		snprintf(last_answer, sizeof last_answer, "%s", question);
		text_split_feed(&split, question);
		drain_sentences(1);
		answer_done = 1;
		return;
	}
	if (fl) {
		/* the fast lane answers or hands over (EV_FAST_END); it checks the model itself */
		tm.lane = "fast";
		fast_submit(question, q_lang, q_gen);
		return;
	}
	ask_ardai(question);
}

static void
ask_ardai(const char *question)
{
	char err[300], *full;
	size_t n;
	cJSON *q;

	ac = ardaic_connect(cf.ardai_socket[0] ? cf.ardai_socket : NULL, err, sizeof err);
	if (!ac) {
		logf_("%s", err);
		snprintf(last_error, sizeof last_error, "%s", err);
		speak(en() ? "ardai is not running." : "ardai şu an çalışmıyor.");
		answer_done = 1;
		return;
	}
	n = strlen(question) + 600;
	full = malloc(n);
	if (!full) {
		end_question();
		answer_done = 1;
		return;
	}
	snprintf(full, n, "%s%s", voice_note(en()), question);
	q = cJSON_CreateObject();
	cJSON_AddStringToObject(q, "op", "ask");
	cJSON_AddStringToObject(q, "text", full);
	free(full);
	if (cf.new_conversation)
		cJSON_AddNumberToObject(q, "conv", 0);
	cJSON_Delete(ac_question);
	ac_question = cJSON_Duplicate(q, 1);
	if (ardaic_send(ac, q) < 0) {
		end_question();
		speak(en() ? "ardai is not running." : "ardai şu an çalışmıyor.");
		answer_done = 1;
	}
}

/* ---- records under data= ---- */

static void
mkdirs(const char *path)
{
	char p[CONF_PATH + 64];

	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0700);
			*s = '/';
		}
	mkdir(p, 0700);
}

/* a clip for retraining the wake word: false wakes are hard negatives, true ones positives */
static void
save_clip(const char *sub, const float *pcm, size_t n)
{
	char dir[CONF_PATH + 32], path[CONF_PATH + 96];
	struct timespec ts;
	struct tm lt;
	int16_t *s;

	if (!cf.keep_wake_clips || !n || bench || vap.id)
		return; /* while an approval waits the clip could hold the code */
	if (vmode == VMODE_DICTATE)
		return; /* dictated speech is never kept: it may be a password */
	if (n > (size_t)RATE * 4)
		n = (size_t)RATE * 4; /* the name is at the start */
	snprintf(dir, sizeof dir, "%s/%s", cf.data, sub);
	mkdirs(dir);
	clock_gettime(CLOCK_REALTIME, &ts);
	localtime_r(&ts.tv_sec, &lt);
	snprintf(path, sizeof path, "%s/%04d%02d%02d-%02d%02d%02d-%03ld.wav", dir,
		 lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec,
		 ts.tv_nsec / 1000000);
	s = malloc(sizeof(int16_t) * n);
	if (!s)
		return;
	for (size_t i = 0; i < n; i++)
		s[i] = (int16_t)(pcm[i] * 32767.0f);
	if (wav_write(path, s, n, RATE) < 0)
		logf_("cannot write %s: %s", path, strerror(errno));
	free(s);
}

/* one line per answered turn: timings in ms (ardai-voice bench reads the same numbers) */
static cJSON *
timings(void)
{
	cJSON *o = cJSON_CreateObject();
	long long fa = first_audio;

	cJSON_AddStringToObject(o, "heard", last_heard);
	cJSON_AddStringToObject(o, "wake", tm.wake ? tm.wake : "");
	cJSON_AddStringToObject(o, "lane", tm.lane ? tm.lane : "");
	cJSON_AddNumberToObject(o, "asr_ms", (double)tm.asr_ms);
	if (tm.spk >= -1)
		cJSON_AddNumberToObject(o, "speaker", (double)((int)(tm.spk * 1000)) / 1000);
	if (tm.t_end) {
		/* from the end of speech: */
		cJSON_AddNumberToObject(o, "endpoint_ms", (double)cf.end_silence);
		cJSON_AddNumberToObject(o, "to_text_ms", (double)(tm.t_asr_done - tm.t_end));
		if (tm.t_first_text)
			cJSON_AddNumberToObject(o, "to_first_word_ms",
						(double)(tm.t_first_text - tm.t_end));
		if (fa)
			cJSON_AddNumberToObject(o, "to_first_audio_ms", (double)(fa - tm.t_end));
	}
	if (tm.t_first_text)
		cJSON_AddNumberToObject(o, "ardai_first_word_ms",
					(double)(tm.t_first_text - tm.t_sent));
	if (fa && tm.t_first_queued)
		cJSON_AddNumberToObject(o, "tts_first_audio_ms", (double)(fa - tm.t_first_queued));
	return o;
}

static void
log_turn(void)
{
	char path[CONF_PATH + 32];
	cJSON *o;
	char *s;
	FILE *f;

	if (!last_heard[0])
		return;
	o = timings();
	{
		time_t t = time(NULL);
		char when[32];

		strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S%z", localtime(&t));
		cJSON_AddStringToObject(o, "ts", when);
	}
	s = cJSON_PrintUnformatted(o);
	cJSON_Delete(o);
	if (!s)
		return;
	if (bench) {
		puts(s);
		free(s);
		return;
	}
	logf_("turn: %s", s);
	mkdirs(cf.data);
	snprintf(path, sizeof path, "%s/turns.jsonl", cf.data);
	f = fopen(path, "a");
	if (f) {
		fprintf(f, "%s\n", s);
		fclose(f);
	}
	free(s);
}

/* ---- events ---- */

static void
answer_finished(void)
{
	log_turn();
	if (bench || input_ended) {
		quit = 1;
		return;
	}
	if (cf.followup)
		followup_until = now_ms() + cf.followup;
	set_mode(M_IDLE);
}

/* the name was said: stop talking and listen */
static void
wake_go(void)
{
	if (!answer_done || tts_busy || playing)
		stop_all("wake word");
	earcon(1);
	broadcast();
}

/* back to what ardai did before a false wake */
static void
wake_undo(void)
{
	set_mode(!answer_done || tts_busy || playing ? M_SPEAK : M_IDLE);
}



/* ---- approvals by voice (vapprove.h) ---- */

static int
voice_approve_on(void)
{
	return cf.voice_approve && gate_on && owner;
}

static int
challenge_number(void)
{
	unsigned char b = 0;

	if (getrandom(&b, 1, 0) != 1)
		b = (unsigned char)(now_ms() & 0xff);
	return 10 + b % 90;
}

/* ardaid asks for an approval of the question being answered */
static void
approval_asked(cJSON *d)
{
	const char *title = d ? cJSON_GetStringValue(cJSON_GetObjectItem(d, "title")) : NULL;
	const char *detail = d ? cJSON_GetStringValue(cJSON_GetObjectItem(d, "detail")) : NULL;
	const char *retry = d ? cJSON_GetStringValue(cJSON_GetObjectItem(d, "retry")) : NULL;
	int code = d && cJSON_IsTrue(cJSON_GetObjectItem(d, "code"));
	long id = d ? (long)cJSON_GetNumberValue(cJSON_GetObjectItem(d, "id")) : 0;
	char s[900], det[240];

	if (!title || !*title)
		title = en() ? "a step" : "bir adım";
	factor_stop(&fx); /* a check still running belongs to the approval before this one */
	if (retry && code && id == vap.id) {
		/* ardai-root said the code was wrong: three in ten minutes lock voice sudo */
		if (now_ms() - wrong_since > 600000)
			wrong_codes = 0, wrong_since = now_ms();
		if (++wrong_codes >= 3) {
			sudo_voice_locked_until = now_ms() + 600000;
			wrong_codes = 0;
			logf_("approval: three wrong codes, voice sudo locked for 10 minutes");
		}
	}
	if (!voice_approve_on() || id <= 0 || (code && now_ms() < sudo_voice_locked_until)) {
		vap.id = 0;
		snprintf(s, sizeof s,
			 code && now_ms() < sudo_voice_locked_until
				 ? (en() ? "Voice sudo is locked for a while after three wrong codes. "
					   "Approve %s on the screen."
					 : "Üç yanlış koddan sonra sesle sudo bir süre kilitli. %s için "
					   "ekrandan onay ver.")
				 : (en() ? "I need your approval for %s. It is on the screen."
					 : "Onayını bekliyorum: %s. Ekrandan onaylayabilirsin."),
			 title);
		speak(s);
		return;
	}
	/* what will run, read back, then a new number: an old recording of "yes" cannot answer */
	snprintf(det, sizeof det, "%s", detail ? detail : "");
	vap.id = id;
	vap.challenge = challenge_number();
	vap.needs_code = code;
	vap.stage = 1;
	vap.tries = 0;
	vap.quiet = 1;
	snprintf(s, sizeof s,
		 en() ? "Approval: %s. %s. To approve, say: approve %d. To refuse, say: deny."
		      : "Onay gerekiyor: %s. %s. Onaylamak için onayla %d de, reddetmek için reddet.",
		 title, det, vap.challenge);
	speak(s);
	logf_("approval %ld read out, waiting for the owner's voice", id);
}

static void
approval_done(const char *said)
{
	factor_stop(&fx);
	vap.id = 0;
	vap.stage = 0;
	approve_until = 0;
	if (said)
		speak(said);
	set_mode(M_THINK); /* the question goes on */
}

/* answers ardaid; the code (may be NULL) is wiped here */
static int
approval_send(int ok, char *code, char *err, size_t n)
{
	cJSON *r = cJSON_CreateObject(), *a;
	int rc = -1;

	cJSON_AddStringToObject(r, "op", "approve");
	cJSON_AddNumberToObject(r, "id", (double)vap.id);
	cJSON_AddBoolToObject(r, "ok", ok);
	cJSON_AddStringToObject(r, "by", "voice");
	if (code)
		cJSON_AddStringToObject(r, "code", code);
	a = ardaic_call(cf.ardai_socket[0] ? cf.ardai_socket : NULL, r, 3000, err, n);
	if (code)
		memset(code, 0, strlen(code));
	cJSON_Delete(r); /* the request held the code: free it now */
	if (a && !strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(a, "type")) ?: "", "ok"))
		rc = 0;
	else if (a)
		snprintf(err, n, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(a, "msg")) ?: "refused");
	cJSON_Delete(a);
	return rc;
}

/* the number (and the outside check, if any) passed: the code, or the approval itself */
static void
approval_granted(void)
{
	char err[300];

	if (vap.needs_code) {
		vap.stage = 2;
		vap.quiet = 1;
		speak(en() ? "Say code, then the six digits one by one."
			   : "Kod de, sonra altı rakamı tek tek söyle.");
		return;
	}
	if (approval_send(1, NULL, err, sizeof err) < 0) {
		logf_("approval: %s", err);
		approval_done(en() ? "ardai did not take the approval." : "ardai onayı almadı.");
	} else {
		approval_done(en() ? "Approved." : "Onaylandı.");
	}
}

/* ---- approve_factor (factor.h): one more check, such as ardai-face ---- */

static void
factor_said(const char *s, void *ud)
{
	speak(s);
}

static void
approval_factor_begin(void)
{
	char err[300];

	if (factor_start(&fx, cf.approve_factor, err, sizeof err) < 0) {
		logf_("approve_factor: %s", err);
		approval_done(en() ? "The extra check did not start. Approve on the screen."
				   : "Ek kontrol başlamadı. Ekrandan onaylayabilirsin.");
		return;
	}
	vap.stage = 3;
	vap.quiet = 0;
	factor_deadline = now_ms() + (long long)cf.approve_factor_timeout * 1000;
	/* "reddet" and "dur" are heard without the name while it checks */
	approve_until = factor_deadline;
	set_mode(M_IDLE);
	logf_("approval %ld: approve_factor started", vap.id);
}

/* the main loop, after poll: its prompts, then its result */
static void
approval_factor_poll(int timed_out)
{
	enum factor_result r = timed_out ? FACTOR_FAIL : factor_poll(&fx, factor_said, NULL);
	char s[700];

	if (r == FACTOR_RUNNING)
		return;
	if (timed_out) {
		factor_stop(&fx);
		snprintf(fx.reason, sizeof fx.reason, "timeout");
		fx.last_say[0] = 0;
	}
	logf_("approval %ld: approve_factor %s (%s)", vap.id,
	      r == FACTOR_OK ? "passed" : r == FACTOR_UNAVAILABLE ? "could not check" : "failed",
	      fx.reason);
	approve_until = 0;
	if (r == FACTOR_OK) {
		approval_granted();
		return;
	}
	if (r == FACTOR_UNAVAILABLE && !cf.approve_factor_unavailable) {
		speak(en() ? "The extra check is not available, I go on by voice alone."
			   : "Ek kontrol şu an yapılamıyor, yalnızca sesle devam ediyorum.");
		approval_granted();
		return;
	}
	snprintf(s, sizeof s, "%s%s%s", fx.last_say,
		 fx.last_say[0] ? " " : "",
		 r == FACTOR_UNAVAILABLE
			 ? (en() ? "The extra check is not available. Approve on the screen."
				 : "Ek kontrol şu an yapılamıyor. Ekrandan onaylayabilirsin.")
			 : (en() ? "Approve on the screen." : "Ekrandan onaylayabilirsin."));
	approval_done(s);
}

/* a turn while an approval waits: 1 when it was about the approval (the turn ends) */
static int
approval_turn(const char *text, float spk)
{
	char code[16], err[300];
	long num = -1;
	int k;

	if (!vap.id)
		return 0;
	k = va_parse(text, &num, code, sizeof code);
	if (k == VA_NONE)
		return 0;
	if (gate_on && spk < cf.speaker_threshold_approve) {
		memset(code, 0, sizeof code);
		logf_("approval: speaker %.2f < %.2f, not accepted", spk, cf.speaker_threshold_approve);
		speak(en() ? "I could not be sure it was you. Approve on the screen."
			   : "Sen olduğundan emin olamadım. Ekrandan onaylayabilirsin.");
		vap.quiet = 1; /* back to listening once this is said */
		return 1;
	}
	if (k == VA_DENY) {
		if (approval_send(0, NULL, err, sizeof err) < 0)
			logf_("approval: %s", err);
		approval_done(en() ? "Denied." : "Reddedildi.");
		return 1;
	}
	if (k == VA_APPROVE && vap.stage == 1) {
		if (num != vap.challenge) {
			if (++vap.tries >= 3) {
				approval_done(en() ? "Wrong number three times. Approve on the screen."
						   : "Üç kez yanlış sayı. Ekrandan onaylayabilirsin.");
				return 1;
			}
			speak(en() ? "That was not the number." : "Sayı tutmadı.");
			vap.quiet = 1;
			return 1;
		}
		if (cf.approve_factor[0])
			approval_factor_begin();
		else
			approval_granted();
		return 1;
	}
	if (k == VA_CODE && vap.stage == 2) {
		int rc = approval_send(1, code, err, sizeof err);

		memset(code, 0, sizeof code);
		if (rc < 0)
			logf_("approval: %s", err);
		/* a wrong code comes back from ardaid as the same approval again */
		approval_done(rc < 0 ? (en() ? "ardai did not take the code." : "ardai kodu almadı.")
				     : (en() ? "Code sent." : "Kodu ilettim."));
		return 1;
	}
	memset(code, 0, sizeof code);
	return 0;
}

/* ---- hands-free: modes, commands, dictation, the speaker gate ---- */

static void
set_vmode(int m, int announce)
{
	static const char *const tr[] = {"Uyku modu.", "Komut modu.", "Yazı modu."};
	static const char *const enn[] = {"Sleep mode.", "Command mode.", "Dictation mode."};

	last_cmd_ms = now_ms();
	last_typed_ms = 0;
	if (vmode == m)
		return;
	vmode = m;
	logf_("voice mode: %s", vmode_name(m));
	if (announce)
		speak(en() ? enn[m] : tr[m]);
	broadcast();
}

/* a line of commands.conf matched what was said: run it (the turn ends here) */
static void
run_command(const char *line, const char *heard, const char *lang)
{
	struct act a;
	char err[300];

	begin_turn(heard, lang, "command");
	last_cmd_ms = now_ms();
	logf_("command (%s): %s -> %s", q_lang, heard, line);
	if (act_parse(line, &a) < 0) {
		logf_("not an action: %s (commands.conf)", line);
		snprintf(last_error, sizeof last_error, "bad action: %s", line);
		speak(en() ? "That command's action is wrong." : "Bu komutun eylemi hatalı.");
		answer_done = 1;
		return;
	}
	switch (a.kind) {
	case ACT_MODE:
		set_vmode(a.mode, 1);
		break;
	case ACT_SAY:
		speak(a.arg);
		break;
	case ACT_ASK:
		ask(a.arg, lang);
		return;
	default:
		if (act_run(&a, err, sizeof err) < 0) {
			snprintf(last_error, sizeof last_error, "%s", err);
			logf_("command failed: %s", err);
			speak(err);
		} else {
			tick();
		}
	}
	answer_done = 1;
}

/*
 * Dictation: what was said is typed into the focused window, unless it is one of the
 * dictation phrases (cmd.c [dictation]). The text never reaches a model and is never
 * written to the log: it may be a password.
 */
static void
dictate(const char *text, const char *lang)
{
	char line[CMD_ACT], buf[4200], err[300];
	const char *t = text;
	size_t o = 0;

	if (cmds_match(&cmds, text, 1, line, sizeof line)) {
		run_command(line, text, lang);
		return;
	}
	while (*t == ' ')
		t++;
	if (!*t) {
		wake_undo();
		return;
	}
	begin_turn("[dictation]", lang, "dictation");
	if (last_typed_ms && now_ms() - last_typed_ms < 60000 && !strchr(".,;:!?)", *t))
		buf[o++] = ' ';
	snprintf(buf + o, sizeof buf - o, "%s", t);
	o = strlen(buf);
	while (o && buf[o - 1] == ' ')
		buf[--o] = 0;
	if (xin_text(buf, err, sizeof err) < 0) {
		snprintf(last_error, sizeof last_error, "%s", err);
		logf_("dictation: %s", err);
		speak(err);
	} else {
		logf_("dictated %zu bytes", o);
	}
	last_typed_ms = last_cmd_ms = now_ms();
	answer_done = 1;
}

static void
profile_path(char *out, size_t n)
{
	if (cf.speaker_profile[0])
		snprintf(out, n, "%s", cf.speaker_profile);
	else
		snprintf(out, n, "%s/speaker/owner.emb", cf.data);
}

/* (re)reads the model and the owner's profile; gate_on follows speaker_gate= */
static void
gate_setup(void)
{
	char mp[CONF_PATH], pp[CONF_PATH + 32], err[600];
	int have = 0;

	if (cf.speaker_gate == GATE_OFF) {
		gate_on = 0;
		return;
	}
	conf_model_path(&cf, cf.speaker_model, mp, sizeof mp);
	profile_path(pp, sizeof pp);
	pthread_mutex_lock(&spkmu);
	if (!spk && access(mp, R_OK) == 0 && !(spk = spk_open(mp, cf.speaker_provider, 1, err, sizeof err)))
		logf_("speaker gate: %s", err);
	free(owner);
	owner = NULL;
	if (access(pp, R_OK) == 0 && spk_load(pp, &owner, &owner_dim, err, sizeof err) < 0)
		logf_("speaker gate: %s", err);
	if (owner && spk && spk_dim(spk) != owner_dim) {
		logf_("speaker gate: %s was made with another model; run ardai-voice enroll", pp);
		free(owner);
		owner = NULL;
	}
	have = owner && spk;
	pthread_mutex_unlock(&spkmu);
	gate_on = cf.speaker_gate == GATE_ON || have;
	if (gate_on && !have)
		logf_("speaker gate: on, but %s; nothing will pass (ardai-voice enroll)",
		      spk ? "there is no profile yet" : "the model is missing (ardai-voice-models)");
	else
		logf_("speaker gate: %s", gate_on ? "on" : "off (no profile: ardai-voice enroll)");
}

/* the owner's profile from their own clips under data=; a line for the caller in msg */
static int
enroll(char *msg, size_t n)
{
	static const char *const subs[] = {"wake-heard", "recordings/speech", "recordings/ardai",
					   "enroll", NULL};
	char mp[CONF_PATH], pp[CONF_PATH + 32], err[600];
	float *vecs = NULL, *mean = NULL, st[2] = {0, 0};
	int dim, nv = 0, cap = 0, kept, rc = -1;

	conf_model_path(&cf, cf.speaker_model, mp, sizeof mp);
	pthread_mutex_lock(&spkmu);
	if (!spk && !(spk = spk_open(mp, cf.speaker_provider, 1, err, sizeof err))) {
		pthread_mutex_unlock(&spkmu);
		snprintf(msg, n, "%s", err);
		return -1;
	}
	dim = spk_dim(spk);
	for (int i = 0; subs[i] && nv < 600; i++) {
		char dir[CONF_PATH + 64];
		DIR *d;
		struct dirent *de;

		snprintf(dir, sizeof dir, "%s/%s", cf.data, subs[i]);
		if (!(d = opendir(dir)))
			continue;
		while ((de = readdir(d)) && nv < 600) {
			char path[CONF_PATH + 400];
			struct wav w;
			size_t l = strlen(de->d_name);
			float *pcm;

			if (l < 5 || strcmp(de->d_name + l - 4, ".wav"))
				continue;
			snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
			if (wav_read(path, &w, err, sizeof err) < 0)
				continue;
			if (w.rate != RATE || w.n < RATE / 2) {
				wav_free(&w);
				continue;
			}
			if (nv == cap) {
				float *nvp = realloc(vecs, sizeof(float) * (size_t)dim * (size_t)(cap = cap ? cap * 2 : 64));

				if (!nvp) {
					wav_free(&w);
					break;
				}
				vecs = nvp;
			}
			pcm = malloc(sizeof(float) * w.n);
			if (pcm) {
				for (size_t k = 0; k < w.n; k++)
					pcm[k] = w.pcm[k] / 32768.0f;
				if (spk_embed(spk, pcm, w.n, vecs + (size_t)nv * dim) == 0)
					nv++;
				free(pcm);
			}
			wav_free(&w);
		}
		closedir(d);
	}
	pthread_mutex_unlock(&spkmu);
	mean = malloc(sizeof(float) * (size_t)dim);
	kept = mean ? spk_profile(vecs, nv, dim, 0.35f, mean, st) : -1;
	if (kept < 0) {
		snprintf(msg, n, "%d usable clips under %s; at least 3 of your own voice are needed "
			 "(ardai-voice record -n 20 speech)", nv, cf.data);
		goto out;
	}
	profile_path(pp, sizeof pp);
	{
		char dir[CONF_PATH + 32], *sl;

		snprintf(dir, sizeof dir, "%s", pp);
		if ((sl = strrchr(dir, '/'))) {
			*sl = 0;
			mkdirs(dir);
		}
	}
	if (spk_save(pp, mean, dim, kept) < 0) {
		snprintf(msg, n, "cannot write %s: %s", pp, strerror(errno));
		goto out;
	}
	gate_setup();
	{
		/* a threshold a little under the weakest of the owner's own clips */
		float sug = st[0] - 0.05f;

		sug = sug < 0.35f ? 0.35f : sug > 0.75f ? 0.75f : sug;
		snprintf(msg, n, "profile from %d of %d clips (lowest %.2f, median %.2f); "
			 "speaker_threshold=%.2f now, %.2f suggested; gate %s",
			 kept, nv, st[0], st[1], cf.speaker_threshold, sug, gate_on ? "on" : "off");
	}
	rc = 0;
out:
	free(vecs);
	free(mean);
	logf_("enroll: %s", msg);
	return rc;
}

static void
heard(struct ev *e)
{
	const char *text = e->text ? e->text : "";
	const char *lang = e->lang[0] && strcmp(e->lang, "auto") ? e->lang : cf.language;
	int off;

	if (!strcmp(lang, "auto"))
		lang = text_lang(text, cf.speak_lang);
	if (e->kind == A_WAKE) {
		/*
		 * Whisper is sure of a name it hears, not of one it misses: alone, a short
		 * name is often written as another word. So a miss stays quiet (no beep, ardai
		 * goes on talking) and the whole question decides, as with wake_confirm=late.
		 */
		if (text_wake(text, cf.wake_words, cf.nwake_words) >= 0) {
			wake_ok = e->by_oww;
			logf_("wake confirmed in %lld ms", e->t_asr);
			save_clip("wake-heard", e->pcm, e->n);
			wake_go();
		} else {
			logf_("wake not confirmed yet (Whisper: %s), the question decides", text);
		}
		return;
	}
	if (e->kind == A_CHECK && e->pcm) {
		/* the start of a long idle segment held the name: recognize all of it */
		if (text_wake(text, cf.wake_words, cf.nwake_words) >= 0 || e->followup) {
			set_mode(M_THINK);
			asr_submit(e->pcm, e->n, A_TURN, 0, e->followup, e->t_end);
			e->pcm = NULL;
		}
		return;
	}
	tm.t_end = e->t_end;
	tm.asr_ms = e->t_asr;
	tm.t_asr_done = now_ms();
	tm.by_oww = e->by_oww;
	off = text_wake(text, cf.wake_words, cf.nwake_words);
	tm.wake = e->by_oww ? "model" : off >= 0 ? "name" : e->followup ? "followup" : "key";
	if (e->kind == A_CHECK && off < 0 && !e->followup)
		return; /* idle speech without the name: not for ardai */
	if (off < 0 && e->by_oww && cf.wake_confirm != CONFIRM_OFF && e->by_oww != wake_ok) {
		/* the classifier fired, but Whisper did not hear the name: a false wake */
		logf_("false wake%s (heard: %s)", e->followup ? ", kept as a follow-up" : "",
		      vmode == VMODE_DICTATE ? "[dictation]" : text);
		save_clip("false-wakes", e->pcm ? e->pcm : NULL, e->pcm ? e->n : 0);
		if (!e->followup) {
			wake_undo(); /* with the early check, ardai may still be talking */
			return;
		}
		tm.wake = "followup";
	}
	if (off >= 0) {
		/* the name: the audio before the classifier fired (early confirm saved it) */
		if (e->by_oww && e->by_oww != wake_ok && !e->followup)
			save_clip("wake-heard", e->pcm, e->n < (size_t)WAKE_BACK ? e->n : (size_t)WAKE_BACK);
		/* the name while ardai talks: stop the old answer before the new question
		 * (with Whisper as the wake word, or when the early check missed the name;
		 * a confirmed classifier wake has stopped it already) */
		if ((!answer_done || tts_busy || playing) && !vap.id)
			stop_all("wake word");
		text += off;
	}
	if (text_is_stop(text, cf.stop_words, cf.nstop_words)) {
		stop_all("stop word");
		earcon(0);
		set_mode(M_IDLE);
		return;
	}
	if (!*text) {
		if (off >= 0) {
			/* only the name: the question comes next */
			earcon(1);
			atomic_store(&listen_now, 1);
			return;
		}
		set_mode(M_IDLE);
		return;
	}
	tm.spk = e->spk;
	if (gate_on && e->spk < cf.speaker_threshold) {
		/* not the owner's voice (a video, someone in the room): nothing happens */
		logf_("speaker gate: %.2f < %.2f, ignored", e->spk, cf.speaker_threshold);
		wake_undo();
		return;
	}
	if (vap.id && approval_turn(text, e->spk))
		return;
	if (vap.id) {
		/* anything else while an approval waits: not a command, not dictation */
		logf_("approval waiting: not an answer, ignored");
		set_mode(M_IDLE);
		return;
	}
	if (vmode == VMODE_DICTATE) {
		dictate(text, lang);
		return;
	}
	{
		char line[CMD_ACT];

		if (cmds_match(&cmds, text, 0, line, sizeof line)) {
			run_command(line, text, lang);
			return;
		}
	}
	if (vmode == VMODE_COMMAND && off < 0) {
		/* command mode: speech that is no command, without the name, is not for ardai */
		logf_("command mode: no command in what was heard");
		wake_undo();
		return;
	}
	ask(text, lang);
}

static void
handle(struct ev *e)
{
	switch (e->type) {
	case EV_WAKE:
		if (early_confirm && e->pcm) {
			/* ardai keeps talking until Whisper has heard the name */
			asr_submit(e->pcm, e->n, A_WAKE, e->by_oww, 0, e->t_end);
			e->pcm = NULL;
			broadcast();
			break;
		}
		wake_go();
		break;
	case EV_BARGE:
		stop_all("barge-in");
		broadcast();
		break;
	case EV_SPEECH:
		broadcast();
		break;
	case EV_TURN:
		set_mode(M_THINK);
		asr_submit(e->pcm, e->n, A_TURN, e->by_oww, e->followup, e->t_end);
		e->pcm = NULL;
		break;
	case EV_SEGMENT:
		if (mode == M_SPEAK && !e->followup && !asr_wake)
			break;
		asr_submit(e->pcm, e->n, e->followup ? A_TURN : A_CHECK, 0, e->followup, e->t_end);
		e->pcm = NULL;
		break;
	case EV_TIMEOUT:
		if (e->by_oww && e->by_oww != wake_ok && cf.wake_confirm != CONFIRM_OFF && e->pcm) {
			/* with speech in it, it may be a name Whisper missed: not a negative */
			logf_("wake without a question (%s)", e->voiced ? "unsure" : "false");
			save_clip(e->voiced ? "wake-unsure" : "false-wakes", e->pcm,
				  e->n < (size_t)WAKE_BACK ? e->n : (size_t)WAKE_BACK);
		}
		if (early_confirm && e->by_oww && e->by_oww != wake_ok) {
			wake_undo(); /* ardai never reacted to it: no sound either */
		} else {
			earcon(0);
			set_mode(M_IDLE);
		}
		if (bench || input_ended)
			quit = 1;
		break;
	case EV_ASR:
		if (e->kind != A_TURN && e->kind != A_WAKE && mode != M_IDLE && mode != M_SPEAK)
			break;
		heard(e);
		break;
	case EV_PLAYED:
		break;
	case EV_FAST_TEXT:
		if (e->gen != q_gen || answer_done)
			break;
		if (!tm.t_first_text)
			tm.t_first_text = now_ms();
		if (strlen(last_answer) + strlen(e->text) < sizeof last_answer)
			strcat(last_answer, e->text);
		text_split_feed(&split, e->text);
		drain_sentences(0);
		break;
	case EV_FAST_END:
		if (e->gen != q_gen || answer_done)
			break;
		if (e->kind == FAST_ANSWERED) {
			drain_sentences(1);
			answer_done = 1;
		} else if (e->kind == FAST_HANDOFF || e->kind == FAST_UNAVAILABLE) {
			if (e->kind == FAST_HANDOFF) {
				/* something to say at once while ardai works on it */
				speak(en() ? "Let me check." : "Bakıyorum.");
				tm.lane = "fast+ardai";
			} else {
				tm.lane = "ardai";
			}
			last_answer[0] = 0;
			text_split_init(&split, q_lang);
			ask_ardai(e->text);
		}
		break;
	case EV_AUDIO_ERR:
		if (bench || (cf.input[0] && !strncmp(cf.input, "file", 4))) {
			/* a file ran out: stop once what it started is over */
			input_ended = 1;
		} else {
			logf_("audio device failed; exiting (systemd starts ardai-voiced again)");
			quit = 1;
		}
		break;
	}
}

/* ---- control socket ---- */

static void
ctl_line(struct client *c, const char *line)
{
	cJSON *j = cJSON_Parse(line), *o;
	const char *op = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "op")) : NULL;

	if (!op) {
		o = cJSON_CreateObject();
		cJSON_AddStringToObject(o, "type", "error");
		cJSON_AddStringToObject(o, "msg", "bad request");
		client_send(c, o);
		cJSON_Delete(o);
		cJSON_Delete(j);
		return;
	}
	if (!strcmp(op, "status")) {
		o = state_obj("status");
		pthread_mutex_lock(&jmu);
		{
			char l[200];

			snprintf(l, sizeof l, "%s%s", asr_label, asr_loaded ? "" : " (unloaded)");
			cJSON_AddStringToObject(o, "asr", l);
		}
		pthread_mutex_unlock(&jmu);
		cJSON_AddStringToObject(o, "tts", tts_name(tts));
		cJSON_AddStringToObject(o, "wake", ww_on ? "openWakeWord" : asr_wake ? "asr"
										   : "off");
		cJSON_AddStringToObject(o, "input", cf.input[0] ? cf.input : "default");
		cJSON_AddStringToObject(o, "output", cf.output[0] ? cf.output : "default");
		cJSON_AddItemToObject(o, "last", timings());
		cJSON_AddNumberToObject(o, "commands", cmds.n);
		cJSON_AddStringToObject(o, "commands_file", cmds.path);
		cJSON_AddStringToObject(o, "speaker_gate", gate_on ? (owner ? "on" : "on, no profile")
								   : "off");
		cJSON_AddNumberToObject(o, "speaker_threshold", cf.speaker_threshold);
	} else if (!strcmp(op, "mode")) {
		const char *m = cJSON_GetStringValue(cJSON_GetObjectItem(j, "mode"));
		int v = !m ? -1 : !strcmp(m, "wake") ? VMODE_WAKE : !strcmp(m, "command") ? VMODE_COMMAND
			: !strcmp(m, "dictate") ? VMODE_DICTATE : -1;

		if (v < 0) {
			o = cJSON_CreateObject();
			cJSON_AddStringToObject(o, "type", "error");
			cJSON_AddStringToObject(o, "msg", "mode: wake, command or dictate");
		} else {
			if (mode == M_MUTED && v != VMODE_WAKE)
				set_mode(M_IDLE);
			set_vmode(v, 0);
			earcon(v != VMODE_WAKE);
			o = state_obj("ok");
		}
	} else if (!strcmp(op, "do")) {
		/* a command as if it were said (keys, tests): the socket is the owner's own */
		const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "text"));
		char line[CMD_ACT];

		tm.spk = -2;
		if (t && vmode == VMODE_DICTATE) {
			dictate(t, cf.speak_lang);
			o = state_obj("ok");
		} else if (t && cmds_match(&cmds, t, 0, line, sizeof line)) {
			run_command(line, t, cf.speak_lang);
			o = state_obj("ok");
			cJSON_AddStringToObject(o, "action", line);
		} else {
			o = cJSON_CreateObject();
			cJSON_AddStringToObject(o, "type", "error");
			cJSON_AddStringToObject(o, "msg", "no command matches");
		}
	} else if (!strcmp(op, "reload")) {
		struct cmds nc;
		char e2[400];

		if (cmds_load(&nc, cf.commands[0] ? cf.commands : NULL, e2, sizeof e2) < 0) {
			o = cJSON_CreateObject();
			cJSON_AddStringToObject(o, "type", "error");
			cJSON_AddStringToObject(o, "msg", e2);
		} else {
			cmds_free(&cmds);
			cmds = nc;
			gate_setup();
			o = state_obj("ok");
			cJSON_AddNumberToObject(o, "commands", cmds.n);
		}
	} else if (!strcmp(op, "enroll")) {
		char msg[CONF_PATH + 200];
		int rc = enroll(msg, sizeof msg);

		o = state_obj(rc == 0 ? "ok" : "error");
		cJSON_AddStringToObject(o, "msg", msg);
	} else if (!strcmp(op, "listen")) {
		if (mode == M_MUTED)
			set_mode(M_IDLE);
		if (!answer_done || tts_busy || playing)
			stop_all("listen");
		earcon(1);
		atomic_store(&listen_now, 1);
		o = state_obj("ok");
	} else if (!strcmp(op, "stop")) {
		stop_all("asked");
		if (mode != M_MUTED)
			set_mode(M_IDLE);
		o = state_obj("ok");
	} else if (!strcmp(op, "say")) {
		const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "text"));

		if (t && *t) {
			struct text_split sp;
			char s[2048];

			text_split_init(&sp, cf.speak_lang);
			text_split_feed(&sp, t);
			q_lang[0] = 0;
			while (text_split_flush(&sp, s, sizeof s))
				speak(s);
		}
		o = state_obj("ok");
	} else if (!strcmp(op, "mute") || !strcmp(op, "unmute")) {
		if (!strcmp(op, "mute")) {
			stop_all("muted");
			set_mode(M_MUTED);
		} else if (mode == M_MUTED) {
			set_mode(M_IDLE);
		}
		o = state_obj("ok");
	} else if (!strcmp(op, "watch")) {
		c->watch = 1;
		o = state_obj("state");
	} else {
		o = cJSON_CreateObject();
		cJSON_AddStringToObject(o, "type", "error");
		cJSON_AddStringToObject(o, "msg", "unknown op");
	}
	client_send(c, o);
	cJSON_Delete(o);
	cJSON_Delete(j);
}

static void
ctl_read(struct client *c)
{
	ssize_t r = recv(c->fd, c->in + c->len, sizeof c->in - 1 - c->len, MSG_DONTWAIT);
	char *nl;

	if (r <= 0) {
		if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
			close(c->fd);
			c->fd = -1;
		}
		return;
	}
	c->len += (size_t)r;
	c->in[c->len] = 0;
	while (c->fd >= 0 && (nl = strchr(c->in, '\n'))) {
		*nl = 0;
		ctl_line(c, c->in);
		c->len -= (size_t)(nl + 1 - c->in);
		memmove(c->in, nl + 1, c->len + 1);
	}
	if (c->len == sizeof c->in - 1) { /* a line too long: drop it */
		c->len = 0;
		c->in[0] = 0;
	}
}

/* ---- start ---- */

static void
on_signal(int s)
{
	quit = 1;
}

static int
load(char *err, size_t errlen)
{
	char p1[CONF_PATH], p2[CONF_PATH], p3[CONF_PATH];

	conf_model_path(&cf, cf.vad_model, p1, sizeof p1);
	vad = vad_open(p1, err, errlen);
	if (!vad)
		return -1;
	if (cf.wake == WAKE_OWW || cf.wake == WAKE_AUTO) {
		conf_model_path(&cf, cf.oww_melspec, p1, sizeof p1);
		conf_model_path(&cf, cf.oww_embedding, p2, sizeof p2);
		conf_model_path(&cf, cf.wake_model, p3, sizeof p3);
		if (access(p3, R_OK) == 0) {
			ww = oww_open(p1, p2, "cpu", err, errlen);
			if (!ww || oww_add(ww, p3, err, errlen) < 0)
				return -1;
			ww_on = 1;
		} else if (cf.wake == WAKE_OWW) {
			snprintf(err, errlen, "wake=oww, but there is no wake word model at %s", p3);
			return -1;
		}
	}
	asr_wake = !ww_on && (cf.wake == WAKE_AUTO || cf.wake == WAKE_ASR);
	asr = asr_open(&cf, err, errlen);
	if (!asr)
		return -1;
	early_confirm = ww_on && (cf.wake_confirm == CONFIRM_EARLY ||
				  (cf.wake_confirm == CONFIRM_AUTO && asr_on_gpu(asr)));
	tts = tts_open(&cf, err, errlen);
	if (!tts)
		return -1;
	ain = audio_in_open(cf.input, FRAME, err, errlen);
	if (!ain)
		return -1;
	aout = audio_out_open(cf.output, tts_rate(tts), err, errlen);
	if (!aout)
		return -1;
	if (cmds_load(&cmds, cf.commands[0] ? cf.commands : NULL, err, errlen) < 0)
		return -1;
	if (!bench)
		gate_setup();
	return 0;
}

static void
usage(void)
{
	fputs("usage: ardai-voiced [-c FILE] [--echo] [--bench IN.wav [--out OUT.wav]]\n"
	      "  -c FILE      settings (default ~/.config/phyos/ardai-voice/voice.conf)\n"
	      "  --echo       answer with what was heard (no ardaid): tests speech in and out\n"
	      "  --bench WAV  one spoken question from a 16 kHz WAV, then print the timings\n"
	      "  --out WAV    with --bench: write the answer audio here (default: no sound)\n",
	      stderr);
}

int
main(int argc, char **argv)
{
	static const struct option lo[] = {{"echo", no_argument, NULL, 'e'},
					   {"bench", required_argument, NULL, 'b'},
					   {"out", required_argument, NULL, 'o'},
					   {"help", no_argument, NULL, 'h'},
					   {NULL, 0, NULL, 0}};
	const char *conf_path = NULL, *bench_in = NULL, *bench_out = NULL;
	pthread_t th_proc, th_asr, th_tts, th_play, th_fast;
	char err[600];
	int o;

	while ((o = getopt_long(argc, argv, "c:h", lo, NULL)) != -1) {
		switch (o) {
		case 'c':
			conf_path = optarg;
			break;
		case 'e':
			no_ardai = 1;
			break;
		case 'b':
			bench = 1;
			bench_in = optarg;
			break;
		case 'o':
			bench_out = optarg;
			break;
		default:
			usage();
			return o == 'h' ? 0 : 2;
		}
	}
	conf_defaults(&cf);
	if (conf_load(&cf, conf_path, err, sizeof err) < 0) {
		logf_("%s", err);
		return 1;
	}
	if (bench) {
		snprintf(cf.input, sizeof cf.input, "file+rt:%s", bench_in);
		snprintf(cf.output, sizeof cf.output, "%s%s", bench_out ? "file:" : "null",
			 bench_out ? bench_out : "");
		cf.followup = 0;
		cf.earcon = 0;
	}
	for (int i = 0; i < MAX_CLIENTS; i++)
		clients[i].fd = -1;
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);
	if (load(err, sizeof err) < 0) {
		logf_("%s", err);
		return 1;
	}
	snprintf(asr_label, sizeof asr_label, "%s", asr_name(asr));
	/* Whisper hears every segment when it is the wake word: then it stays loaded */
	asr_idle_ms = asr_wake ? 0 : (long long)cf.asr_unload_after * 60000;
	asr_used = now_ms();
	logf_("ready: wake %s, %s, %s", ww_on ? "openWakeWord" : asr_wake ? "by speech" : "off",
	      asr_name(asr), tts_name(tts));
	evfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (fifo_init(&play, (size_t)tts_rate(tts) * 120) < 0 || evfd < 0) {
		logf_("out of memory");
		return 1;
	}
	vmode = !bench && cf.start_mode ? VMODE_COMMAND : VMODE_WAKE;
	tm.spk = -2;
	last_cmd_ms = now_ms();
	if (bench)
		atomic_store(&listen_now, 1); /* the file holds the question, no wake word needed */
	else
		ctl_fd = ctl_open();
	fl = no_ardai ? NULL : fast_open(&cf);
	pthread_create(&th_fast, NULL, fast_main, NULL);
	pthread_create(&th_asr, NULL, asr_main, NULL);
	pthread_create(&th_tts, NULL, tts_main, NULL);
	pthread_create(&th_play, NULL, player_main, NULL);
	pthread_create(&th_proc, NULL, proc_main, NULL);

	while (!quit) {
		struct pollfd pf[3 + MAX_CLIENTS];
		int np = 0, cidx[MAX_CLIENTS], nc = 0;
		struct ev *e;
		uint64_t v;

		pf[np++] = (struct pollfd){.fd = evfd, .events = POLLIN};
		if (ctl_fd >= 0)
			pf[np++] = (struct pollfd){.fd = ctl_fd, .events = POLLIN};
		if (ac)
			pf[np++] = (struct pollfd){.fd = ardaic_fd(ac), .events = POLLIN};
		if (factor_fd(&fx) >= 0)
			pf[np++] = (struct pollfd){.fd = factor_fd(&fx), .events = POLLIN};
		for (int i = 0; i < MAX_CLIENTS; i++)
			if (clients[i].fd >= 0) {
				cidx[nc++] = i;
				pf[np++] = (struct pollfd){.fd = clients[i].fd, .events = POLLIN};
			}
		if (poll(pf, (nfds_t)np, 100) < 0 && errno != EINTR)
			break;
		if (read(evfd, &v, sizeof v) < 0) {
			/* nothing posted */
		}
		while ((e = take_ev())) {
			handle(e);
			ev_free(e);
		}
		for (int i = 1; i < np; i++) {
			if (!pf[i].revents)
				continue;
			if (pf[i].fd == ctl_fd) {
				int fd = accept4(ctl_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
				int slot = -1;

				for (int k = 0; k < MAX_CLIENTS && slot < 0 && fd >= 0; k++)
					if (clients[k].fd < 0)
						slot = k;
				if (fd >= 0 && (slot < 0 || !same_user(fd))) {
					close(fd);
				} else if (fd >= 0) {
					memset(&clients[slot], 0, sizeof clients[slot]);
					clients[slot].fd = fd;
				}
			} else if (pf[i].fd == factor_fd(&fx)) {
				if (vap.id && vap.stage == 3)
					approval_factor_poll(0);
				else
					factor_stop(&fx);
			} else if (ac && pf[i].fd == ardaic_fd(ac)) {
				struct ardaic *cur = ac;
				int rc;

				ac_reading = cur;
				rc = ardaic_read(cur, on_ardai, NULL);
				ac_reading = NULL;
				if (rc < 0 && ac == cur) {
					/* ardaid closed: what was streamed is all there is */
					drain_sentences(1);
					answer_done = 1;
					end_question();
				}
				if (ac_closing) {
					ardaic_close(ac_closing);
					ac_closing = NULL;
				}
			} else {
				for (int k = 0; k < nc; k++)
					if (clients[cidx[k]].fd == pf[i].fd)
						ctl_read(&clients[cidx[k]]);
			}
		}
		if (vap.id && vap.stage == 3 && now_ms() > factor_deadline) {
			logf_("approval %ld: approve_factor took longer than %d s", vap.id,
			      cf.approve_factor_timeout);
			approval_factor_poll(1);
		}
		/* an approval was read out: listen for its answer without the name */
		if (vap.id && vap.quiet && !tts_busy && !playing && !fifo_len(&play)) {
			vap.quiet = 0;
			approve_until = now_ms() + (long long)cf.approve_listen * 1000;
			set_mode(M_IDLE);
		}
		if (vap.id && vap.stage != 3 && !vap.quiet && approve_until &&
		    now_ms() > approve_until) {
			logf_("approval %ld: no answer by voice, it stays on the screen", vap.id);
			approval_done(en() ? "The approval stays on the screen."
					   : "Onay ekranda bekliyor.");
		}
		/* the answer is over when ardaid is done and everything has been heard */
		if (answer_done && (mode == M_THINK || mode == M_SPEAK) && !tts_busy && !playing &&
		    !fifo_len(&play) && last_heard[0] && !ac) {
			answer_finished();
		}
		/* command or dictation mode with nothing said for command_idle minutes: sleep */
		if (vmode != VMODE_WAKE && cf.command_idle && mode == M_IDLE &&
		    now_ms() - last_cmd_ms > (long long)cf.command_idle * 60000) {
			set_vmode(VMODE_WAKE, 0);
			earcon(0);
		}
		if (input_ended && mode == M_IDLE && !tts_busy && !playing && !fifo_len(&play)) {
			int jobs;

			pthread_mutex_lock(&jmu);
			jobs = jhead != NULL || asr_running;
			pthread_mutex_unlock(&jmu);
			if (!jobs)
				quit = 1;
		}
	}
	quit = 1;
	fifo_close(&play);
	pthread_mutex_lock(&jmu);
	pthread_cond_broadcast(&jcv);
	pthread_mutex_unlock(&jmu);
	pthread_mutex_lock(&tmu);
	pthread_cond_broadcast(&tcv);
	pthread_mutex_unlock(&tmu);
	pthread_mutex_lock(&fmu);
	pthread_cond_broadcast(&fcv);
	pthread_mutex_unlock(&fmu);
	pthread_join(th_fast, NULL);
	pthread_join(th_asr, NULL);
	pthread_join(th_tts, NULL);
	pthread_join(th_play, NULL);
	audio_out_close(aout); /* a file: its header gets the final size */
	/* the proc thread may sit in a blocking read of the microphone; it ends with the process */
	if (ctl_fd >= 0)
		unlink(sock_path);
	return 0;
}
