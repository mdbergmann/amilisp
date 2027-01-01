#!/bin/sh
# The verdict on a host-cold-test run (Makefile): exit 0 only when amilisp
# ended cleanly and the suite reported checks of which none failed.
#
# Usage: sh scripts/cold-test-verdict.sh LOG EXIT-CODE [TIMEOUT-SECONDS]
# Pinned by tests/test_cold_verdict.sh.

LOG="$1"
rc="$2"

fail() {
    echo "=== FAIL: host-cold-test: $1 (see $LOG) ==="
    exit 1
}

[ -f "$LOG" ] || fail "no log"

if [ "$rc" -eq 124 ]; then
    tail -30 "$LOG"
    fail "timed out after ${3:-?}s"
fi
if grep -q "FATAL Signal" "$LOG"; then
    grep -B2 -A1 "FATAL Signal" "$LOG" | head -20
    fail "amilisp crashed during the cold load"
fi
if [ "$rc" -ne 0 ]; then
    tail -30 "$LOG"
    fail "amilisp exited with $rc"
fi

# FiveAM's tally: "Did N checks." and then the Pass/Skip/Fail lines, once per
# RUN!.  Every tally counts, so a failure in an earlier one is not hidden.
sum() { grep -oE "$1" "$LOG" | grep -oE '[0-9]+' | awk '{ n += $1 } END { print n + 0 }'; }
checks=$(sum 'Did [0-9]+ checks?')
pass=$(sum 'Pass: [0-9]+')
skip=$(sum 'Skip: [0-9]+')
failed=$(sum 'Fail: [0-9]+')

if [ "$checks" -eq 0 ]; then
    tail -30 "$LOG"
    fail "the test suite reported no checks"
fi
if [ "$failed" -ne 0 ]; then
    sed -n '/Failure Details:/,$p' "$LOG" | head -60
    fail "$failed of $checks checks failed"
fi
# A tally whose Fail line is missing or garbled must not read as zero failures.
if [ $((pass + skip)) -ne "$checks" ]; then
    tail -30 "$LOG"
    fail "the tally does not add up: $checks checks, $pass passed, $skip skipped"
fi
echo "=== host-cold-test: PASS ($checks checks, $pass passed, $skip skipped, 0 failed) ==="
