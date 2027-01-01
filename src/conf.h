#pragma once

#include <stddef.h>

/*
 * ~/.config/phyos/ardai-voice/voice.conf: key=value lines, # starts a comment line.
 * Every key is optional; see voice.conf.example. Relative model paths are under models=.
 */

#define CONF_PATH 512
#define CONF_TEXT 1024
#define CONF_MAX_WORDS 16

enum wake_mode {
	WAKE_AUTO, /* the trained classifier if wake_model= exists, else asr */
	WAKE_OWW,  /* openWakeWord classifier, then (wake_confirm) Whisper checks the name */
	WAKE_ASR,  /* no classifier: short speech that starts with the wake word, heard by ASR */
	WAKE_OFF,  /* only push to talk (ardai-voice listen) */
};

enum wake_confirm {
	CONFIRM_OFF,   /* the classifier alone decides */
	CONFIRM_LATE,  /* Whisper must find the name in the whole question */
	CONFIRM_EARLY, /* Whisper checks the name the moment the classifier fires, before ardai
			  beeps or stops talking: a false wake is not heard at all (needs a GPU) */
	CONFIRM_AUTO,  /* early when Whisper runs on the GPU, else late */
};

enum asr_engine {
	ASR_AUTO,       /* whisper.cpp when built in and whisper_model= exists, else sherpa */
	ASR_WHISPERCPP, /* whisper.cpp (GPU through CUDA when it was built with it) */
	ASR_SHERPA,     /* a sherpa-onnx offline model: Whisper ONNX, ... */
};

enum tts_engine {
	TTS_SUPERTONIC, /* sherpa-onnx Supertonic 3 (Turkish and English in one model) */
	TTS_PIPER,      /* sherpa-onnx VITS/Piper voice per language (needs espeak-ng) */
	TTS_COMMAND,    /* an outside program: text in, 16-bit PCM out (see README) */
	TTS_NONE,       /* answers are not spoken (only shown) */
};

enum gate_mode {
	GATE_AUTO, /* on when the owner's profile exists (ardai-voice enroll) */
	GATE_ON,   /* always: with no profile nothing passes */
	GATE_OFF,
};

enum barge_mode {
	BARGE_WAKE, /* while ardai speaks, the wake word (or "dur") stops it */
	BARGE_VAD,  /* any speech stops it: only with headphones or echo cancellation */
	BARGE_OFF,
};

struct conf {
	/* audio */
	char input[CONF_PATH];   /* source; "" default; file:PATH for tests */
	char output[CONF_PATH];  /* sink */
	char models[CONF_PATH];  /* model folder, default /data/models/voice */
	char data[CONF_PATH];    /* recordings, logs: default /data/ardai/voice */

	/* voice activity and turns */
	char vad_model[CONF_PATH];
	float vad_on, vad_off;
	int end_silence;  /* ms */
	int max_turn;     /* ms */
	int listen_wait;  /* ms after the wake word before giving up */
	int followup;     /* ms after an answer during which a new question needs no wake word */

	/* wake word */
	int wake;                        /* enum wake_mode */
	char wake_model[CONF_PATH];      /* trained classifier (.onnx) */
	char oww_melspec[CONF_PATH];
	char oww_embedding[CONF_PATH];
	float wake_threshold;
	float wake_threshold_speaking;   /* stricter while ardai talks (speaker echo) */
	int wake_confirm;                /* enum wake_confirm */
	int keep_wake_clips;             /* 1: save heard and false wakes under data= (retraining) */
	char wake_words[CONF_MAX_WORDS][64]; /* spellings ASR may give for the name */
	int nwake_words;
	char stop_words[CONF_MAX_WORDS][64]; /* say "ardai dur": stops speaking */
	int nstop_words;

	/* speech recognition */
	int asr;                         /* enum asr_engine */
	char whisper_model[CONF_PATH];   /* ggml file for whisper.cpp */
	int whisper_gpu;
	char sherpa_asr[CONF_PATH];      /* folder of a sherpa-onnx Whisper model */
	char asr_provider[16];           /* sherpa: cpu | cuda */
	char language[8];                /* tr, en, auto */
	char asr_prompt[CONF_TEXT];      /* words ASR should know: names, programs */
	int asr_threads;
	int asr_unload_after; /* minutes idle before Whisper leaves the GPU (wake model only), 0: never */

	/* speech synthesis */
	int tts;                         /* enum tts_engine */
	char tts_model[CONF_PATH];       /* Supertonic folder */
	char tts_voice_tr[CONF_PATH];    /* piper: Turkish voice folder */
	char tts_voice_en[CONF_PATH];    /* piper: English voice folder */
	char tts_provider[16];
	int tts_sid;                     /* Supertonic voice (speaker id) */
	float tts_speed;
	int tts_steps;                   /* Supertonic denoising steps (quality vs. speed) */
	int tts_threads;
	char tts_command[CONF_TEXT];

	/* fast lane: short answers straight from the local model (fast.h) */
	int fast;                 /* 1: use it while the model is loaded */
	char fast_url[CONF_PATH]; /* ardai-llm's llama-server */
	char fast_model[128];     /* "" = the model that is loaded */
	int fast_max_tokens;

	/* ardai */
	char ardai_socket[CONF_PATH];
	int new_conversation; /* 1: each spoken question after a pause starts a new one */
	int barge;            /* enum barge_mode */
	int earcon;           /* short sounds when ardai starts and stops listening */
	int max_spoken;       /* chars of an answer read aloud; the rest is shown */
	char speak_lang[8];   /* answer language when it cannot tell: tr */

	/* hands-free: commands, dictation (cmd.h, act.h) */
	char commands[CONF_PATH]; /* commands.conf; "" the default file */
	int start_mode;           /* enum vmode: wake (default) or command */
	int command_idle;         /* minutes without a command before command mode sleeps; 0 never */
	int command_earcon;       /* a short tick after each command */

	/* speaker gate (spk.h) */
	int speaker_gate;                /* enum gate_mode */
	char speaker_model[CONF_PATH];
	char speaker_profile[CONF_PATH]; /* "" DATA/speaker/owner.emb */
	char speaker_provider[16];
	float speaker_threshold;         /* cosine for questions, commands and dictation */

	/* approvals by voice (vapprove.h) */
	int voice_approve;               /* 1 auto: when the speaker gate has a profile; 0 off */
	float speaker_threshold_approve; /* the stricter cosine an approval needs */
	int approve_listen;              /* s to answer an approval after it was read out */
	/* one more check after "onayla N" (factor.h): a command, "" none */
	char approve_factor[CONF_TEXT];
	int approve_factor_unavailable;  /* when it cannot check (exit 2): 0 voice goes on, 1 deny */
	int approve_factor_timeout;      /* s */
};

void conf_defaults(struct conf *c);
/* path NULL: the default file. A missing file is fine. 0 / -1 (err set, which line) */
int conf_load(struct conf *c, const char *path, char *err, size_t errlen);
/* the default config file path */
const char *conf_file(void);
/* path under models= unless absolute: into out */
void conf_model_path(const struct conf *c, const char *name, char *out, size_t n);
