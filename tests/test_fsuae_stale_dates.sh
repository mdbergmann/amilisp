#!/bin/sh
# run-fs-uae.sh must not let FS-UAE show an old date for a FASL in lib/: with a
# stale lib/boot.fasl.uaem the Amiga took the file for older than boot.lisp and
# overwrote it in the working tree.  A stand-in for the emulator reports what
# is in lib/ when it is started.
#
# Run: sh tests/test_fsuae_stale_dates.sh
HERE="$(cd "$(dirname "$0")/.." && pwd)"
W="${TMPDIR:-/tmp}/amilisp-uaem-$$"
trap 'rm -rf "$W"' EXIT
BIN="$W/verify/realamiga/FS-UAE.app/Contents/MacOS"
mkdir -p "$BIN" "$W/lib/amiga/raw"
cp "$HERE/verify/realamiga/run-fs-uae.sh" "$W/verify/realamiga/"
printf '#!/bin/sh\nfind lib -type f | LC_ALL=C sort > seen.txt\n' > "$BIN/fs-uae"
chmod +x "$BIN/fs-uae"
for f in boot.fasl amiga/raw/exec.fasl; do
    echo fasl > "$W/lib/$f"
    echo '----rwed 2026-01-01 00:00:00.00 ' > "$W/lib/$f.uaem"
done
(cd "$W" && POLL=1 sh verify/realamiga/run-fs-uae.sh x.fs-uae) >/dev/null 2>&1
want="lib/amiga/raw/exec.fasl
lib/boot.fasl"
if [ "$(cat "$W/seen.txt" 2>/dev/null)" = "$want" ]; then
    echo "  ok  no .uaem file under lib/ when the emulator starts"
    echo "1 passed, 0 failed"
else
    echo "  FAIL  lib/ when the emulator starts:"; cat "$W/seen.txt" 2>/dev/null
    echo "0 passed, 1 failed"
    exit 1
fi
