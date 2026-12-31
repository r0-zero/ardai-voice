#!/bin/sh
# Spoken question in, spoken answer out, against fake ardaid and llama-server sockets.
# Needs the models (VOICE_MODELS=folder with silero_vad.onnx, sherpa-onnx-whisper-tiny,
# the Supertonic folder; VOICE_TEST_ASR names another sherpa Whisper folder) and a 16 kHz
# question WAV (VOICE_TEST_WAV, English, no name).
# Skips without them.
set -u
M=${VOICE_MODELS:-}
W=${VOICE_TEST_WAV:-}
if [ -z "$M" ] || [ ! -r "$M/silero_vad.onnx" ] || [ -z "$W" ] || [ ! -r "$W" ]; then
	echo "tests/test_e2e.sh: skipped (VOICE_MODELS, VOICE_TEST_WAV)"
	exit 0
fi
T=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$T"' EXIT
fail=0
port=$((20000 + $$ % 20000))
cat > "$T/voice.conf" <<CONF
models=$M
data=$T/data
asr=sherpa
sherpa_asr=${VOICE_TEST_ASR:-sherpa-onnx-whisper-tiny}
language=en
wake=off
tts_threads=4
ardai_socket=$T/ardai.sock
fast_url=http://127.0.0.1:$port
CONF

run() { # run NAME ARDAI_MODE LLM_MODE EXPECT_LANE
	rm -f "$T/ardai.log" "$T/llm.log" "$T/out.json"
	python3 -I tests/fake-ardaid.py "$T/ardai.sock" "$T/ardai.log" "$2" &
	ap=$!
	python3 -I tests/fake-llm.py "$port" "$3" "$T/llm.log" &
	lp=$!
	sleep 0.5
	XDG_RUNTIME_DIR=$T timeout 120 ./ardai-voiced -c "$T/voice.conf" --bench "$W" \
		--out "$T/$1.wav" > "$T/out.json" 2> "$T/err.log"
	kill $ap $lp 2>/dev/null
	wait $ap $lp 2>/dev/null
	lane=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1])).get("lane",""))' "$T/out.json" 2>/dev/null)
	if [ "$lane" != "$4" ]; then
		echo "  FAIL $1: lane '$lane', wanted '$4'"; cat "$T/err.log"; fail=1; return
	fi
	if [ "$(python3 -I -c 'import wave,sys; w=wave.open(sys.argv[1]); print(w.getnframes() > w.getframerate())' "$T/$1.wav")" != True ]; then
		echo "  FAIL $1: less than a second of answer audio"; fail=1
	fi
	echo "  ok $1 ($(cat "$T/out.json"))"
}

run fast answer answer fast
grep -q '"op":"ask"' "$T/ardai.log" 2>/dev/null && { echo "  FAIL fast: ardaid was asked"; fail=1; }
run handoff answer handoff fast+ardai
grep -q 'Voice: this question was spoken' "$T/ardai.log" || { echo "  FAIL handoff: no voice note"; fail=1; }
run unloaded answer unloaded ardai
run busy busy unloaded ardai
[ "$(grep -c '"op":"ask"' "$T/ardai.log")" = 2 ] && grep -q '"conv":0' "$T/ardai.log" ||
	{ echo "  FAIL busy: no retry next to the busy conversation"; fail=1; }
run approval approval unloaded ardai
grep -q '"op":"approve"' "$T/ardai.log" && { echo "  FAIL approval: approved by voice"; fail=1; }

[ $fail = 0 ] && echo "tests/test_e2e.sh: ok" || { echo "tests/test_e2e.sh: FAIL"; exit 1; }
