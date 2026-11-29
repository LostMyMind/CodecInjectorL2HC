#!/usr/bin/env bash
# Builds the KernelSU/Magisk module zip (Zygisk Next native module for the audio HAL).
#   spatializer-zn/build.sh   ->  spatializer-zn/build/codecinjector-spatializer.zip
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
ndk="${ANDROID_NDK_HOME:-$HOME/Library/Android/sdk/ndk/30.0.16138531}"
bin="$(ls -d "$ndk"/toolchains/llvm/prebuilt/*/bin | head -1)"
aidl="$root/third_party/aosp-effect-aidl-ndk"
out="$here/build"
rm -rf "$out" && mkdir -p "$out/module/lib"
"$bin/aarch64-linux-android31-clang++" -std=c++20 -O2 -fPIC -shared -Wall -Werror \
    -fno-exceptions -fno-rtti -fvisibility=hidden -I"$aidl/include" -I"$aidl/binder_ndk_cpp" \
    "$here/spatializer_zn.cpp" -llog -ldl -lbinder_ndk -static-libstdc++ \
    -Wl,--version-script="$here/exports.map" -o "$out/module/lib/libcodecinjector_spatializer.so"
cp "$here/module.prop" "$here/zn_modules.txt" "$out/module/"
(cd "$out/module" && zip -qr ../codecinjector-spatializer.zip .)
echo "$out/codecinjector-spatializer.zip"
