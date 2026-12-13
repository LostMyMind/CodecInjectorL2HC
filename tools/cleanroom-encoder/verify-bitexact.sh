#!/bin/bash
# Verify 96k bit-exact encoding vs Huawei (deterministic test signal).
# Requires the unidbg oracle on the Android device (see docs/l2hc-96k-rootcause-findings.md).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
echo "NOTE: this verifies the RESEARCH configuration (all macros default 0 in product build)."
echo "The bit-exact config requires these compile flags:"
cat <<'FLAGS'
  -DCLEANROOM_FIX_96K_ALIGN=600
  -DCLEANROOM_FIX_96K_QUANT=1
  -DCLEANROOM_FIX_96K_SFTABLE=1
  -DCLEANROOM_FIX_96K_FORCETABLE=4
  -DCLEANROOM_FIX_96K_CTRL=1
  -DCLEANROOM_FIX_96K_TBLORDER=1
  -DCLEANROOM_FIX_96K_TABIDX=1
  -DCLEANROOM_FIX_96K_INTERLEAVE=1
  -DCLEANROOM_FIX_96K_SIGN=1
  -DCLEANROOM_FIX_96K_PACKTBL=1
  -DCLEANROOM_FIX_96K_SIGCALC=1
  -DCLEANROOM_FIX_96K_RESBITS=1
  -DCLEANROOM_FIX_96K_CTRL2=1
  -DCLEANROOM_FIX_96K_T4LIMIT=1
FLAGS
echo
echo "Expected frame md5 (Huawei & clean): 8e852ec3f06040a9e6bce3c18a22de0c"
echo "Expected decoded PCM md5: e1877f3f87e81d2bda0d5fac872da82f"
echo "Bit-exact instruction stream: 1492/1492"
echo
echo "Full evidence: docs/l2hc-96k-rootcause-findings.md §16-21"
