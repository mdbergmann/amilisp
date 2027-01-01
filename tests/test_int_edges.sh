#!/bin/sh
# Integer arithmetic around 2^30, 2^32, 2^62 and 2^64 (tests/amiga/int-edges.lisp,
# the file the Amiga suite runs too): one set of results for both object
# layouts (specs/obj64.md).  Under AMILISP_GC_STRESS=1 in `make test-gc-stress`.
#
# Usage: sh tests/test_int_edges.sh <path-to-amilisp>

AMILISP="${1:-build/host/amilisp}"

out=$("$AMILISP" --no-userinit --non-interactive --heap 24M \
      --load tests/amiga/int-edges.lisp \
      --eval '(format t "~&IE ~S~%" (int-edges:ie-run))' </dev/null 2>&1)

if printf '%s\n' "$out" | grep -q '^IE NIL$'; then
    echo "  ok  every operator matches"
    echo "1 passed, 0 failed, 1 total"
    exit 0
fi
echo "  FAIL  (operator got expected):"
printf '%s\n' "$out" | tail -20
echo "0 passed, 1 failed, 1 total"
exit 1
