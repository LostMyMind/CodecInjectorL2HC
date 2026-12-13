#!/usr/bin/env bash
# Objective L2HC encoder regression using the Huawei V2 decoder as oracle.
# No ears needed. Implements docs/cleanroom-playback-test-plan.md sections 22-23.
#
# Usage:
#   oracle_regress.sh <encoder_so>          # encoder_so = local .so path to test
#   oracle_regress.sh device:/path/to.so    # already on device, skip push
#   oracle_regress.sh --baseline            # test committed clean-room baseline
#
# Pass criteria (per case, on BEST-lag decoded PCM):
#   96k: corr >= 0.95 AND SNR >= 0 dB AND 0.25 <= RMS <= 0.45
#   48k: corr >= 0.99  (no regression)
# Huawei reference frames are decoded in the same run as a sanity check
# (expected corr = 1.0000); if the reference fails, the oracle itself broke.
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CACHE="$ROOT/.cache/cleanroom-playback"
CLANG="${NDK_CLANG:-G:/L2HC/work/tools/android-sdk/ndk/30.0.16138531/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe}"

# Git Bash converts /data/local/tmp -> C:/Program Files/Git/data/... ; disable it.
export MSYS_NO_PATHCONV=1

DEV_DECODER=/data/local/tmp/libl2hcV2_huawei.so     # V2 decoder (oracle)
DEV_HUAWEI_ENC=/data/local/tmp/libl2hcV2.so.huawei.bak  # Huawei encoder (reference)
DEV_ENC_UNDERTEST=/data/local/tmp/oracle_encoder_undertest.so
DEV_BITMATCH=/data/local/tmp/bitmatch96
DEV_ORACLE=/data/local/tmp/decode_oracle

fail() { echo "ERROR: $*" >&2; exit 2; }

adb shell 'true' >/dev/null 2>&1 || fail "no adb device"
[ -x "$CLANG" ] || fail "clang not found: $CLANG"

# --- compile + push the decoder oracle binary ---
if command -v cygpath >/dev/null 2>&1; then
  CLANG_M="$(cygpath -m "$CLANG")"; SRC_M="$(cygpath -m "$HERE/decode_oracle.c")"
  ORACLE_M="$(cygpath -m "$CACHE/decode_oracle")"
else
  CLANG_M="$CLANG"; SRC_M="$HERE/decode_oracle.c"; ORACLE_M="$CACHE/decode_oracle"
fi
"$CLANG_M" --target=aarch64-linux-android24 -O2 -pie -lm "$SRC_M" -o "$ORACLE_M" || fail "oracle build failed"
adb push "$ORACLE_M" "$DEV_ORACLE" >/dev/null 2>&1 || fail "push oracle failed"
adb shell chmod 777 "$DEV_ORACLE" >/dev/null

# --- select encoder under test ---
ENC_ARG="${1:-}"
if [ -z "$ENC_ARG" ] || [ "$ENC_ARG" = "--baseline" ]; then
  ENC_ARG="$CACHE/libl2hc_from_thirdparty.so"
fi
case "$ENC_ARG" in
  device:*) DEV_ENC="${ENC_ARG#device:}" ;;
  *)
    ENC_LOCAL="$ENC_ARG"
    [ -f "$ENC_LOCAL" ] || fail "encoder so not found: $ENC_LOCAL"
    if command -v cygpath >/dev/null 2>&1; then ENC_PUSH="$(cygpath -m "$ENC_LOCAL")"; else ENC_PUSH="$ENC_LOCAL"; fi
    adb push "$ENC_PUSH" "$DEV_ENC_UNDERTEST" >/dev/null 2>&1 || fail "push encoder failed"
    DEV_ENC="$DEV_ENC_UNDERTEST"
    ;;
esac
adb shell chmod 777 "$DEV_ENC" >/dev/null
ENC_MD5="$([ -f "${ENC_LOCAL:-}" ] && md5sum "$ENC_LOCAL" 2>/dev/null | cut -d' ' -f1)"
echo "encoder under test: $DEV_ENC (md5=$ENC_MD5)"

# sanity: oracle toolchain on device
for f in "$DEV_DECODER" "$DEV_HUAWEI_ENC" "$DEV_BITMATCH"; do
  adb shell "test -f $f" || fail "missing on device: $f"
done

