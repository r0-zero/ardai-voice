PREFIX ?= /usr
CC ?= cc
CFLAGS ?= -O2 -g
XCFLAGS = -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -pthread

# sherpa-onnx (C API) and the ONNX Runtime it ships: SHERPA=/prefix with include/ and lib/
# (the README puts it in /data/opt/sherpa_onnx)
SHERPA ?= $(firstword $(foreach d,/data/opt/sherpa_onnx /usr/local /usr,$(if $(wildcard \
	$(d)/include/sherpa-onnx/c-api/c-api.h),$(d))) /usr/local)
# ONNX Runtime headers (onnxruntime_c_api.h); the library is the one sherpa-onnx uses
ORT_INC ?= $(firstword $(foreach d,$(SHERPA)/include/onnxruntime $(SHERPA)/include \
	$(wildcard /data/opt/onnxruntime-linux-x64-*/include) \
	/usr/include/onnxruntime /usr/local/include/onnxruntime,$(if $(wildcard \
	$(d)/onnxruntime_c_api.h),$(d))))
# whisper.cpp (optional, the fast GPU path): WHISPER=/prefix with include/whisper.h, lib/
WHISPER ?= $(firstword $(foreach d,/data/opt/whisper.cpp /usr/local /usr,$(if $(wildcard \
	$(d)/include/whisper.h),$(d))))

HAVE_ESPEAK := $(shell pkg-config --exists espeak-ng && echo 1)
HAVE_WHISPER := $(if $(WHISPER),$(shell test -r $(WHISPER)/include/whisper.h && echo 1))

DEFS = -DHAVE_SHERPA $(if $(HAVE_ESPEAK),-DHAVE_ESPEAK) $(if $(HAVE_WHISPER),-DHAVE_WHISPER)
INC = -Isrc -I$(SHERPA)/include -I$(ORT_INC) $(if $(HAVE_WHISPER),-I$(WHISPER)/include) \
      $(shell pkg-config --cflags libcjson libpulse-simple libcurl)
comma := ,
RPATH = -Wl$(comma)--disable-new-dtags -Wl$(comma)-rpath$(comma)$(SHERPA)/lib \
	$(if $(HAVE_WHISPER),-Wl$(comma)-rpath$(comma)$(WHISPER)/lib)
LIBS = -L$(SHERPA)/lib -lsherpa-onnx-c-api -lonnxruntime \
       $(if $(HAVE_WHISPER),-L$(WHISPER)/lib -lwhisper -lggml -lggml-base) \
       $(if $(HAVE_ESPEAK),$(shell pkg-config --libs espeak-ng)) \
       $(shell pkg-config --libs libcjson libpulse-simple libcurl) -lm -ldl -pthread $(RPATH) $(LDFLAGS)

CORE = src/fast.o src/conf.o src/wav.o src/audio.o src/ort.o src/vad.o src/oww.o src/turn.o \
       src/text.o src/asr.o src/tts.o src/fifo.o src/ardaic.o src/cmd.o src/act.o src/xin.o \
       src/spk.o src/vapprove.o src/factor.o

TESTS = $(patsubst tests/%.c,tests/bin/%,$(wildcard tests/test_*.c))

all: ardai-voiced ardai-voice
	@echo "whisper.cpp: $(if $(HAVE_WHISPER),$(WHISPER),not found (WHISPER=/prefix), sherpa-onnx Whisper only)"
	@echo "espeak-ng:   $(if $(HAVE_ESPEAK),yes,no (tts=piper needs it))"

ardai-voiced: $(CORE) src/voiced.o
	$(CC) -o $@ $^ $(LIBS)

ardai-voice: src/cli.o src/conf.o src/wav.o src/audio.o src/ardaic.o src/vad.o src/ort.o \
	     src/turn.o
	$(CC) -o $@ $^ $(LIBS)

src/%.o: src/%.c src/*.h
	$(CC) $(CFLAGS) $(XCFLAGS) $(DEFS) $(INC) -c -o $@ $<

tests/bin/%: tests/%.c $(CORE) tests/t.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) $(DEFS) $(INC) -Itests -o $@ $< $(CORE) $(LIBS)

tests/bin/oww_score: tests/oww_score.c $(CORE)
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) $(DEFS) $(INC) -Itests -o $@ $< $(CORE) $(LIBS)

# XTEST against a private Xvfb (tests/test_xin.sh); libX11 only for the check itself
tests/bin/xin_check: tests/xin_check.c src/xin.c src/xin.h tests/t.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -Itests -o $@ tests/xin_check.c src/xin.c -lX11 -ldl

test: $(TESTS) tests/bin/oww_score tests/bin/xin_check ardai-voiced
	@set -e; for t in $(TESTS); do $$t; done
	@sh tests/test_xin.sh
	@sh tests/test_models.sh
	@echo "all tests passed"

install: all
	install -Dm755 ardai-voiced $(DESTDIR)$(PREFIX)/bin/ardai-voiced
	install -Dm755 ardai-voice $(DESTDIR)$(PREFIX)/bin/ardai-voice
	install -Dm644 systemd/ardai-voice.service $(DESTDIR)$(PREFIX)/lib/systemd/user/ardai-voice.service

# no root needed: ~/.local/bin
install-scripts:
	install -Dm755 scripts/ardai-voice-models $(HOME)/.local/bin/ardai-voice-models
	install -Dm755 scripts/ardai-voice-train $(HOME)/.local/bin/ardai-voice-train
	install -Dm644 tools/wakeword/train.py $(HOME)/.local/share/ardai-voice/train.py

clean:
	rm -f src/*.o ardai-voiced ardai-voice
	rm -rf tests/bin

.PHONY: all test install install-scripts clean
