#!/bin/sh
# scripts/cold-test-verdict.sh decides whether `make host-cold-test` passes.
# It used to print the failure count and pass anyway.
#
# Run: sh tests/test_cold_verdict.sh

HERE="$(cd "$(dirname "$0")" && pwd)"
VERDICT="$HERE/../scripts/cold-test-verdict.sh"
LOG="${TMPDIR:-/tmp}/amilisp-verdict-$$.log"
trap 'rm -f "$LOG"' EXIT
passed=0
failed=0

check() {   # DESC WANTED-STATUS PATTERN RC   (log in $LOG)
    out=$(sh "$VERDICT" "$LOG" "$4" 1800 2>&1); st=$?
    if [ "$st" -eq "$2" ] && printf '%s\n' "$out" | grep -q "$3"; then
        echo "  ok  $1"; passed=$((passed + 1))
    else
        echo "  FAIL  $1 (status $st)"; failed=$((failed + 1))
        printf '%s\n' "$out" | sed 's/^/      | /'
    fi
}

tally() { printf ' Did %s checks.\n    Pass: %s (99%%)\n    Skip: %s ( 0%%)\n    Fail: %s ( 0%%)\n' "$@"; }

tally 720 720 0 0 > "$LOG"
check "all passed" 0 "PASS (720 checks" 0
tally 720 718 2 0 > "$LOG"
check "skips are no failures" 0 "2 skipped" 0
{ tally 720 719 0 1; printf ' Failure Details:\n FOO []: bad\n'; } > "$LOG"
check "one failed check" 1 "FOO \[\]: bad" 0
tally 720 719 0 1 > "$LOG"
check "the count is reported" 1 "1 of 720 checks failed" 0
{ tally 10 9 0 1; tally 720 720 0 0; } > "$LOG"
check "failure in an earlier tally" 1 "1 of 730" 0
printf ' Did 720 checks.\n' > "$LOG"
check "tally cut short" 1 "does not add up" 0
echo "nothing" > "$LOG"
check "no tally" 1 "no checks" 0
tally 0 0 0 0 > "$LOG"
check "zero checks" 1 "no checks" 0
tally 720 720 0 0 > "$LOG"
check "bad exit code" 1 "exited with 3" 3
tally 720 720 0 0 > "$LOG"
check "timeout" 1 "timed out after 1800s" 124
{ echo "FATAL Signal 11"; tally 720 720 0 0; } > "$LOG"
check "crash" 1 "crashed" 0

echo ""
echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ] && [ "$passed" -eq 11 ]
