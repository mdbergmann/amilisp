#!/bin/sh
# Integer arithmetic around 2^30, 2^32, 2^62 and 2^64 (tests/amiga/int-edges.lisp,
# the file the Amiga suite runs too): one set of results for both object
# layouts (specs/obj64.md).  Under AMILISP_GC_STRESS=1 in `make test-gc-stress`.
#
# Usage: sh tests/test_int_edges.sh <path-to-amilisp>

AMILISP="${1:-build/host/amilisp}"

passed=0; failed=0
run() {   # description, further options
    desc="$1"; shift
    out=$("$AMILISP" "$@" --no-userinit --non-interactive --heap 24M \
          --load tests/amiga/int-edges.lisp \
          --eval '(format t "~&IE ~S~%" (int-edges:ie-run))' </dev/null 2>&1)
    if printf '%s\n' "$out" | grep -q '^IE NIL$'; then
        echo "  ok  every operator matches, $desc"; passed=$((passed + 1))
    else
        echo "  FAIL  $desc (operator got expected):"
        printf '%s\n' "$out" | tail -20
        failed=$((failed + 1))
    fi
}
run "interpreted" --no-jit
# Every function native at definition, where the build has a JIT.
AMILISP_JIT_HOT=0; export AMILISP_JIT_HOT
run "native"

echo "$passed passed, $failed failed, $((passed + failed)) total"
[ "$failed" -eq 0 ]
