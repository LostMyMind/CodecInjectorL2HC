# Third-party source

| Directory | Source | License | Used for |
|---|---|---|---|
| `xz-embedded/` | xz-embedded v2024-12-30 (tukaani.org), unmodified | 0BSD | decompressing `.gnu_debugdata` (MiniDebugInfo) to resolve Bluetooth stack symbols at runtime |
| `opus/` | libopus v1.3.1 (opus-codec.org): `celt/` and the public headers; SSC changes marked `SSC_FORMAT` (24-bit range coder, no tapset symbol, per-frame TF/caps hooks, no time-domain transient detector), see `celt/ssc_format.h` | BSD-3-Clause (`opus/COPYING`) | the open SSC encoder (`codec-ssc/src/main/cpp/open`) |
| `aosp-effect-aidl-ndk/` | AOSP audio effect AIDL API snapshots + `aidl --lang=ndk` output + libbinder_ndk C++ helpers; see its README | Apache-2.0 | NDK client of the AIDL audio effect HAL (Dolby Spatializer) |
| `l2hc-native/` | L2HC-native-linux v1.1.1 (github.com/darakcheeff/L2HC-native-linux), tag `v1.1.1`, commit `b37485f12d98edeb901f2ae09fec369c20623d3b`; `src/`, `include/`, `docs/`, LF line endings | MIT (`l2hc-native/LICENSE`) | experimental clean-room L2HC encoder source for the `clearroom` branch |

> **WARNING — `l2hc-native/` is experimental and its 96 kHz output is BROKEN**
> (noise instead of audio at every bitrate tested; only 48 kHz sounds normal).
> It is NOT Huawei's proprietary `libl2hcV2.so` and is NOT shipped in released APKs.
> Do not package its output or merge the `clearroom` branch before 96 kHz is fixed.
> See `l2hc-native/README.md` and `docs/cleanroom-playback-test-plan.md` §13.

The Gradle build compiles the first three from here (`app/src/main/cpp/CMakeLists.txt`).
`l2hc-native/` is **not** wired into Gradle/CMake yet: it is built only by the
development script `tools/cleanroom-encoder/build.sh` for the Plan B experiment,
and is not packaged in released APKs.
