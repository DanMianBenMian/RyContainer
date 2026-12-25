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

MODS="ry_interp ry_interp_mem ry_interp_simd ry_mmu ry_framebuffer ry_dart ry_devices ry_macho"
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
  -Wno-implicit-function-declaration -I "$STUB" $EXTRA \
  -c kc_full.c -o kc_full.obj

OBJS="kc_full.obj kc_embed.obj kernel32.lib"
for f in $MODS; do OBJS="$OBJS $f.obj"; done
# shellcheck disable=SC2086
"$LLD" -NODEFAULTLIB -ENTRY:main -SUBSYSTEM:console -OUT:kc_full.exe $OBJS
echo "BUILT $TOOLS/kc_full.exe"
