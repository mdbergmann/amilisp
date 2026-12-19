#!/bin/sh
# Snapshot build versions: `make ... SNAPSHOT=<n>` makes a binary that
# reports "<major.minor.patch>+<n>" (n = commits since the release bump;
# scripts/make-binary-release.sh --snapshot counts them).
# Run: sh tests/test_version_snapshot.sh   (no amilisp binary, no m68k
# toolchain: one tiny host compile, make dry runs, and the stamp target)
#
# The contract (src/core/types.h CL_VERSION_STRING_BUILD, the makefiles):
#   - CL_VERSION_SNAPSHOT=<n> appends "+<n>" to the full version; without
#     it the build version IS the release version
#   - the define reaches types.o and no other object, in every makefile
#   - the value an object dir was built with is kept in
#     version-snapshot.stamp, rewritten only when SNAPSHOT changes -- so a
#     changed or dropped SNAPSHOT recompiles types.o, and an unchanged one
#     rebuilds nothing

passed=0
failed=0

check() {
    desc="$1"
    ok="$2"
    if [ "$ok" = "yes" ]; then
        echo "  ok  $desc"
        passed=$((passed + 1))
    else
        echo "  FAIL  $desc"
        failed=$((failed + 1))
    fi
}

TMP="${TMPDIR:-/tmp}/amilisp-version-snapshot.$$"
mkdir -p "$TMP" || exit 1
trap 'rm -rf "$TMP"' EXIT

ver_field() { sed -n "s/^#define CL_VERSION_$1 \([0-9][0-9]*\)$/\1/p" src/core/types.h; }
FULL="$(ver_field MAJOR).$(ver_field MINOR).$(ver_field PATCH)"

# --- the macro ------------------------------------------------------------
cat > "$TMP/v.c" <<'EOF'
#include <stdio.h>
#include "core/types.h"
int main(void) { puts(CL_VERSION_STRING_BUILD); return 0; }
EOF
CCX="${CC_HOST:-cc}"
build_version() {
    # shellcheck disable=SC2086
    "$CCX" -std=c99 -D_GNU_SOURCE $1 -Isrc -o "$TMP/v.exe" "$TMP/v.c" 2>"$TMP/cc.log" \
        && "$TMP/v.exe" | tr -d '\r'
}
check "no CL_VERSION_SNAPSHOT: the build version is $FULL" \
    "$([ "$(build_version "")" = "$FULL" ] && echo yes)"
check "CL_VERSION_SNAPSHOT=7: $FULL+7" \
    "$([ "$(build_version "-DCL_VERSION_SNAPSHOT=7")" = "$FULL+7" ] && echo yes)"
check "CL_VERSION_SNAPSHOT=123: $FULL+123 (no fixed width)" \
    "$([ "$(build_version "-DCL_VERSION_SNAPSHOT=123")" = "$FULL+123" ] && echo yes)"

# --- the define goes to types.o alone ---------------------------------------
dryrun() {
    # $1 = makefile, $2 = target, $3 = extra variables.  See
    # test_cross_wide_knob.sh for why MAKEFLAGS and the knobs are cleared.
    # shellcheck disable=SC2086
    env -u MAKEFLAGS -u MFLAGS -u GC -u FPU -u WIDE -u SNAPSHOT \
        make -f "$1" -nB "$2" $3 2>/dev/null
}
for mf in "Makefile host" "Makefile.cross amiga" "Makefile.mos morphos"; do
    # shellcheck disable=SC2086
    set -- $mf
    out=$(dryrun "$1" "$2" "")
    check "$1: no SNAPSHOT, no -DCL_VERSION_SNAPSHOT anywhere" \
        "$(echo "$out" | grep -q 'DCL_VERSION_SNAPSHOT' || echo yes)"
    check "$1: the dry run compiles types.c" \
        "$(echo "$out" | grep -q 'core/types\.c' && echo yes)"
    out=$(dryrun "$1" "$2" "SNAPSHOT=7")
    check "$1 SNAPSHOT=7: types.c is compiled with -DCL_VERSION_SNAPSHOT=7" \
        "$(echo "$out" | grep 'core/types\.c' | grep -q -e '-DCL_VERSION_SNAPSHOT=7' && echo yes)"
    check "$1 SNAPSHOT=7: and nothing else is" \
        "$([ "$(echo "$out" | grep -c 'DCL_VERSION_SNAPSHOT')" = 1 ] && echo yes)"
done

# --- the stamp ------------------------------------------------------------
stamp() {
    # $1 = makefile, $2 = SNAPSHOT value ("" for none)
    env -u MAKEFLAGS -u MFLAGS -u SNAPSHOT \
        make -f "$1" BUILDDIR="$TMP/obj" SNAPSHOT="$2" \
        "$TMP/obj/version-snapshot.stamp" >/dev/null 2>&1
}
for mf in Makefile Makefile.cross Makefile.mos; do
    rm -rf "$TMP/obj"
    stamp "$mf" 4
    check "$mf: the stamp records SNAPSHOT=4" \
        "$([ "$(cat "$TMP/obj/version-snapshot.stamp" 2>/dev/null)" = "4" ] && echo yes)"
    # Backdate it: an unchanged value must leave the file (and so types.o)
    # alone, a changed one must rewrite it.
    touch -t 200001010000 "$TMP/obj/version-snapshot.stamp"
    : > "$TMP/marker"; touch -t 200101010000 "$TMP/marker"
    stamp "$mf" 4
    check "$mf: the same SNAPSHOT leaves the stamp untouched" \
        "$([ "$TMP/marker" -nt "$TMP/obj/version-snapshot.stamp" ] && echo yes)"
    stamp "$mf" 5
    check "$mf: another SNAPSHOT rewrites it" \
        "$([ "$(cat "$TMP/obj/version-snapshot.stamp")" = "5" ] && [ "$TMP/obj/version-snapshot.stamp" -nt "$TMP/marker" ] && echo yes)"
    stamp "$mf" ""
    check "$mf: dropping SNAPSHOT rewrites it empty (back to a release-numbered build)" \
        "$([ -z "$(cat "$TMP/obj/version-snapshot.stamp")" ] && echo yes)"
done

echo "test_version_snapshot: $passed passed, $failed failed"
[ "$failed" -eq 0 ]
