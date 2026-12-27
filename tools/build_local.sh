#!/usr/bin/env bash
# RyContainer local freestanding Windows kernel-boot regression harness.
# No Xcode / no iPad needed: compiles the exact App/Sources/C engine used by the IPA.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="$ROOT/tools"
SRC="$ROOT/App/Sources/C"
STUB="$TOOLS/stubs"
CLANG="/c/Program Files/LLVM/bin/clang.exe"
LLD="/c/Program Files/LLVM/bin/lld-link.exe"
DLLTOOL="/c/Program Files/LLVM/bin/llvm-dlltool.exe"
cd "$TOOLS"

if [ ! -f kernel32.lib ]; then
  "$DLLTOOL" -m i386:x86-64 -d kernel32.def -l kernel32.lib
fi
if [ ! -f kc_embed.obj ]; then
  "$CLANG" --target=x86_64-pc-windows-msvc -c kc_embed.S -o kc_embed.obj
fi
"$CLANG" --target=x86_64-pc-windows-msvc -c chkstk.S -o chkstk.obj

HARNESS="${RY_HARNESS:-kc_full}"
if [ "$HARNESS" = "app_harness" ] || [ "$HARNESS" = "desktop_harness" ] || [ "$HARNESS" = "rootfs_harness" ] || [ "$HARNESS" = "sb_harness" ]; then
  MODS="ry_interp ry_interp_mem ry_interp_simd ry_mmu ry_framebuffer ry_dart ry_devices ry_dsc ry_pager ry_macho ry_zip ry_vfs ry_app_loader ry_ipa_frameworks ry_rootfs ry_userspace ry_engine ry_sptm ry_mach"
else
  MODS="ry_interp ry_interp_mem ry_interp_simd ry_mmu ry_framebuffer ry_dart ry_devices ry_macho ry_sptm"
fi
EXTRA=""
for extra in "$@"; do
  case "$extra" in
    -D*) EXTRA="$EXTRA $extra" ;;
    *)   MODS="$MODS $extra" ;;
  esac
done

# shellcheck disable=SC2086
for f in $MODS; do
  "$CLANG" --target=x86_64-pc-windows-msvc -nostdlib -fno-stack-protector \
    -Wno-implicit-function-declaration -I "$STUB" -I "$SRC" $EXTRA \
    -c "$SRC/$f.c" -o "$f.obj"
done

# shellcheck disable=SC2086
"$CLANG" --target=x86_64-pc-windows-msvc -nostdlib -fno-stack-protector \
  -Wno-implicit-function-declaration -I "$STUB" -I "$SRC" $EXTRA \
  -c "$HARNESS.c" -o "$HARNESS.obj"

OBJS="$HARNESS.obj kernel32.lib"
if [ "$HARNESS" = "app_harness" ] || [ "$HARNESS" = "desktop_harness" ] || [ "$HARNESS" = "rootfs_harness" ] || [ "$HARNESS" = "sb_harness" ]; then OBJS="$OBJS chkstk.obj"; fi
if [ "$HARNESS" = "kc_full" ] || [ "$HARNESS" = "kc_dump" ] || [ "$HARNESS" = "kc_sptm" ]; then OBJS="$OBJS kc_embed.obj"; fi
for f in $MODS; do OBJS="$OBJS $f.obj"; done
# shellcheck disable=SC2086
"$LLD" -NODEFAULTLIB -ENTRY:main -SUBSYSTEM:console -OUT:"$HARNESS.exe" $OBJS
echo "BUILT $TOOLS/$HARNESS.exe"
