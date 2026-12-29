#!/usr/bin/env bash
# The Visual C++ runtimes Ghost VR ships (pc/wine-kit/patches 1902, 1903, 1909, 1911 and 1912) under the Mac's Wine:
#   wineyield    a thread that waits in Microsoft's parallel_for gives its core up, on a simulated console scheduler
#   winechores   the chores of a parallel_for run on as many threads as there are processors, and none waits for ever
#   winecrt.sh [pe tree of the DLLs: <arch>/<name>/<size>/<name>] [work folder]     (the kit's runtime-fix.zip by default)
# GVR_KIT_CRT: a folder with a kit's own DLLs (<arch>-windows_<name>), which have to hang in the first.
set -u
cd "$(dirname "$0")/../.."
wine=${GVR_WINE:-$HOME/.local/opt/wine-11.0_1/Wine Stable.app/Contents/Resources/wine}/bin/wine
export WINEPREFIX=${GVR_WINEPREFIX:-$HOME/.local/opt/wine-11.0_1/prefix} WINEDEBUG=-all
out=${2:-$(mktemp -d)}; mkdir -p "$out"; fail=0
tree=${1:-$out/kit/pe}
if [ -z "${1:-}" ]; then
    zip=app/ghost-vr/data/kit/runtime-fix.zip
    if [ ! -x "$wine" ] || [ ! -f "$zip" ] || ! command -v x86_64-w64-mingw32-gcc >/dev/null; then
        echo "winecrt: skipped (needs Wine, mingw and the kit)"; exit 0
    fi
    for name in msvcr100 msvcr110 msvcr120 concrt140; do unzip -qo "$zip" "pe/*/$name.dll/*" -d "$out/kit" || fail=1; done
fi
for arch in x86_64:64 i686:32; do for t in yield chores; do
    ${arch%%:*}-w64-mingw32-gcc -O1 -Wall -Werror -static -o "$out/$t${arch##*:}.exe" "tests/pc/wine$t/$t.c" || exit 2
done; done
# Wine takes a file with its own mark for a built-in and looks elsewhere for it: the copy under test goes without
copy() { mkdir -p "$(dirname "$2")"; python3 -I - "$1" "$2" <<'P'
import sys
d = bytearray(open(sys.argv[1], 'rb').read())
if d[0x40:0x50] == b'Wine builtin DLL': d[0x40:0x50] = bytes(16)
open(sys.argv[2], 'wb').write(d)
P
}
run() { WINEDLLOVERRIDES="$3=n" "$wine" "$out/$1.exe" "Z:${2//\//\\}" ${4:-} 2>/dev/null | tr -d '\r'; }
for arch in x86_64-windows:64 i386-windows:32; do
    n=${arch##*:}
    for name in msvcr100 msvcr110 msvcr120 concrt140; do
        dll=$(ls "$tree/${arch%%:*}/$name.dll"/*/"$name.dll" 2>/dev/null | head -1)
        [ -n "$dll" ] || { echo "FAIL no ${arch%%:*}/$name.dll in $tree"; fail=1; continue; }
        copy "$dll" "$out/new$n/$name.dll"
        for t in yield chores; do
            run "$t$n" "$out/new$n/$name.dll" "$name" >"$out/$t.txt"
            if grep -q "^$t: all passed" "$out/$t.txt"; then echo "ok   $t: $name $n-bit"
            else echo "FAIL $t: $name $n-bit:"; cat "$out/$t.txt"; fail=1; fi
        done
        if [ -n "${GVR_KIT_CRT:-}" ]; then
            copy "$GVR_KIT_CRT/${arch%%:*}_$name.dll" "$out/old$n/$name.dll"
            if run "yield$n" "$out/old$n/$name.dll" "$name" stop | grep -q '^HANG 17'; then echo "ok   yield: the kit's own $name $n-bit hangs, as on the console"
            else echo "FAIL yield: the kit's own $name $n-bit should hang"; fail=1; fi
        fi
    done
done
"$(dirname "$wine")/wineserver" -k 2>/dev/null
[ -n "${2:-}" ] || rm -rf "$out"
[ $fail = 0 ] && echo "winecrt: all passed" || echo "winecrt: FAILED"
exit $fail
