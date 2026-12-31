#!/bin/sh
# Tests that need the models: train.py and the C stream must score alike, then the
# spoken end-to-end test (tests/test_e2e.sh, which needs VOICE_TEST_WAV).
# VOICE_MODELS defaults to /data/models/voice; anything missing is skipped, not failed.
set -u
M=${VOICE_MODELS:-/data/models/voice}
fail=0

python3 -I tests/oww_parity.py "$M" tests/bin/oww_score
rc=$?
if [ $rc -ne 0 ] && [ $rc -ne 77 ]; then
	echo "tests/oww_parity.py: FAIL"
	fail=1
fi
VOICE_MODELS=$M sh tests/test_e2e.sh || fail=1
exit $fail