echo ""
printf "%-12s %-8s %-8s %-9s %-9s %-8s %-6s\n" CASE SRC SNR_dB corr RMS VERDICT REASON
printf "%-12s %-8s %-8s %-9s %-9s %-8s %-6s\n" ---- --- ------ ---- --- ------- ------

# case: rate frame bitrate tag
CASES=(
  "96000 960 320 96k-320"
  "96000 960 640 96k-640"
  "96000 960 960 96k-960"
  "48000 480 320 48k-320"
)

run_one() {
  local rate="$1" frame="$2" br="$3" tag="$4" src="$5" so="$6" prefix="$7"
  local hf="/data/local/tmp/${prefix}_h.bin" cf="/data/local/tmp/${prefix}_c.bin"
  # encode a reference frame and a frame from the encoder under test
  adb shell "$DEV_BITMATCH $DEV_HUAWEI_ENC $so $rate $frame $br $hf $cf" >/dev/null 2>&1
  # decode both with the Huawei V2 decoder oracle (p4=24, mode=0)
  local out
  out="$(adb shell "$DEV_ORACLE $DEV_DECODER $hf $rate $frame $br 24 0" 2>&1 | tr -d '\r')"
  local hsnr hcorr hrms
  hsnr=$(echo "$out" | grep -o 'BEST lag=[-0-9]* SNR=[-0-9.]*' | grep -o 'SNR=[-0-9.]*' | cut -d= -f2)
  hcorr=$(echo "$out" | grep -o 'corr=[-0-9.]*' | tail -1 | cut -d= -f2)
  hrms=$(echo "$out" | grep -o 'decoded_rms=[0-9.]*' | cut -d= -f2)

  out="$(adb shell "$DEV_ORACLE $DEV_DECODER $cf $rate $frame $br 24 0" 2>&1 | tr -d '\r')"
  local csnr ccorr crms
  csnr=$(echo "$out" | grep -o 'BEST lag=[-0-9]* SNR=[-0-9.]*' | grep -o 'SNR=[-0-9.]*' | cut -d= -f2)
  ccorr=$(echo "$out" | grep -o 'corr=[-0-9.]*' | tail -1 | cut -d= -f2)
  crms=$(echo "$out" | grep -o 'decoded_rms=[0-9.]*' | cut -d= -f2)

  [ -z "$csnr" ] && { printf "%-12s %-8s %-8s %-9s %-9s %-8s %-6s\n" "$tag" "$src" "NA" "NA" "NA" "NA" "FAIL" "decode-err"; return 1; }

  # Huawei reference sanity: corr must be 1.0000
  local ref_ok=0
  awk -v c="$hcorr" 'BEGIN{exit !(c>=0.999)}' && ref_ok=1
  if [ "$ref_ok" -eq 0 ]; then
    printf "%-12s %-8s %-8s %-9s %-9s %-8s %-6s\n" "$tag" "$src" "$csnr" "$ccorr" "$crms" "NA" "FAIL" "oracle-broken(ref corr=$hcorr)"
    return 1
  fi

  local verdict="FAIL" reason="" ok=0
  if [[ "$tag" == 96k* ]]; then
    awk -v c="$ccorr" -v s="$csnr" -v r="$crms" 'BEGIN{
      exit !((c>=0.95)&&(s>=0)&&(r>=0.25)&&(r<=0.45))
    }' && ok=1
    reason="need corr>=.95,SNR>=0,RMS .25-.45"
  else
    awk -v c="$ccorr" 'BEGIN{exit !(c>=0.99)}' && ok=1
    reason="need corr>=.99"
  fi
  [ "$ok" -eq 1 ] && { verdict="PASS"; reason="huawei_ref=${hsnr}dB"; }
  printf "%-12s %-8s %-8s %-9s %-9s %-8s %-6s\n" "$tag" "$src" "$csnr" "$ccorr" "$crms" "$verdict" "$reason"
  return $((1-ok))
}

overall=0
for c in "${CASES[@]}"; do
  set -- $c
  run_one "$1" "$2" "$3" "$4" "clean" "$DEV_ENC" "o" || overall=1
done

echo ""
if [ "$overall" -eq 0 ]; then
  echo "RESULT: PASS  (all 4 cases meet objective criteria)"
else
  echo "RESULT: FAIL  (see rows above; 96k not fixed / 48k regressed)"
fi
exit "$overall"
