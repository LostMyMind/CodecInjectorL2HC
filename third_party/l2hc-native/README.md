# L2HC-native-linux v1.1.1 — clean-room encoder source (EXPERIMENTAL)

> ## WARNING — DO NOT SHIP, AND DO NOT USE AT 96 kHz
>
> **1. 96 kHz sampling rate is BROKEN.** On real hardware (2509FPN0BC / Android 17,
> HUAWEI FreeClip 2) this encoder produces **noise instead of audio at 96 kHz at every
> bitrate tested (320 / 640 / 960 kbps)**. Only **48 kHz** (320 / 640 / 960 kbps) has been
> verified to sound normal by ear. Do not enable 96 kHz with this encoder.
> Frame-level evidence: Huawei `band_table_idx=1` vs clean-room `=3`, `global_gain`
> differing by 14–19 steps, and 399/400, 793/800, 1194/1200 differing bytes per frame.
> See `docs/cleanroom-playback-test-plan.md` §13 (in Chinese).
>
> **2. This is NOT Huawei's proprietary `libl2hcV2.so`.** It is third-party clean-room
> source under the MIT license, included only as the starting point for the adaptation
> work on the `clearroom` branch. It is **not** wired into Gradle/CMake and is **not**
> packaged in any released APK: `tools/cleanroom-encoder/build.sh` builds it solely for
> offline / on-device experiments.
>
> **3. Do not** put the resulting `.so` into a release APK, do **not** merge this branch
> into `main` before 96 kHz is fixed, and do **not** treat the experimental APK as a
> usable build. The released 1.0.5-l2hc-2 APK still uses the extracted Huawei encoder.

## Source and provenance

| Item | Value |
|---|---|
| Upstream | `https://github.com/darakcheeff/L2HC-native-linux` |
| Version | tag `v1.1.1` |
| Commit | `b37485f12d98edeb901f2ae09fec369c20623d3b` (2026-10-21) |
| License | MIT (`LICENSE`), Copyright (c) 2026 darakcheeff |
| Retrieved | 2026-12-13, by `git clone --depth 1 --branch v1.1.1` |
| Verification | tag files are byte-identical to upstream `main` HEAD `d702e2d4…`; identical to the earlier local working copy after normalizing CRLF → LF |
| Line endings | LF (upstream checkout was CRLF on this Windows host) |

Included: `LICENSE`, `src/` (encoder C + header + tables), `include/l2hc_native.h`,
and `docs/` (BITSTREAM_FORMAT, DSP_ALGORITHM, L2HC_SPECIFICATION). Excluded:
`.deb`, `prebuilt/`, `scratch_*` binaries, upstream Makefile/build scripts.
The upstream sources are kept **unmodified** so they can be diffed against the tag.

## Build (experiment only)

```
bash tools/cleanroom-encoder/build.sh [output.so]
```

Uses NDK 30 / clang 21 (`NDK_CLANG` overrides the default path), targets
`aarch64-linux-android24`, and links `tools/cleanroom-encoder/getparam_shim.c`
to supply the fifth ABI symbol `AudioL2hcEncGetParam` (the upstream exports only
`GetSize/Init/SetParam/Apply`, while `codec-l2hc/src/main/cpp/l2hc_vendor.cpp::try_open()`
requires five). The shim is project-side code, not upstream code.

The built `.so` is byte-identical (md5 `cfcaa2daf8c81b9d58ec04b3a96b97e2`) to the
experimental encoder used for all Plan B / Step 0 measurements — including the broken
96 kHz behaviour described above. No runtime behaviour of the module is changed by
adding this directory.

## Experiment log and next steps

Full evidence chain, the branch conventions and the proposed fix sequence:
`docs/cleanroom-playback-test-plan.md` (§12 Phase 0 plan, §13 Step 0 differential
results, §14 integration plan, §15 integration result) and
`docs/l2hc-clean-room-encoder-investigation.md`.
