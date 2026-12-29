#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Wine's ntdll.prx and wineserver.prx, on the Mac, by the steps of prospero-win's tools/build_wine_ps5.sh (which is written
# for Linux and builds all of Wine): pc/ntdll/build.sh <work dir> [verify]
#   verify    without our patches: they must be the kit's own files, every byte (GVR_KIT_UNIX names their folder in the
#             runtime, lib/wine/x86_64-unix)
# The two belong together: a wait sleeps on its event's own cell only where the server says it wakes it (1906).
# The work dir takes about 1.5 GB: Wine's source at the pinned commit with the kit's patches, its host tools, the build.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd); pc=$(cd -- "$here/.." && pwd)
mkdir -p "$1"; top=$(cd "$1" && pwd); verify=${2:-}
root=$pc/prospero-win-src; refs=$pc/refs; host=$top/host; tree=$top/source${verify:+-kit}; work=$top/build${verify:+-kit}
export PATH=/opt/homebrew/opt/bison/bin:$PATH
commit=$(sed -n 's/^WINE_COMMIT=//p' "$root/tools/build_wine_ps5.sh")
if [ ! -d "$tree" ]; then
    if [ ! -d "$top/wine/.git" ]; then
        git init -q "$top/wine"
        git -C "$top/wine" fetch -q --depth 1 https://gitlab.winehq.org/wine/wine.git "$commit"
    fi
    git -C "$top/wine" worktree add -q --detach "$tree" "$commit"
    for p in "$root"/wine/patches/*.patch; do git -C "$tree" apply --index "$p"; done
    python3 "$root/tools/stage_vk_batch.py" --source "$tree" --repo "$root" >/dev/null
    cp "$root"/wine/ps5/time/pw_qpc_clock.h "$root"/wine/ps5/menu/pw_title_menu.h "$root"/wine/ps5/menu/pw_title_notify.h "$tree/dlls/ntdll/"
    cp "$root/wine/ps5/input/pw_key_shared.h" "$tree/dlls/win32u/"
    cp "$root/wine/ps5/input/pw_usb_hid.h" "$root/native/pw_rumble.h" "$tree/dlls/winebus.sys/"
    if [ -z "$verify" ]; then
        # not pc/wineserver's: those are for kit028's server (1100 is prospero-win's own 1069 and 1072 since)
        for p in "$pc"/wine-kit/patches/190[5678]-*.patch "$pc"/wine-kit/patches/1910-*.patch; do git -C "$tree" apply "$p"; done
    fi
fi
if [ ! -x "$host/tools/winebuild/winebuild" ]; then
    mkdir -p "$host"
    (cd "$host" && "$tree/configure" --enable-archs=x86_64 --without-x --without-freetype --without-vulkan --without-opengl \
        --without-gstreamer --without-cups --without-sdl --without-pulse --without-alsa --without-gnutls --without-krb5 \
        --without-pcap --without-usb --without-netapi --without-gettext --disable-tests >configure.log 2>&1 &&
        make -j4 __tooldeps__ >make.log 2>&1)
fi
mkdir -p "$work"
sdk=$refs/sdk/ps5-payload-sdk; foundation=$refs/boilerplate-3059751
export PS5_PAYLOAD_SDK=$sdk LLVM_CONFIG=/opt/homebrew/opt/llvm@18/bin/llvm-config PATH=/opt/homebrew/opt/bison/bin:$PATH
export PS5_CLANG=/opt/homebrew/opt/llvm@18/bin/clang
CONFIGURE_ARGS=$(sed -n '/^CONFIGURE_ARGS="/,/"$/p' $root/tools/build_wine_ps5.sh | tr '\n' ' ' | sed 's/^CONFIGURE_ARGS="//; s/" *$//; s/x86_64-pc-linux-gnu/aarch64-apple-darwin/')
cflags="-g -O2 -ffile-prefix-map=$work=/build/prospero-wine -fmacro-prefix-map=$work=/build/prospero-wine -ffile-prefix-map=$tree=/build/prospero-wine/source -fmacro-prefix-map=$tree=/build/prospero-wine/source"
build=$work/build; mkdir -p "$build" "$work/ps5lib" "$work/heap" "$work/prx/obj" "$work/prx/sce_module"
[ -f "$build/Makefile" ] || (cd "$build" && "$tree/configure" $CONFIGURE_ARGS CC="$sdk/bin/prospero-clang" CFLAGS="$cflags" --without-freetype ac_cv_lib_soname_vulkan=libvulkan.so --without-gnutls --with-wine-tools="$host" > "$work/configure.log" 2>&1) || { tail -5 "$work/configure.log"; exit 1; }
for l in libm libpthread; do [ -f "$work/ps5lib/$l.a" ] || "$sdk/bin/llvm-ar" rcs "$work/ps5lib/$l.a"; done
cc() { "$sdk/bin/prospero-clang" -O2 -fPIC "$@"; }
heap=; for u in pw_wine_heap pw_wine_heap_libc; do cc -std=c11 -c $root/wine/ps5/$u.c -o $work/heap/$u.o; heap="$heap $work/heap/$u.o"; done
dmem=; for u in pw_wine_dmem pw_wine_sections pw_wine_dmem_ps5; do cc -std=c11 -c $root/wine/ps5/$u.c -o $work/heap/$u.o; dmem="$dmem $work/heap/$u.o"; done
base="-L$work/ps5lib -lunwind -Wl,--warn-unresolved-symbols"
rm -f $build/dlls/ntdll/ntdll.so $build/server/wineserver
nice make -C "$build" -k -j4 LDFLAGS="$heap $dmem $base" dlls/ntdll/ntdll.so > "$work/make.log" 2>&1 || { grep -n "error" "$work/make.log" | head; exit 1; }
nice make -C "$build" -k -j4 LDFLAGS="$heap $base" server/wineserver >> "$work/make.log" 2>&1 || { grep -n "error" "$work/make.log" | head; exit 1; }
prx=$work/prx; shims=
for u in pw_wine_prx pw_wine_dl pw_wine_dl_libc pw_wine_compat pw_wine_compat_libc pw_wine_sink pw_wine_cwd pw_wine_cwd_libc; do cc -std=gnu11 -c $root/wine/ps5/$u.c -o $prx/obj/$u.o; shims="$shims $prx/obj/$u.o"; done
for u in pw_wine_threads pw_wine_threads_libc; do cc -std=gnu11 -c $root/wine/ps5/$u.c -o $prx/obj/$u.o; done
wraps=; for n in $(grep -o '__wrap_[a-z_]*' $root/wine/ps5/pw_wine_cwd_libc.c | sed 's/^__wrap_//' | LC_ALL=C sort -u); do wraps="$wraps --wrap=$n"; done
sed -n '/gen_prx_descriptor.py" "$prx\/obj\/ntdll_desc.c"/,/__wine_prospero_native_wow64_caps/p' $root/tools/build_wine_ps5.sh > $work/desc.sh
sed -n '/gen_prx_descriptor.py" "$prx\/obj\/wineserver_desc.c"/,/[^\\]$/p' $root/tools/build_wine_ps5.sh >> $work/desc.sh
root=$root prx=$prx build=$build sdk=$sdk; . $work/desc.sh
for u in ntdll wineserver; do cc -std=c11 -I$root/wine/ps5 -c $prx/obj/${u}_desc.c -o $prx/obj/${u}_desc.o; done
tool=$foundation/build/host/ps5-native-tool
objects() { python3 - "$work/make.log" "$1" <<'P'
import shlex, sys
text = open(sys.argv[1], errors="replace").read().replace("\\\n", " ")
lines = [l for l in text.splitlines() if f"-o {sys.argv[2]} " in l]
print(" ".join(a for a in shlex.split(lines[-1]) if a.endswith(".o") and not a.startswith("/")) if lines else "")
P
}
link() { # <name> <make target> <more objects>
    (cd "$build"; "$sdk/bin/prospero-lld" --shared -Bsymbolic -T $foundation/tooling/native/ps5-pie.ld -T $root/wine/ps5/prx_eh_frame.ld --eh-frame-hdr -soname $1.prx -z defs --warn-unresolved-symbols -L$work/ps5lib -o $prx/$1.shared.elf $(objects $2) $3 "$sdk/target/lib/libunwind.a" --as-needed "$sdk"/target/lib/*.so > $prx/$1.link.log 2>&1
    $tool link --module --in $prx/$1.shared.elf --out $prx/$1.elf --stub-dir "$sdk/target/lib" --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name $1.prx >> $prx/$1.link.log 2>&1
    $tool self --sign --in $prx/$1.elf --out $prx/sce_module/$1.prx >> $prx/$1.link.log 2>&1) || { tail -5 $prx/$1.link.log; exit 1; }
}
link ntdll dlls/ntdll/ntdll.so "$heap $dmem $shims $prx/obj/ntdll_desc.o $wraps"
o=$prx/obj
link wineserver server/wineserver "$heap $o/pw_wine_compat.o $o/pw_wine_compat_libc.o $o/pw_wine_threads.o $o/pw_wine_threads_libc.o $o/wineserver_desc.o $o/pw_wine_cwd.o $o/pw_wine_cwd_libc.o $wraps"
out=$here/out; [ -z "$verify" ] || out=$work
mkdir -p "$out"; cp "$prx/sce_module/ntdll.prx" "$out/ntdll.prx"
# what Ghost VR's own staging puts on every kit's ntdll (vrtitle/stage.py)
python3 "$pc/vrtitle/patch_ntdll_unregister.py" "$out/ntdll.prx" "$tool"
python3 "$pc/vrtitle/patch_ntdll_dmemlock.py" "$out/ntdll.prx" "$tool"
cp "$prx/sce_module/wineserver.prx" "$out/wineserver.prx"
if [ -n "$verify" ]; then
    for m in ntdll wineserver; do cmp "$out/$m.prx" "${GVR_KIT_UNIX:?}/$m.prx" && echo "$m: byte for byte the kit's"; done
fi
ls -l "$out"/*.prx
