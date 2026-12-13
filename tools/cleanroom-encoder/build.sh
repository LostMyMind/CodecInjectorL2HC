#!/usr/bin/env bash
# Build the clean-room L2HC encoder as a standalone arm64 .so for the Plan B
# experiment. Source: third_party/l2hc-native (L2HC-native-linux v1.1.1, MIT).
# The fifth ABI symbol (AudioL2hcEncGetParam) is supplied by getparam_shim.c,
# because the upstream exposes only GetSize/Init/SetParam/Apply and
# codec-l2hc/src/main/cpp/l2hc_vendor.cpp::try_open() requires five symbols.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:-$ROOT/.cache/cleanroom-playback/libl2hc_clean.so}"
CLANG="${NDK_CLANG:-G:/L2HC/work/tools/android-sdk/ndk/30.0.16138531/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe}"
SRC="$ROOT/third_party/l2hc-native"
# Optional compile-time experiment flags, e.g. EXTRA_CFLAGS="-DCLEANROOM_FIX_96K_BAND=1".
# Empty by default, so ordinary builds are unchanged.
EXTRA_CFLAGS="${EXTRA_CFLAGS:-}"

# Git Bash's pwd is POSIX-style (/g/...); the NDK clang.exe is a native Windows
# binary and needs mixed-style (G:/...) paths.
if command -v cygpath >/dev/null 2>&1; then
  HERE="$(cygpath -m "$HERE")"
  ROOT="$(cygpath -m "$ROOT")"
  OUT="$(cygpath -m "$OUT")"
  CLANG="$(cygpath -m "$CLANG")"
  SRC="$(cygpath -m "$SRC")"
fi

"$CLANG" --target=aarch64-linux-android24 -shared -O2 -lm -fPIC \
  -I "$SRC/include" -I "$SRC/src" -I "$HERE" -fvisibility=default \
  $EXTRA_CFLAGS \
  "$SRC/src/l2hc_native.c" "$HERE/getparam_shim.c" -o "$OUT"

echo "built $OUT"
