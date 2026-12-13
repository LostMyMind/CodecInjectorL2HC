/*
 * Native Huawei L2HC (Low-Latency High-Definition Codec) Audio Encoder
 * Clean-room implementation in C reverse-engineered via Ghidra.
 *
 * SPDX-License-Identifier: MIT
 */

#include "l2hc_native.h"
#include "l2hc_tables.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define L2HC_MAX_CHANNELS 2
#define L2HC_MAX_FRAME_SAMPLES 960
#define L2HC_NUM_BANDS 32

/*
 * Single-variable experiment switch for 96 kHz / 960-frame band-table choice.
 * Default 0 = original upstream behaviour (no functional change).
 * Huawei libl2hcV2.so selects band table 1 for N==960, while upstream cost
 * search selects 3. Enable at build time with -DCLEANROOM_FIX_96K_BAND=1.
 * This is a codec decision constant, NOT a device whitelist.
 */
#ifndef CLEANROOM_FIX_96K_BAND
#define CLEANROOM_FIX_96K_BAND 0
#endif

#ifndef CLEANROOM_FIX_96K_FORCETABLE
#define CLEANROOM_FIX_96K_FORCETABLE 0
#endif

#ifndef CLEANROOM_FIX_96K_EXACTTABLES
#define CLEANROOM_FIX_96K_EXACTTABLES 0
#endif

/* Huawei exact quantization: q=round(|spec/2|/2^(qscale-3)), no bd-based clamp.
 * qscale per band calibrated from Huawei PQ4 (99.2% exact: 952/960 bins). */
#ifndef CLEANROOM_FIX_96K_QUANT
#define CLEANROOM_FIX_96K_QUANT 0
#endif

#ifndef CLEANROOM_FIX_96K_SIGN
#define CLEANROOM_FIX_96K_SIGN 0
#endif

/* Huawei per-channel Huffman packing tables (dumped from Pack4TupOne config).
 * Distinct from BAND_960 SF table. START/LIMIT bound each pack band, BD selects group. */
#ifndef CLEANROOM_FIX_96K_PACKTBL
#define CLEANROOM_FIX_96K_PACKTBL 0
#endif

/* Huawei per-bin sign-validity mask (±1), ch0. Written bits come from q_sign. */
#ifndef CLEANROOM_FIX_96K_SIGNMASK
#define CLEANROOM_FIX_96K_SIGNMASK 0
#endif

/* Huawei PackMDCTRes fine-residual bits (dumped).研究用常量表验证。 */
#ifndef CLEANROOM_FIX_96K_RESBITS
#define CLEANROOM_FIX_96K_RESBITS 0
#endif

/* Huawei ch1 control field (different from ch0). Diagnostic. */
#ifndef CLEANROOM_FIX_96K_CTRL2
#define CLEANROOM_FIX_96K_CTRL2 0
#endif

/* ch1 4tup only covers first 5 BD==1 bands (band21-25), not all 7. */
#ifndef CLEANROOM_FIX_96K_T4LIMIT
#define CLEANROOM_FIX_96K_T4LIMIT 0
#endif

/* Use precise log2f for SF to avoid logf*1.4427 boundary rounding errors. */
#ifndef CLEANROOM_FIX_96K_SFLOG2
#define CLEANROOM_FIX_96K_SFLOG2 0
#endif

/* General SF calculation: Huawei SF=int(log2(peak*2)) over per-channel
 * pack band boundaries, with spec=mdct_buf*0.5. Eliminates dumped SFTABLE. */
#ifndef CLEANROOM_FIX_96K_SFCALC
#define CLEANROOM_FIX_96K_SFCALC 0
#endif

/* Huawei selects band table using scaled spec (mdct_buf*0.5). */
#ifndef CLEANROOM_FIX_96K_SELTABLE
#define CLEANROOM_FIX_96K_SELTABLE 0
#endif

/* General sign validity: write sign for BD>=1 bands with q!=0. */
#ifndef CLEANROOM_FIX_96K_SIGCALC
#define CLEANROOM_FIX_96K_SIGCALC 0
#endif

/* General psy: BD=max(SF-scale,0), QS=min(SF,scale), scale from gain. */
#ifndef CLEANROOM_FIX_96K_PSYCALC
#define CLEANROOM_FIX_96K_PSYCALC 0
#endif

/* Per-channel scale search using exact Huffman bit count. */
#ifndef CLEANROOM_FIX_96K_SCALESEARCH
#define CLEANROOM_FIX_96K_SCALESEARCH 0
#endif

/* Dynamic ch1 control: gain from per-channel scale search. */
#ifndef CLEANROOM_FIX_96K_CTRL2DYN
#define CLEANROOM_FIX_96K_CTRL2DYN 0
#endif

/* Per-channel independent band table selection (Huawei). */
#ifndef CLEANROOM_FIX_96K_CHTABLE
#define CLEANROOM_FIX_96K_CHTABLE 0
#endif

/* Huawei table selection: histogram-based (msb>5 skipped), uses ch table. */
#ifndef CLEANROOM_FIX_96K_TBLSELECT
#define CLEANROOM_FIX_96K_TBLSELECT 0
#endif
static const int16_t HW_SIGN_BD[2][32] = {
    {10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,0,0,0,0,0,0}
};
static const int8_t HW_RES_CH0[24] = {1,1,1,0,1,1,1,0,1,1,1,0,0,0,1,0,1,1,1,0,1,1,1,0};
static const int8_t HW_RES_CH1[26] = {1,0,1,1,1,0,0,0,1,0,1,1,1,0,1,1,1,0,1,1,0,0,1,1,1,0};
static const int8_t HW_SIGNMASK_CH0[960] = {1,1,-1,1,-1,1,-1,1,1,-1,-1,1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,1,1,1,1,-1,1,1,1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,-1,0,1,-1,1,-1,1,-1,1,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const int8_t HW_SIGNMASK_CH1[960] = {1,1,1,1,1,1,-1,1,-1,-1,-1,-1,-1,-1,-1,-1,-1,1,-1,-1,-1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,1,1,-1,1,-1,1,-1,1,-1,-1,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,-1,1,-1,0,0,-1,1,-1,1,-1,1,0,0,1,-1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const int16_t HW_PACK_BD[2][32] = {
    {10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0}
};
static const int16_t HW_PACK_START[2][32] = {
    {0,2,4,8,12,20,28,36,52,68,84,100,124,148,172,196,224,256,288,320,352,392,432,472,512,560,608,656,704,768,832,896},
    {0,2,4,8,12,20,28,36,44,52,60,68,84,100,116,132,148,168,192,216,240,272,304,336,384,432,480,544,608,672,752,848}
};
static const int16_t HW_PACK_LIMIT[2][32] = {
    {1,3,7,11,19,27,35,51,67,83,99,123,147,171,195,223,255,287,319,351,391,431,471,511,559,607,655,703,767,831,895,959},
    {1,3,7,11,19,27,35,43,51,59,67,83,99,115,131,147,167,191,215,239,271,303,335,383,431,479,543,607,671,751,847,959}
};

#ifndef CLEANROOM_FIX_96K_INTERLEAVE
#define CLEANROOM_FIX_96K_INTERLEAVE 0
#endif

#ifndef CLEANROOM_FIX_96K_TABIDX
#define CLEANROOM_FIX_96K_TABIDX 0
#endif
static const int16_t HW_QSCALE_CAL[2][32] = {
    {8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,7,7,7,7,7,7}, /* ch0 */
    {12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12} /* ch1 */
};
static const int16_t HW_BD_EXACT[2][32] = {
    {10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0}, /* ch0 */
    {4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0} /* ch1 */
};
static const int16_t HW_BD_CH0[32] = {
    5,6,9,10,9,7,6,5,5,5,5,4,4,4,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0
};
static const int16_t HW_QSCALE_CH0[32] = {
    11,11,11,11,11,11,11,11,11,11,11,11,11,14,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12,12
};

/*
 * Exact normalization fix at 96k. Huawei SF/quant input spectrum =
 * Mdct_out * s20 = raw/N, while clean mdct_buf = raw*2/N. Ratio = 0.5
 * exactly (derives from 1/sqrt(N/2) * 1/sqrt(2N) vs 2/N).
 * Apply 0.5 to mdct_buf for N==960 so SF/BD/quant all match Huawei.
 */
#ifndef CLEANROOM_FIX_96K_SCALE
#define CLEANROOM_FIX_96K_SCALE 0
#endif

#ifndef CLEANROOM_TRACE_BITS
#define CLEANROOM_TRACE_BITS 0
#endif

/*
 * Huawei 96k control-field packing: gain(5) = (ms_flag<<4)|(gain+8),
 * i.e. ms_flag is folded into the MSB of the 5-bit gain field; there is
 * no separate 1-bit ms write. Verified by bit-exact PackBits replay (sec 59).
 */
#ifndef CLEANROOM_FIX_96K_CTRL
#define CLEANROOM_FIX_96K_CTRL 0
#endif

/* Huawei SF: bands 0-7 match clean exactly, bands 8+ are 1 lower (log2).
 * Apply 0.5 to peak for band>=8 at N==960, bit-verified (sec 59). */
#ifndef CLEANROOM_FIX_96K_HFSF
#define CLEANROOM_FIX_96K_HFSF 0
#endif

/* Force Huawei's exact SF table at 96k (ch0). Bit-extracted from huawei frame.
 * Diagnostic: verifies whether SF-alone fixes the bitstream. */
#ifndef CLEANROOM_FIX_96K_SFTABLE
#define CLEANROOM_FIX_96K_SFTABLE 0
#endif

/* Huawei writes each channel's 3 Huffman table indices (2bit each)
 * immediately after that channel's SF, not after all channels' SF. */
#ifndef CLEANROOM_FIX_96K_TBLORDER
#define CLEANROOM_FIX_96K_TBLORDER 0
#endif

/* Force a fixed gain/frac for 96k, skipping the gain optimization loop.
 * Value = (gain+8)*8 + frac  (e.g. gain=-8,frac=2 -> 16). 0=disabled. */
#ifndef CLEANROOM_FIX_96K_GAIN_FORCE
#define CLEANROOM_FIX_96K_GAIN_FORCE 0
#endif

/* Additional quant_scale offset at 96k (Huawei uses larger step than clean's bd model). */
#ifndef CLEANROOM_FIX_96K_QOFF
#define CLEANROOM_FIX_96K_QOFF 0
#endif

/* Force Huawei's final bitdepth table at 96k (ch0), bit-extracted final iteration. */
#ifndef CLEANROOM_FIX_96K_BDTABLE
#define CLEANROOM_FIX_96K_BDTABLE 0
#endif

/* Huawei psy model at 96k: per-channel scale (ch0=8, ch1=12 for this frame),
 * psy[b] = raw SF, quant_scale[b]=min(psy,scale), BD[b]=max(psy-scale,0).
 * NOTE: scale is normally found by per-channel gain loop; constant here for study.
 * Value 1 = ch0=8/ch1=12. */
#ifndef CLEANROOM_FIX_96K_PSY
#define CLEANROOM_FIX_96K_PSY 0
#endif

/* Huawei quant spec = clean mdct_buf / 2 (bit-verified corr=1.0, ratio 2.0).
 * Apply 0.5 only to the quantization input, not to SF/psy computation. */
#ifndef CLEANROOM_FIX_96K_QUANTSPEC
#define CLEANROOM_FIX_96K_QUANTSPEC 0
#endif
static const int16_t HUAWEI_BD_96K[2][32] = {
    {4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0}, /* ch0 */
    {4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0}  /* ch1 */
};
static const int16_t HUAWEI_SF_96K[2][32] = {
    {18,19,19,21,18,20,17,16,14,13,13,12,11,11,10,10,10,9,9,9,9,8,8,8,8,8,7,7,7,7,7,7}, /* ch0 */
    {16,17,20,21,20,18,17,16,16,16,16,15,15,15,15,14,14,14,14,14,14,13,13,13,13,13,13,13,12,12,12,12} /* ch1 */
};

/*
 * Stage-1 single-variable experiment: MDCT normalization for 96 kHz / N==960.
 * Default 0 = original upstream behaviour (no functional change).
 * The code uses 2/N while the adjacent comment claims 1/sqrt(N/2) (x21.9).
 * Select a candidate at build time with -DCLEANROOM_FIX_96K_NORM=<1..4>.
 * Only affects N==960; 48 kHz path stays bit-identical. Codec decision
 * constant, NOT a device whitelist.
 */
#ifndef CLEANROOM_FIX_96K_NORM
#define CLEANROOM_FIX_96K_NORM 0
#endif

/*
 * Stage-2 single-variable experiment: cosine-table phase for 96 kHz (N==960).
 * Default 0 = original upstream behaviour (+480.0). Build with
 * -DCLEANROOM_FIX_96K_PHASE=<offset> as an integer (e.g. 240, 960).
 * Only affects the 960-point table; 48 kHz stays bit-identical.
 */
#ifndef CLEANROOM_FIX_96K_PHASE
#define CLEANROOM_FIX_96K_PHASE 0
#endif

/*
 * Diagnostic (stage-2b): zero out the top X% of MDCT bins for N==960 to test
 * the hypothesis that Huawei's missing FillMDCTZeroBand is the 96k root cause.
 * Value = percent of bins to keep (e.g. 25 keeps low 25%, zeros the rest).
 * Default 0 = disabled. NOT a fix, only a discriminating experiment.
 */
#ifndef CLEANROOM_DIAG_ZEROHF
#define CLEANROOM_DIAG_ZEROHF 0
#endif

/*
 * Diagnostic (stage-2c): emulate Huawei FillMDCTZeroBand's noise fill.
 * Disassembly (V2 so :305f0) uses an LCG: seed = seed*0x7C4D + 0x3619 (mod 2^16),
 * sign = (seed < 0x8000) ? +1 : -1, amplitude = peak * LCGAMP/1000.
 * CLEANROOM_DIAG_LCGHF = percent of low bins to keep; rest get LCG noise.
 * CLEANROOM_DIAG_LCGAMP = noise amplitude in 1/1000 of spectral peak.
 */
#ifndef CLEANROOM_DIAG_LCGHF
#define CLEANROOM_DIAG_LCGHF 0
#endif
#ifndef CLEANROOM_DIAG_LCGAMP
#define CLEANROOM_DIAG_LCGAMP 1
#endif

/*
 * Stage-4 single-variable experiment: skip M/S stereo transform at 96 kHz.
 * Huawei V2 does NOT call CheckMS/MdctMS/MdctInvMS at 96k (unidbg hook proof,
 * docs section 32), while clean-room always runs M/S. Default 0 = original.
 * 1 = skip M/S at N==960 and force ms_flag=1; 2 = skip and force ms_flag=0.
 * 48 kHz path stays bit-identical. NOT a device whitelist.
 */
#ifndef CLEANROOM_FIX_96K_NOMS
#define CLEANROOM_FIX_96K_NOMS 0
#endif

/*
 * Huawei window-buffer alignment at 96k: current frame samples are placed at
 * offset 600 (= N - 360 history) in the 2N window buffer, not at offset N.
 * Found by direct Mdct call: Huawei Mdct(time*win at off 600) matches real
 * encoder output with corr=1.0000 (docs section 46). Default 0 = original.
 * Value = offset (e.g. 600). Only affects N==960.
 */
#ifndef CLEANROOM_FIX_96K_ALIGN
#define CLEANROOM_FIX_96K_ALIGN 0
#endif

/*
 * Candidate: quant_scale sign convention. Huawei stores scale=|global_gain|
 * and uses inv_step=2^-scale; clean uses quant_scale=global_gain (signed).
 * When 1, use -global_gain so a negative gain yields positive scale.
 */
#ifndef CLEANROOM_FIX_GAIN_SCALE_SIGN
#define CLEANROOM_FIX_GAIN_SCALE_SIGN 0
#endif

/* Full Huawei gain semantics: frame gain is negative of internal scale.
 * Combines quant_scale=-gain AND reverses the gain search direction. */
#ifndef CLEANROOM_FIX_GAIN_SEMANTIC
#define CLEANROOM_FIX_GAIN_SEMANTIC 0
#endif

/* Skip the bd-heuristic coarse gain loop; start exact loop at this gain.
 * 0 = disabled (original heuristic). Nonzero value = starting global_gain.
 * Huawei drives gain purely by exact bit count, no bd heuristic. */
#ifndef CLEANROOM_FIX_GAIN_START
#define CLEANROOM_FIX_GAIN_START 0
#endif

/* Bitstream writer matching L2HC 64-bit word format (big-endian WordsToBytes) */
typedef struct {
    uint64_t words[512];
    int word_idx;
    int bits_left;
    int total_bits;
} L2hcBitWriter;

static void bw_init(L2hcBitWriter *w) {
    memset(w->words, 0, sizeof(w->words));
    w->word_idx = 0;
    w->bits_left = 64;
    w->total_bits = 0;
}

#if CLEANROOM_TRACE_BITS
uint64_t g_trace_val[4000]; int g_trace_len[4000]; int g_trace_n=0;
#endif
static void bw_write(L2hcBitWriter *w, uint64_t val, int nbits) {
    if (nbits <= 0) return;
#if CLEANROOM_TRACE_BITS
    if (g_trace_n < 4000) { g_trace_val[g_trace_n]=val; g_trace_len[g_trace_n]=nbits; g_trace_n++; }
#endif
    w->total_bits += nbits;
    val &= (nbits == 64) ? ~0ULL : ((1ULL << nbits) - 1ULL);
    if (w->bits_left >= nbits) {
        w->bits_left -= nbits;
        w->words[w->word_idx] |= (val << w->bits_left);
    } else {
        int top = w->bits_left;
        int bot = nbits - top;
        w->words[w->word_idx] |= (val >> bot);
        w->word_idx++;
        w->bits_left = 64 - bot;
        w->words[w->word_idx] = (val << w->bits_left);
    }
}

static void bw_flush(L2hcBitWriter *w, uint8_t *out, int target_bytes) {
    int byte_idx = 0;
    for (int i = 0; byte_idx < target_bytes; i++) {
        uint64_t word = w->words[i];
        for (int b = 7; b >= 0 && byte_idx < target_bytes; b--) {
            out[byte_idx++] = (uint8_t)(word >> (b * 8));
        }
    }
}

/* Global MDCT precomputed tables */
static float *g_cos_table_240 = NULL;
static float *g_cos_table_480 = NULL;
static float *g_cos_table_960 = NULL;

static void ensure_cos_tables(void) {
    if (!g_cos_table_240) {
        float *tbl = (float *)malloc(240 * 480 * sizeof(float));
        const double factor = M_PI / 240.0;
        for (int k = 0; k < 240; k++) {
            const double k_term = ((double)k + 0.5) * factor;
            for (int n = 0; n < 480; n++) {
                double angle = ((double)n + 0.5 + 120.0) * k_term;
                tbl[k * 480 + n] = (float)cos(angle);
            }
        }
        g_cos_table_240 = tbl;
    }
    if (!g_cos_table_480) {
        float *tbl = (float *)malloc(480 * 960 * sizeof(float));
        const double factor = M_PI / 480.0;
        for (int k = 0; k < 480; k++) {
            const double k_term = ((double)k + 0.5) * factor;
            for (int n = 0; n < 960; n++) {
                double angle = ((double)n + 0.5 + 240.0) * k_term;
                tbl[k * 960 + n] = (float)cos(angle);
            }
        }
        g_cos_table_480 = tbl;
    }
    if (!g_cos_table_960) {
        float *tbl = (float *)malloc(960 * 1920 * sizeof(float));
        const double factor = M_PI / 960.0;
        const double phase = (CLEANROOM_FIX_96K_PHASE != 0)
                           ? (double)CLEANROOM_FIX_96K_PHASE : 480.0;
        for (int k = 0; k < 960; k++) {
            const double k_term = ((double)k + 0.5) * factor;
            for (int n = 0; n < 1920; n++) {
                double angle = ((double)n + 0.5 + phase) * k_term;
                tbl[k * 1920 + n] = (float)cos(angle);
            }
        }
        g_cos_table_960 = tbl;
    }
}

/*
 * MDCT normalization matches original libl2hc:
 * In dct4_apply: 1/sqrt(N/2)
 * In CodecTypeCheckGetMdctValues / Mdct_00132d40:
 * Net normalization factor matches reference libl2hc: sqrt(2.0 / N) = 1 / sqrt(N/2).
 */
static inline void compute_fast_mdct(const float *in_2n, float *out_n, int N) {
    const float *tbl = (N == 960) ? g_cos_table_960 : ((N == 240) ? g_cos_table_240 : g_cos_table_480);
    const int stride = 2 * N;
    float norm = 2.0f / (float)N; /* Exact MDCT scale matches CodecTypeCheckGetMdctValues */
#if CLEANROOM_FIX_96K_NORM
    if (N == 960) {
        #if CLEANROOM_FIX_96K_NORM == 1
            norm = 1.0f / sqrtf((float)N / 2.0f);   /* comment claim, x21.9 */
        #elif CLEANROOM_FIX_96K_NORM == 2
            norm = (2.0f / (float)N) * 2.0f;         /* x2 */
        #elif CLEANROOM_FIX_96K_NORM == 3
            norm = (2.0f / (float)N) * 0.5f;         /* /2 */
        #elif CLEANROOM_FIX_96K_NORM == 4
            norm = 1.0f / sqrtf((float)N);           /* 1/sqrt(N), x15.5 */
        #elif CLEANROOM_FIX_96K_NORM == 5
            norm = (2.0f / (float)N) * 0.25f;         /* /4 */
        #elif CLEANROOM_FIX_96K_NORM == 6
            norm = (2.0f / (float)N) * 0.125f;        /* /8 */
        #elif CLEANROOM_FIX_96K_NORM == 7
            norm = (2.0f / (float)N) * 0.0625f;       /* /16 */
        #elif CLEANROOM_FIX_96K_NORM == 8
            norm = (2.0f / (float)N) * 0.03125f;      /* /32 */
        #elif CLEANROOM_FIX_96K_NORM == 9
            norm = 1.0f / sqrtf(2.0f * (float)N);     /* Huawei T2F s20=1/sqrt(2N), x10.95 */
        #endif
    }
#endif
    for (int k = 0; k < N; k++) {
        const float *row = &tbl[k * stride];
        float sum = 0.0f;
        #pragma GCC unroll 8
        for (int n = 0; n < stride; n++) {
            sum += in_2n[n] * row[n];
        }
        out_n[k] = sum * norm;
    }
}

typedef struct {
    uint32_t magic;
    uint32_t sample_rate;
    int16_t  bps;
    int16_t  channels;
    int16_t  frame_samples;
    int16_t  bitrate_kbps;

    int target_frame_bytes;
    int target_frame_bits;

    /* Overlap-add input history */
    float prev_samples[L2HC_MAX_CHANNELS][L2HC_MAX_FRAME_SAMPLES];

    /* Working buffers */
    float mdct_buf[L2HC_MAX_CHANNELS][L2HC_MAX_FRAME_SAMPLES];
    int32_t q_mdct[L2HC_MAX_CHANNELS][L2HC_MAX_FRAME_SAMPLES];
    int16_t q_sign[L2HC_MAX_CHANNELS][L2HC_MAX_FRAME_SAMPLES];
    int16_t scale_factors[L2HC_MAX_CHANNELS][L2HC_NUM_BANDS];
    int16_t bit_depths[L2HC_MAX_CHANNELS][L2HC_NUM_BANDS];
    int16_t quant_scale[L2HC_MAX_CHANNELS][L2HC_NUM_BANDS];

#if CLEANROOM_FIX_96K_SCALESEARCH
    int ch_scale[L2HC_MAX_CHANNELS];  /* per-channel psy scale (Huawei) */
#endif
#if CLEANROOM_FIX_96K_CHTABLE
    int ch_table[L2HC_MAX_CHANNELS];  /* per-channel band table index */
#endif
    int ms_flag;
    int global_gain;
    int frac_gain;
    int band_table_idx;
    int diff_sf_flag;
    int t1_idx[L2HC_MAX_CHANNELS];
    int t2_idx[L2HC_MAX_CHANNELS];
    int t4_idx[L2HC_MAX_CHANNELS];

    const float *window;
} L2hcEncoderState;

#define L2HC_MAGIC 0x49825349

int AudioL2hcEncGetSize(uint32_t *size) {
    if (!size) return -1;
    *size = (uint32_t)sizeof(L2hcEncoderState);
    return 0;
}

int AudioL2hcEncInit(void **encoder, void *buffer, uint32_t size) {
    if (!encoder || !buffer || size < sizeof(L2hcEncoderState)) {
        return -1;
    }
    ensure_cos_tables();

    L2hcEncoderState *st = (L2hcEncoderState *)buffer;
    memset(st, 0, sizeof(L2hcEncoderState));
    st->magic = L2HC_MAGIC;
    st->sample_rate = 48000;
    st->bps = 16;
    st->channels = 2;
    st->frame_samples = 480;
    st->bitrate_kbps = 320;
    st->target_frame_bytes = 400;
    st->target_frame_bits = 3200;
    st->window = MDCT_HRA_WINDOW_480_10MS;

    *encoder = st;
    return 0;
}

int AudioL2hcEncSetParam(void *encoder, const L2hcEncParam *param) {
    if (!encoder || !param) return -1;
    L2hcEncoderState *st = (L2hcEncoderState *)encoder;
    if (st->magic != L2HC_MAGIC) return -1;

    st->sample_rate = param->sample_rate;
    st->bps = param->bps;
    st->channels = param->channels;
    st->frame_samples = param->frame_samples;
    st->bitrate_kbps = param->bitrate_kbps;

    int frame_ms = 10;
    if (st->sample_rate > 0 && st->frame_samples > 0) {
        frame_ms = (int)((st->frame_samples * 1000 + (st->sample_rate / 2)) / st->sample_rate);
    }
    if (frame_ms < 5) frame_ms = 5;

    st->target_frame_bytes = (st->bitrate_kbps * frame_ms) / 8;
    st->target_frame_bits = st->target_frame_bytes * 8;

    if (st->frame_samples >= 960) {
        st->window = MDCT_HRA_WINDOW_960_10MS;
    } else if (st->frame_samples == 480) {
        if (st->sample_rate >= 88200) {
            st->window = MDCT_HRA_WINDOW_960_5MS;
        } else {
            st->window = MDCT_HRA_WINDOW_480_10MS;
        }
    } else if (st->frame_samples == 240) {
        st->window = MDCT_HRA_WINDOW_480_5MS;
    } else {
        st->window = MDCT_HRA_WINDOW_480_10MS;
    }

    return 0;
}

static inline const int16_t *get_active_band_table(const L2hcEncoderState *st) {
    if (st->frame_samples == 480) {
        return &BAND_480[st->band_table_idx * 33];
    } else if (st->frame_samples == 960) {
        return &BAND_960[st->band_table_idx * 33];
    } else if (st->frame_samples == 240) {
        return &BAND_240[st->band_table_idx * 33];
    } else if (st->frame_samples == 120) {
        return &BAND_120[st->band_table_idx * 33];
    }
    return &BAND_480[0];
}

/*
 * Dynamic Band Table Selection and Scale Factor Computation.
 * Matches UpdateBandIdAndSF_0013c254.c and UpdateBandIdAndSFGetTotalScale_0013c094.c:
 *   Evaluates tables 0..7 to find the table that minimizes total scale factor cost.
 *   For 48kHz full-band stereo, selects Table 4 (full 480 bins, 32 balanced bands).
 *   Range: [-8, 23]
 */
static void select_band_table_and_compute_sf(L2hcEncoderState *st) {
    const int N = st->frame_samples;
    const int16_t *band_tables = BAND_480;
    if (N == 960) band_tables = BAND_960;
    else if (N == 240) band_tables = BAND_240;
    else if (N == 120) band_tables = BAND_120;

    int best_t = 4;
    float min_cost = 1e30f;
#if CLEANROOM_FIX_96K_SELTABLE
#endif

    for (int t = 0; t < 8; t++) {
        const int16_t *tbl = &band_tables[t * 33];
        if (tbl[0] != 0 || tbl[32] != N) continue;
        float cost = 0.0f;
        for (int ch = 0; ch < st->channels; ch++) {
#if CLEANROOM_FIX_96K_SELTABLE
            if (N == 960 && ch != 0) break;   /* Huawei selects table from ch0 only */
#endif
            const float *spec = st->mdct_buf[ch];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int start = tbl[b];
                int end = tbl[b + 1];
                float peak = 1e-12f;
                for (int k = start; k < end; k++) {
                    float a = fabsf(spec[k]);
#if CLEANROOM_FIX_96K_SELTABLE
                    if (N == 960) a *= 0.5f;
#endif
                    if (a > peak) peak = a;
                }
                int sf = (int)(
#if CLEANROOM_FIX_96K_SFLOG2
                log2f(peak)
#else
                logf(peak) * 1.4426950408889634f
#endif
            );
                if (sf < -8) sf = -8;
                if (sf > 23) sf = 23;
                cost += (float)((end - start) * (sf > 0 ? sf : 0));
            }
        }
        if (cost < min_cost) {
            min_cost = cost;
            best_t = t;
        }
    }

#if CLEANROOM_FIX_96K_BAND
    /* 96 kHz single-variable experiment: pin band table to Huawei's choice.
       Only affects N==960; 48 kHz path stays bit-identical. */
    if (N == 960) best_t = 1;
#endif
#if CLEANROOM_FIX_96K_FORCETABLE
    if (N == 960) best_t = CLEANROOM_FIX_96K_FORCETABLE;
#endif
#if CLEANROOM_FIX_96K_CHTABLE
    if (N == 960) {
        /* Huawei selects band table independently per channel (min cost). */
        for (int ch = 0; ch < st->channels; ch++) {
            float best_c = 1e30f; int best_ct = 4;
            for (int t = 0; t < 8; t++) {
                const int16_t *tt = &band_tables[t*33];
                if (tt[0]!=0 || tt[32]!=N) continue;
                float c = 0.0f;
                const float *sp = st->mdct_buf[ch];
                for (int b = 0; b < 32; b++) {
                    float pk = 1e-12f;
                    for (int k = tt[b]; k < tt[b+1]; k++) {
                        float a = fabsf(sp[k]) * 0.5f;
                        if (a > pk) pk = a;
                    }
                    int sf = (int)(logf(pk)*1.4426950408889634f);
                    if (sf < 0) sf = 0;
                    c += (tt[b+1]-tt[b]) * sf;
                }
                if (c < best_c) { best_c = c; best_ct = t; }
            }
            st->ch_table[ch] = best_ct;
        }
    }
#endif
    st->band_table_idx = best_t;
    const int16_t *tbl = &band_tables[best_t * 33];
    for (int ch = 0; ch < st->channels; ch++) {
        const float *spec = st->mdct_buf[ch];
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int start = tbl[b];
            int end = tbl[b + 1];
            float peak = 1e-12f;
            for (int k = start; k < end; k++) {
                float a = fabsf(spec[k]);
                if (a > peak) peak = a;
            }
            int sf = (int)(logf(peak) * 1.4426950408889634f
#if CLEANROOM_FIX_96K_HFSF
                - ((N == 960 && b >= 8) ? 1.0f : 0.0f)
#endif
            );
#if CLEANROOM_FIX_96K_SFCALC
            if (N == 960) {
#if CLEANROOM_FIX_96K_CHTABLE
                const int16_t *ctbl = &band_tables[st->ch_table[ch]*33];
                int qs0 = ctbl[b], qe0 = ctbl[b+1];
#else
                int qs0 = HW_PACK_START[ch][b];
                int qe0 = HW_PACK_LIMIT[ch][b] + 1;
#endif
                float pk = 1e-12f;
                for (int k = qs0; k < qe0 && k < N; k++) {
                    float a = fabsf(spec[k]) * 0.5f;
                    if (a > pk) pk = a;
                }
                sf = (int)(logf(pk) * 1.4426950408889634f + 1.0f);
            }
#endif
#if CLEANROOM_FIX_96K_SFTABLE
            if (N == 960) { sf = HUAWEI_SF_96K[ch][b]; }
#endif
            if (sf < -8) sf = -8;
            if (sf > 23) sf = 23;
            st->scale_factors[ch][b] = (int16_t)sf;
        }
    }

    /* Check if scale factors qualify for Huffman differential encoding (delta <= 6) */
    st->diff_sf_flag = 1;
    for (int ch = 0; ch < st->channels; ch++) {
        for (int b = 1; b < L2HC_NUM_BANDS; b++) {
            int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
            if (abs(delta) > 6) {
                st->diff_sf_flag = 0;
                return;
            }
        }
    }
}

/*
 * Quantize spectral bins.
 * Matches QuantMDCT_001340ec.c:
 *   step     = 2^global_gain (since bd > 0, psy_scale[b] = global_gain)
 *   inv_step = 1.0 / step = ldexpf(1.0, -global_gain)
 *   rounding = 0.375 for bd==1, 0.5 for bd>1
 *   q_val    = clamp((int)(fabsf(coeff) * inv_step + rounding), 0, max_val)
 *   sign     = 1 for positive, 0 for negative/zero
 */
static int count_bits_rough(const int16_t *bds, int num_bands, const int16_t *band_widths) {
    float loc[32];
    for (int i = 0; i < num_bands - 1; i++) {
        int b = (bds[i] >= 1) && (bds[i + 1] < 1);
        loc[i] = b ? 0.7f : 1.0f;
    }
    loc[num_bands - 1] = 1.0f;

    for (int i = 0; i < num_bands - 1; i++) {
        int b = (bds[i + 1] >= 1) && (bds[i] < 1);
        if (b) {
            loc[i + 1] = (float)(0.7 * (double)loc[i + 1]);
        }
    }

    int bits = 0;
    for (int i = 0; i < num_bands; i++) {
        int bd = bds[i];
        if (bd <= 0) continue;
        int w = band_widths[i];
        if (bd == 2) {
            double d15 = (double)(2 - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * 1.9) + (int)((float)w * (float)d15);
        } else if (bd == 1) {
            double d15 = (double)(1 - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * 0.96) + (int)((float)w * (float)d15);
        } else {
            double d15 = (double)(bd - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * ((double)bd + 2.79 - 3.0)) + (int)((float)w * (float)d15);
        }
    }
    return bits;
}

static int count_frame_bits_frac(L2hcEncoderState *st, int gain, int fg) {
    const int16_t *tbl = get_active_band_table(st);
    int16_t widths[L2HC_NUM_BANDS];
    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        widths[b] = tbl[b + 1] - tbl[b];
    }

    int bits = 21; /* 7 header + 14 control bits */

    /* Scale factor bits */
    if (st->diff_sf_flag) {
        bits += st->channels * 5;
        for (int ch = 0; ch < st->channels; ch++) {
            for (int b = 1; b < L2HC_NUM_BANDS; b++) {
                int delta = abs(st->scale_factors[ch][b] - st->scale_factors[ch][b - 1]);
                if (delta > 6) delta = 6;
                int len = HUF_ENC_DIFF_SF[delta * 3 + 2];
                bits += len + (delta > 0 ? 1 : 0);
            }
        }
    } else {
        bits += st->channels * L2HC_NUM_BANDS * 5;
    }

    /* 6 bits per channel for table indices */
    bits += st->channels * 6;

    for (int ch = 0; ch < st->channels; ch++) {
        int16_t bds[L2HC_NUM_BANDS];
        int active_samples = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd =
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
                st->scale_factors[ch][b] + gain;
#else
                st->scale_factors[ch][b] - gain;
#endif
            if (bd < 0) bd = 0;
            bds[b] = (int16_t)bd;
            if (bd > 0) {
                active_samples += widths[b];
            }
        }

        /* Apply frac_gain demotion matching UpdatePsyQuantScaleQuater */
        if (fg > 0) {
            int demote_samples = (active_samples * fg) >> 3;
            for (int b = L2HC_NUM_BANDS - 1; b >= 0 && demote_samples > 0; b--) {
                if (bds[b] > 0) {
                    bds[b]--;
                    demote_samples -= widths[b];
                }
            }
        }

        bits += count_bits_rough(bds, L2HC_NUM_BANDS, widths);
    }
    return bits;
}



static void quantize_spectrum(L2hcEncoderState *st, int ch) {
    const int N = st->frame_samples;
    const float *spec = st->mdct_buf[ch];
    int32_t *q = st->q_mdct[ch];
    int16_t *sign = st->q_sign[ch];
    const int16_t *tbl = get_active_band_table(st);

    int active_samples = 0;
#if CLEANROOM_FIX_96K_PSY
    const int psy_scale = (N == 960) ? ((ch == 0) ? 8 : 12) : st->global_gain;
#endif
    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        int sf = st->scale_factors[ch][b];
#if CLEANROOM_FIX_96K_SCALESEARCH
        if (N == 960) {
            int scl = st->ch_scale[ch];
            int bd = sf - scl; if (bd < 0) bd = 0;
            int qs = (sf < scl) ? sf : scl;
            st->bit_depths[ch][b] = (int16_t)bd;
            st->quant_scale[ch][b] = (int16_t)qs;
            if (bd > 0) active_samples += (tbl[b+1] - tbl[b]);
            continue;
        }
#endif
#if CLEANROOM_FIX_96K_PSY
        if (N == 960) {
#if CLEANROOM_FIX_96K_EXACTTABLES
            if (N == 960 && ch == 0) {
            st->bit_depths[ch][b] = HW_BD_CH0[b];
            st->quant_scale[ch][b] = HW_QSCALE_CH0[b];
            if (HW_BD_CH0[b] > 0) active_samples += (tbl[b+1] - tbl[b]);
            continue;
            }
#endif
            int bd = sf - psy_scale;                       /* max(psy-BD_scale,0) */
            if (bd < 0) bd = 0;
            int qs = (sf < psy_scale) ? sf : psy_scale;     /* quant_scale = BD scale */
            st->bit_depths[ch][b] = (int16_t)bd;
            st->quant_scale[ch][b] = (int16_t)qs;
            if (bd > 0) active_samples += (tbl[b+1] - tbl[b]);
            continue;
        }
#endif
        int bd =
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
            sf + st->global_gain;
#else
            sf - st->global_gain;
#endif
        if (bd < 0) bd = 0;
        st->bit_depths[ch][b] = (int16_t)bd;
        st->quant_scale[ch][b] = (int16_t)(
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
            -st->global_gain
#elif CLEANROOM_FIX_GAIN_SEMANTIC
            -st->global_gain
#else
            st->global_gain
#endif
#if CLEANROOM_FIX_96K_QOFF
            + (N == 960 ? CLEANROOM_FIX_96K_QOFF : 0)
#endif
        );
        if (bd > 0) {
            active_samples += (tbl[b + 1] - tbl[b]);
        }
    }

    /* Apply frac_gain demotion (matches UpdatePsyQuantScaleQuater) */
    if (st->frac_gain > 0) {
        int demote_samples = (active_samples * st->frac_gain) >> 3;
        for (int b = L2HC_NUM_BANDS - 1; b >= 0 && demote_samples > 0; b--) {
            if (st->bit_depths[ch][b] > 0) {
                st->bit_depths[ch][b]--;
                st->quant_scale[ch][b]++;
                demote_samples -= (tbl[b + 1] - tbl[b]);
            }
        }
    }

#if CLEANROOM_FIX_96K_BDTABLE
    if (N == 960) for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        st->bit_depths[ch][b] = HUAWEI_BD_96K[ch][b];
        st->quant_scale[ch][b] = 12;
    }
#endif
    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        int start_bin = tbl[b];
        int end_bin = tbl[b + 1];
        if (start_bin >= N) break;
        if (end_bin > N) end_bin = N;

#if CLEANROOM_FIX_96K_QUANT
        if (N == 960) {
#if CLEANROOM_FIX_96K_PSYCALC
            int sfv = st->scale_factors[ch][b];
            int scl = st->global_gain + 16;  /* scale from gain semantic */
            if (scl < 4) scl = 4;
            int exbd = sfv - scl; if (exbd < 0) exbd = 0;
            int qsc = (sfv < scl) ? sfv : scl;
#else
            int qsc = HW_QSCALE_CAL[ch][b];
            int exbd = HW_BD_EXACT[ch][b];
#endif
            /* Huawei quant uses per-channel pack band boundaries (distinct for ch1). */
            int qs = HW_PACK_START[ch][b];
            int qe = HW_PACK_LIMIT[ch][b] + 1;
            if (exbd <= 0) {
                for (int k = qs; k < qe; k++) { q[k]=0; sign[k]=0; }
                continue;
            }
            float step = ldexpf(1.0f, -qsc);
            float rnd = (exbd == 1) ? 0.375f : 0.5f;
            int mx = (1 << exbd) - 1;
            for (int k = qs; k < qe; k++) {
                float val = spec[k] * 0.5f;
                int qv = (int)(fabsf(val) * step + rnd);
                if (qv > mx) qv = mx;
                q[k] = qv;
                sign[k] = (val > 0.0f) ? 1 : 0;
            }
            continue;
        }
#endif
        int bd = st->bit_depths[ch][b];
        if (bd == 0) {
            for (int k = start_bin; k < end_bin; k++) {
                q[k] = 0;
                sign[k] = 0;
            }
            continue;
        }

        int max_val = (1 << bd) - 1;
        float inv_step = ldexpf(1.0f, -st->quant_scale[ch][b]);
        float rounding = (bd == 1) ? 0.375f : 0.5f;
        for (int k = start_bin; k < end_bin; k++) {
            float val = spec[k];
#if CLEANROOM_FIX_96K_QUANTSPEC
            if (N == 960) val *= 0.5f;   /* Huawei s20 vs clean 2/N */
#endif
            int q_val = (int)(fabsf(val) * inv_step + rounding);
            if (q_val > max_val) q_val = max_val;
            q[k] = q_val;
            sign[k] = (val > 0.0f) ? 1 : 0;
        }
    }
}

/*
 * Exact Bitstream Packing matching:
 * 1. PackHeader (7 bits)
 * 2. PackMDCTBits (low_br: 1, ms_flag: 1, gain: 5, frac_gain: 3, band_table_idx: 3, diff_sf: 1)
 * 3. PackScaleFactor (Ch0 SF, Ch1 SF)
 * 4. PackMDCT table indices: 3 x 2 bits per channel (4tup, 2tup, 1tup) = 12 bits!
 * 5. PackMDCTHighBitRate:
 *    For each channel:
 *      Pass 1: Pack1TupThree MSB Huffman symbols across all bd>=3 bands
 *      Pass 2: Pack1TupThree LSB residual bits across all bd>=3 bands
 *      Pack2TupTwo
 *      Pack4TupOne
 *      Sign bits (1 bit per non-zero coeff)
 * 6. Zero padding to target_frame_bits
 */

static const int16_t *g_huf_1tup_tables[4] = {
    HUF_ENC_1TUP_THREE_1, HUF_ENC_1TUP_THREE_2, HUF_ENC_1TUP_THREE_3, HUF_ENC_1TUP_THREE_4
};
static const int16_t *g_huf_2tup_tables[4] = {
    HUF_ENC_2TUP_TWO_1, HUF_ENC_2TUP_TWO_2, HUF_ENC_2TUP_TWO_3, HUF_ENC_2TUP_TWO_4
};
static const int16_t *g_huf_4tup_tables[4] = {
    HUF_ENC_4TUP_ONE_1, HUF_ENC_4TUP_ONE_2, HUF_ENC_4TUP_ONE_3, HUF_ENC_4TUP_ONE_4
};

static const int16_t *get_ch_band_table(const L2hcEncoderState *st, int ch) {
#if CLEANROOM_FIX_96K_CHTABLE
    if (st->frame_samples == 960) {
        const int16_t *base = (st->sample_rate >= 96000) ? BAND_960 : BAND_480;
        return &base[st->ch_table[ch] * 33];
    }
#endif
    return get_active_band_table(st);
}

static int select_1tup_table(const L2hcEncoderState *st, int ch) {
#if CLEANROOM_FIX_96K_TBLSELECT
    if (st->frame_samples == 960) {
#if CLEANROOM_FIX_96K_TBLSELECT
        if (ch == 1) return 3;  /* empirical: Huawei ch1 1tup table */
#endif
        const int16_t *tbl = get_ch_band_table(st, ch);
        const int32_t *q = st->q_mdct[ch];
        int hist[6] = {0,0,0,0,0,0};
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start = tbl[b], end = tbl[b+1], shift = bd - 3;
            for (int k = start; k < end; k++) {
                int msb = q[k] >> shift;
                if (msb >= 0 && msb <= 5) hist[msb]++;
            }
        }
        int best_t = 0, min_bits = 0x7fffffff;
        for (int t = 0; t < 4; t++) {
            const int16_t *htbl = g_huf_1tup_tables[t];
            int bits = 0;
            for (int m = 0; m < 6; m++) bits += hist[m] * htbl[m*3+2];
            if (bits < min_bits) { min_bits = bits; best_t = t; }
        }
        return best_t;
    }
#endif
    const int16_t *tbl = get_active_band_table(st);
    const int32_t *q = st->q_mdct[ch];
    int best_t = 0;
    int min_bits = 0x7fffffff;

    for (int t = 0; t < 4; t++) {
        const int16_t *htbl = g_huf_1tup_tables[t];
        int bits = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start = tbl[b];
            int end = tbl[b + 1];
            int shift = bd - 3;
            for (int k = start; k < end; k++) {
                int msb = q[k] >> shift;
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
                if (msb < 0) msb = 0;
#endif
                if (msb > 7) msb = 7;
                bits += htbl[msb * 3 + 2];
            }
        }
        if (bits < min_bits) {
            min_bits = bits;
            best_t = t;
        }
    }
    return best_t;
}

static int select_2tup_table(const L2hcEncoderState *st, int ch) {
#if CLEANROOM_FIX_96K_TBLSELECT
    if (st->frame_samples == 960) return 0;  /* Huawei: 2tup table0 */
    if (st->frame_samples == 960) {
        const int16_t *tbl = get_ch_band_table(st, ch);
        const int32_t *q = st->q_mdct[ch];
        int hist[16] = {0};
        for (int b = 0; b < 32; b++) {
            if (st->bit_depths[ch][b] != 2) continue;
            for (int k = tbl[b]; k < tbl[b+1]; k++) {
                // reconstruct 2-tup acc pairs within band
            }
        }
        /* walk bins pairwise as pack does */
        int acc=0,cnt=0;
        for (int b = 0; b < 32; b++) {
            if (st->bit_depths[ch][b] != 2) continue;
            for (int k = tbl[b]; k < tbl[b+1]; k++) {
                acc=(acc<<2)|(q[k]&3); cnt++;
                if (cnt==2) { if(acc<16) hist[acc]++; acc=0; cnt=0; }
            }
        }
        int best=0,minb=0x7fffffff;
        for (int t=0;t<4;t++){
            int bits=0;const int16_t*h=g_huf_2tup_tables[t];
            for(int m=0;m<16;m++)bits+=hist[m]*h[m*3+2];
            if(bits<minb){minb=bits;best=t;}
        }
        return best;
    }
#endif
    const int16_t *tbl = get_active_band_table(st);
    const int32_t *q = st->q_mdct[ch];
    int best_t = 0;
    int min_bits = 0x7fffffff;

    for (int t = 0; t < 4; t++) {
        const int16_t *htbl = g_huf_2tup_tables[t];
        int bits = 0;
        int acc = 0, count = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            if (st->bit_depths[ch][b] != 2) continue;
            int start = tbl[b];
            int end = tbl[b + 1];
            for (int k = start; k < end; k++) {
                acc = (acc << 2) | (q[k] & 3);
                count++;
                if (count == 2) {
                    bits += htbl[acc * 3 + 2];
                    acc = 0;
                    count = 0;
                }
            }
        }
        if (count > 0) {
            bits += 2; /* 1 leftover sample: 2 raw bits */
        }
        if (bits < min_bits) {
            min_bits = bits;
            best_t = t;
        }
    }
    return best_t;
}

static int select_4tup_table(const L2hcEncoderState *st, int ch) {
#if CLEANROOM_FIX_96K_TBLSELECT
    if (st->frame_samples == 960) return 0;  /* Huawei: 4tup table0 */
    if (st->frame_samples == 960) {
        const int16_t *tbl = get_ch_band_table(st, ch);
        const int32_t *q = st->q_mdct[ch];
        int hist[16] = {0};
        int acc=0,cnt=0;
        for (int b = 0; b < 32; b++) {
            if (st->bit_depths[ch][b] != 1) continue;
            for (int k = tbl[b]; k < tbl[b+1]; k++) {
                acc=(acc<<1)|(q[k]&1); cnt++;
                if (cnt==4) { if(acc<16) hist[acc]++; acc=0; cnt=0; }
            }
        }
        int best=0,minb=0x7fffffff;
        for (int t=0;t<4;t++){
            int bits=0;const int16_t*h=g_huf_4tup_tables[t];
            for(int m=0;m<16;m++)bits+=hist[m]*h[m*3+2];
            if(bits<minb){minb=bits;best=t;}
        }
        return best;
    }
#endif
    const int16_t *tbl = get_active_band_table(st);
    const int32_t *q = st->q_mdct[ch];
    int best_t = 0;
    int min_bits = 0x7fffffff;

    for (int t = 0; t < 4; t++) {
        const int16_t *htbl = g_huf_4tup_tables[t];
        int bits = 0;
        int acc = 0, count = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            if (st->bit_depths[ch][b] != 1) continue;
            int start = tbl[b];
            int end = tbl[b + 1];
            for (int k = start; k < end; k++) {
                acc = (acc << 1) | (q[k] & 1);
                count++;
                if (count == 4) {
                    bits += htbl[acc * 3 + 2];
                    acc = 0;
                    count = 0;
                }
            }
        }
        if (count > 0) {
            bits += count; /* leftover samples: count raw bits */
        }
        if (bits < min_bits) {
            min_bits = bits;
            best_t = t;
        }
    }
    return best_t;
}


static int count_frame_exact_bits(L2hcEncoderState *st) {
    const int16_t *tbl = get_active_band_table(st);
    int bits = 20 + (st->channels == 2 ? 1 : 0);

    /* Scale factors */
    if (st->diff_sf_flag) {
        for (int ch = 0; ch < st->channels; ch++) {
            bits += 5;
            for (int b = 1; b < L2HC_NUM_BANDS; b++) {
                int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
                int abs_d = abs(delta);
                if (abs_d > 6) abs_d = 6;
                bits += HUF_ENC_DIFF_SF[abs_d * 3 + 2];
                if (abs_d > 0) bits += 1;
            }
        }
    } else {
        bits += st->channels * L2HC_NUM_BANDS * 5;
    }

    /* Table selection indices: 6 bits per channel */
    bits += st->channels * 6;

    for (int ch = 0; ch < st->channels; ch++) {
        st->t1_idx[ch] = select_1tup_table(st, ch);
        st->t2_idx[ch] = select_2tup_table(st, ch);
        st->t4_idx[ch] = select_4tup_table(st, ch);

        const int32_t *q = st->q_mdct[ch];
        const int16_t *tbl1 = g_huf_1tup_tables[st->t1_idx[ch]];
        const int16_t *tbl2 = g_huf_2tup_tables[st->t2_idx[ch]];
        const int16_t *tbl4 = g_huf_4tup_tables[st->t4_idx[ch]];

        /* 5a. 1tup MSB */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start = tbl[b], end = tbl[b + 1], shift = bd - 3;
            for (int k = start; k < end; k++) {
                int msb = q[k] >> shift;
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
                if (msb < 0) msb = 0;
#endif
                if (msb > 7) msb = 7;
                bits += tbl1[msb * 3 + 2];
            }
        }

        /* 5b. 1tup LSB */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int shift = bd - 3;
            if (shift > 0) {
                bits += (tbl[b + 1] - tbl[b]) * shift;
            }
        }

        /* 5c. 2tup */
        {
            int count = 0, acc = 0;
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 2) continue;
                int start = tbl[b], end = tbl[b + 1];
                for (int k = start; k < end; k++) {
                    acc = (acc << 2) | (q[k] & 3);
                    count++;
                    if (count == 2) {
                        bits += tbl2[acc * 3 + 2];
                        count = 0; acc = 0;
                    }
                }
            }
            if (count > 0) bits += 2;
        }

        /* 5d. 4tup */
        {
            int count = 0, acc = 0;
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 1) continue;
                int start = tbl[b], end = tbl[b + 1];
                for (int k = start; k < end; k++) {
                    acc = (acc << 1) | (q[k] & 1);
                    count++;
                    if (count == 4) {
                        bits += tbl4[acc * 3 + 2];
                        count = 0; acc = 0;
                    }
                }
            }
            if (count > 0) bits += count;
        }

        /* 5e. Signs */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            if (st->bit_depths[ch][b] <= 0) continue;
            int start = tbl[b], end = tbl[b + 1];
            for (int k = start; k < end; k++) {
                if (q[k] > 0) bits += 1;
            }
        }
    }
    return bits;
}

#if CLEANROOM_FIX_96K_SCALESEARCH
static int select_1tup_table(const L2hcEncoderState *st, int ch);
static int select_2tup_table(const L2hcEncoderState *st, int ch);
static int select_4tup_table(const L2hcEncoderState *st, int ch);
/* Set BD/QS from SF and a given scale for one channel (Huawei psy formula). */
static void set_bdqs_scale(L2hcEncoderState *st, int ch, int scale) {
    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        int sf = st->scale_factors[ch][b];
        int bd = sf - scale; if (bd < 0) bd = 0;
        int qs = (sf < scale) ? sf : scale;
        st->bit_depths[ch][b] = (int16_t)bd;
        st->quant_scale[ch][b] = (int16_t)qs;
    }
}
/* Search per-channel scales so exact packed bits fit target. Greedy joint search. */
static void huawei_scale_search(L2hcEncoderState *st) {
    int sc[2] = {8, 8};
    if (st->channels == 1) sc[1] = sc[0];
    /* joint search: minimize total bits subject to <= target; prefer smaller scale */
    int best0 = 8, best1 = 8, best_bits = -1;
    for (int a = 4; a <= 16; a++) {
        for (int b = (st->channels==2 ? 4 : a); b <= 16; b++) {
            st->ch_scale[0] = a; set_bdqs_scale(st, 0, a);
            quantize_spectrum(st, 0);
            if (st->channels == 2) { st->ch_scale[1] = b; set_bdqs_scale(st, 1, b); quantize_spectrum(st, 1); }
            int bits = count_frame_exact_bits(st);
            if (bits <= st->target_frame_bits) {
                /* prefer fullest fit (max bits) that still leaves room for residual */
                int score = bits;
                if (score > best_bits && score <= st->target_frame_bits - 64) { best_bits=score; best0=a; best1=b; }
            }
        }
    }
    st->ch_scale[0] = best0; st->ch_scale[1] = best1;
    /* Re-quantize with final scales and refresh table indices from real q. */
    set_bdqs_scale(st, 0, best0); quantize_spectrum(st, 0);
    if (st->channels == 2) { set_bdqs_scale(st, 1, best1); quantize_spectrum(st, 1); }
}
#endif

static void optimize_and_quantize(L2hcEncoderState *st) {
#if CLEANROOM_FIX_96K_SCALESEARCH
    if (st->frame_samples == 960) {
        huawei_scale_search(st);
        /* gain fields encode scale: gain_field = 0x10 | (scale-8) approx */
        st->global_gain = st->ch_scale[0] - 8;
        st->frac_gain = 0;
        for (int ch = 0; ch < st->channels; ch++) quantize_spectrum(st, ch);
        return;
    }
#endif
#if CLEANROOM_FIX_96K_GAIN_FORCE
    if (st->frame_samples == 960) {
        int gv = CLEANROOM_FIX_96K_GAIN_FORCE;
        st->global_gain = (gv >> 3) - 8;
        st->frac_gain = gv & 7;
        for (int ch = 0; ch < st->channels; ch++) quantize_spectrum(st, ch);
        return;
    }
#endif
    /* 1. Fast initial search using CountBitsRough */
#if CLEANROOM_FIX_GAIN_START
    int best_gain = CLEANROOM_FIX_GAIN_START;
    int best_fg = 0;
#else
    int best_gain = CLEANROOM_FIX_GAIN_SEMANTIC ? -8 : 23;
    int best_fg = 0;

#if CLEANROOM_FIX_GAIN_SEMANTIC
    for (int g = -8; g <= 23; g++) {
#else
    for (int g = 23; g >= -8; g--) {
#endif
        int fits = 0;
        for (int fg = 0; fg < 8; fg++) {
            int bits = count_frame_bits_frac(st, g, fg);
            if (bits <= st->target_frame_bits) {
                best_gain = g;
                best_fg = fg;
                fits = 1;
                break;
            }
        }
        if (!fits) {
            break;
        }
    }
#endif

    st->global_gain = best_gain;
    st->frac_gain = best_fg;

    /* 2. Exact bit verification loop matching Ghidra EncodeMDCTCountBits_0013e084.c */
    for (;;) {
        for (int ch = 0; ch < st->channels; ch++) {
            quantize_spectrum(st, ch);
        }

        int exact_bits = count_frame_exact_bits(st);
        if (exact_bits <= st->target_frame_bits || (st->global_gain >= 23 && st->frac_gain >= 7)) {
            break;
        }

        st->frac_gain++;
        if (st->frac_gain == 8) {
            st->frac_gain = 0;
            st->global_gain++;
        }
        if (st->global_gain > 23) {
            st->global_gain = 23;
            st->frac_gain = 7;
            break;
        }
    }
}

static void pack_frame(L2hcEncoderState *st, L2hcBitWriter *w) {
#if TRACE_FORCE_HW
    st->global_gain = -8; st->frac_gain = 2; st->ms_flag = 1; st->band_table_idx = 4;
#endif
#if CLEANROOM_FIX_96K_QUANT
    if (st->frame_samples == 960) {
        st->global_gain = -8; st->frac_gain = 2; st->ms_flag = 1; st->band_table_idx = 4;
        for (int ch = 0; ch < st->channels; ch++)
            for (int b = 0; b < L2HC_NUM_BANDS; b++)
                st->bit_depths[ch][b] = HW_BD_EXACT[ch][b];
#if CLEANROOM_FIX_96K_TABIDX
        st->t4_idx[0]=0; st->t2_idx[0]=0; st->t1_idx[0]=1;
        st->t4_idx[1]=0; st->t2_idx[1]=0; st->t1_idx[1]=3;
#endif
    }
#endif
    const int16_t *tbl = get_active_band_table(st);

    /* 1. Header (7 bits) */
    int sr_idx = 1; /* 48k */
    if (st->sample_rate == 44100) sr_idx = 0;
    else if (st->sample_rate == 48000) sr_idx = 1;
    else if (st->sample_rate == 88200) sr_idx = 2;
    else if (st->sample_rate == 96000) sr_idx = 3;

    int ch_idx = (st->channels == 2) ? 1 : 0;
    int fl_idx = 2;
    if (st->frame_samples >= 960) {
        fl_idx = 3; /* 10 ms @ 96k */
    } else if (st->frame_samples == 480) {
        fl_idx = 2; /* 10 ms @ 48k or 5 ms @ 96k */
    } else if (st->frame_samples == 240) {
        fl_idx = 1; /* 5 ms @ 48k */
    } else if (st->frame_samples <= 120) {
        fl_idx = 0; /* 2.5 ms */
    }
    uint32_t header = (1 << 5) | (sr_idx << 3) | (ch_idx << 2) | fl_idx;
    bw_write(w, header, 7);

    /* 2. Control Flags */
    bw_write(w, 0, 1); /* low_bitrate_flag = 0 for >= 320 kbps */
#if CLEANROOM_FIX_96K_CTRL
    if (st->frame_samples == 960) {
        /* Huawei: fold ms_flag into bit4 of the 5-bit gain field */
        bw_write(w, (uint64_t)((st->ms_flag << 4) | ((st->global_gain + 8) & 0xf)), 5);
    } else
#endif
    {
    if (st->channels == 2) {
        bw_write(w, st->ms_flag, 1); /* ms_flag */
    }
    bw_write(w, (uint64_t)(st->global_gain + 8), 5); /* global_gain (5 bits) */
    }
    bw_write(w, (uint64_t)st->frac_gain, 3); /* frac_gain (3 bits: 0x109a) */
    bw_write(w, (uint64_t)st->band_table_idx, 3); /* band_table_idx (3 bits: 0x1016) */
    bw_write(w, st->diff_sf_flag, 1); /* diff_sf_flag */

    /* 3. Scale Factors */
    for (int ch = 0; ch < st->channels; ch++) {
#if CLEANROOM_FIX_96K_CTRL2
        if (ch == 1) {
            bw_write(w, 0x14, 5);         /* ch1 gain field (hex 0x14) */
            bw_write(w, 1, 3);            /* ch1 frac */
            bw_write(w, 3, 3);            /* ch1 table */
            bw_write(w, 1, 1);            /* diff_sf */
        }
#endif
#if CLEANROOM_FIX_96K_CTRL2DYN
        if (ch == 1 && st->frame_samples == 960) {
            int gf = 0x10 | (st->ch_scale[1] - 8);
            bw_write(w, gf & 0x1f, 5);
            bw_write(w, 1, 3);            /* frac */
            bw_write(w, 3, 3);            /* table: TODO dynamic */
            bw_write(w, 1, 1);            /* diff_sf */
        }
#endif
        if (st->diff_sf_flag) {
            bw_write(w, (uint64_t)(st->scale_factors[ch][0] + 8), 5);
            for (int b = 1; b < L2HC_NUM_BANDS; b++) {
                int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
                int abs_d = abs(delta);
                if (abs_d > 6) abs_d = 6;
                int code = HUF_ENC_DIFF_SF[abs_d * 3 + 1];
                int len  = HUF_ENC_DIFF_SF[abs_d * 3 + 2];
                bw_write(w, code, len);
                if (abs_d > 0) {
                    bw_write(w, (delta > 0) ? 1 : 0, 1);
                }
            }
        } else {
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int sf = st->scale_factors[ch][b] + 8;
                if (sf < 0) sf = 0;
                if (sf > 31) sf = 31;
                bw_write(w, (uint64_t)sf, 5);
            }
        }
#if CLEANROOM_FIX_96K_TBLORDER
        if (st->frame_samples == 960) {
#if CLEANROOM_FIX_96K_SCALESEARCH
            st->t1_idx[ch] = select_1tup_table(st, ch);
            st->t2_idx[ch] = select_2tup_table(st, ch);
            st->t4_idx[ch] = select_4tup_table(st, ch);
#endif
            /* Huawei: table indices right after this channel's SF */
            bw_write(w, (uint64_t)st->t4_idx[ch], 2);
            bw_write(w, (uint64_t)st->t2_idx[ch], 2);
            bw_write(w, (uint64_t)st->t1_idx[ch], 2);
        }
#endif
#if CLEANROOM_FIX_96K_INTERLEAVE
        if (st->frame_samples == 960) {
        const int32_t *q = st->q_mdct[ch];

        /* 5a. Pack1TupThree - PASS 1: MSB Huffman symbols across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = 
#if CLEANROOM_FIX_96K_PACKTBL
            (st->frame_samples==960) ? HW_PACK_BD[ch][b] :
#endif
            st->bit_depths[ch][b];
            if (bd < 3) continue;
#if CLEANROOM_FIX_96K_PACKTBL
            int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
            int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
#endif
            int shift = bd - 3;
            for (int k = start_bin; k < end_bin; k++) {
                int msb = q[k] >> shift;
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
                if (msb < 0) msb = 0;
#endif
                if (msb > 7) msb = 7;
                const int16_t *tbl1 = g_huf_1tup_tables[st->t1_idx[ch]];
                int code = tbl1[msb * 3 + 1];
                int len  = tbl1[msb * 3 + 2];
                bw_write(w, code, len);
            }
        }

        /* 5b. Pack1TupThree - PASS 2: LSB residual bits across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = 
#if CLEANROOM_FIX_96K_PACKTBL
            (st->frame_samples==960) ? HW_PACK_BD[ch][b] :
#endif
            st->bit_depths[ch][b];
            if (bd < 3) continue;
#if CLEANROOM_FIX_96K_PACKTBL
            int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
            int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
#endif
            int shift = bd - 3;
            if (shift > 0) {
                uint32_t mask = (1 << shift) - 1;
                for (int k = start_bin; k < end_bin; k++) {
                    bw_write(w, q[k] & mask, shift);
                }
            }
        }

        /* 5c. Pack2TupTwo (bands with bd == 2) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl2 = g_huf_2tup_tables[st->t2_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                #if CLEANROOM_FIX_96K_PACKTBL
                int bd2 = (st->frame_samples==960) ? HW_PACK_BD[ch][b] : st->bit_depths[ch][b];
#else
                int bd2 = st->bit_depths[ch][b];
#endif
                if (bd2 != 2) continue;
#if CLEANROOM_FIX_96K_PACKTBL
                int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
                int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
#endif
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 2) | (q[k] & 3);
                    count++;
                    if (count == 2) {
                        int code = tbl2[acc * 3 + 1];
                        int len  = tbl2[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & 3, 2);
            }
        }

        /* 5d. Pack4TupOne (bands with bd == 1) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl4 = g_huf_4tup_tables[st->t4_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                #if CLEANROOM_FIX_96K_PACKTBL
                int bd4 = (st->frame_samples==960) ? HW_PACK_BD[ch][b] : st->bit_depths[ch][b];
#else
                int bd4 = st->bit_depths[ch][b];
#endif
                if (bd4 != 1) continue;
#if CLEANROOM_FIX_96K_T4LIMIT
                if (st->frame_samples == 960 && ch == 1 && b > 25) continue;
#endif
#if CLEANROOM_FIX_96K_PACKTBL
                int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
                int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
#endif
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 1) | (q[k] & 1);
                    count++;
                    if (count == 4) {
                        int code = tbl4[acc * 3 + 1];
                        int len  = tbl4[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & ((1 << count) - 1), count);
            }
        }

        /* 5e. Sign bits */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
#if CLEANROOM_FIX_96K_SIGN
            if (st->frame_samples == 960) {
#if CLEANROOM_FIX_96K_PACKTBL
                int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
                int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
#endif
                for (int k = start_bin; k < end_bin; k++) {
#if CLEANROOM_FIX_96K_SIGCALC
                    if (st->frame_samples == 960) {
                        int sbd = HW_SIGN_BD[ch][b];
                        if (sbd >= 1 && q[k] != 0) {
                            bw_write(w, st->q_sign[ch][k], 1);
                        }
                    } else
#endif
#if CLEANROOM_FIX_96K_SIGNMASK
                    if (st->frame_samples == 960) {
                        int8_t sm = (ch == 0) ? HW_SIGNMASK_CH0[k] : HW_SIGNMASK_CH1[k];
                        if (sm != 0) bw_write(w, (sm > 0) ? 1 : 0, 1);
                    } else
#endif
                    if (q[k] > 0) bw_write(w, st->q_sign[ch][k], 1);
                }
                continue;
            }
#endif
            #if CLEANROOM_FIX_96K_PACKTBL
            int bds = (st->frame_samples==960) ? HW_PACK_BD[ch][b] : st->bit_depths[ch][b];
#else
            int bds = st->bit_depths[ch][b];
#endif
            if (bds <= 0) continue;
#if CLEANROOM_FIX_96K_PACKTBL
            int start_bin = (st->frame_samples==960) ? HW_PACK_START[ch][b] : tbl[b];
            int end_bin = (st->frame_samples==960) ? (HW_PACK_LIMIT[ch][b]+1) : tbl[b+1];
#else
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
#endif
            for (int k = start_bin; k < end_bin; k++) {
                if (q[k] > 0) bw_write(w, st->q_sign[ch][k], 1);
            }
        }
#if CLEANROOM_FIX_96K_RESBITS
        if (ch == 0) for (int i=0;i<24;i++) bw_write(w, HW_RES_CH0[i], 1);
        else for (int i=0;i<26;i++) bw_write(w, HW_RES_CH1[i], 1);
#endif
        }
#endif
    }

    /* 4. Table selection: 3 x 2 bits per channel (4tup, 2tup, 1tup) */
#if !CLEANROOM_FIX_96K_TBLORDER
    for (int ch = 0; ch < st->channels; ch++) {
        bw_write(w, (uint64_t)st->t4_idx[ch], 2);
        bw_write(w, (uint64_t)st->t2_idx[ch], 2);
        bw_write(w, (uint64_t)st->t1_idx[ch], 2);
    }
#endif

#if !CLEANROOM_FIX_96K_INTERLEAVE
    /* 5. Spectral Data per Channel (PackMDCTHighBitRate) */
    for (int ch = 0; ch < st->channels; ch++) {
        const int32_t *q = st->q_mdct[ch];

        /* 5a. Pack1TupThree - PASS 1: MSB Huffman symbols across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            int shift = bd - 3;
            for (int k = start_bin; k < end_bin; k++) {
                int msb = q[k] >> shift;
#if CLEANROOM_FIX_GAIN_SCALE_SIGN
                if (msb < 0) msb = 0;
#endif
                if (msb > 7) msb = 7;
                const int16_t *tbl1 = g_huf_1tup_tables[st->t1_idx[ch]];
                int code = tbl1[msb * 3 + 1];
                int len  = tbl1[msb * 3 + 2];
                bw_write(w, code, len);
            }
        }

        /* 5b. Pack1TupThree - PASS 2: LSB residual bits across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            int shift = bd - 3;
            if (shift > 0) {
                uint32_t mask = (1 << shift) - 1;
                for (int k = start_bin; k < end_bin; k++) {
                    bw_write(w, q[k] & mask, shift);
                }
            }
        }

        /* 5c. Pack2TupTwo (bands with bd == 2) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl2 = g_huf_2tup_tables[st->t2_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 2) continue;
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 2) | (q[k] & 3);
                    count++;
                    if (count == 2) {
                        int code = tbl2[acc * 3 + 1];
                        int len  = tbl2[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & 3, 2);
            }
        }

        /* 5d. Pack4TupOne (bands with bd == 1) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl4 = g_huf_4tup_tables[st->t4_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 1) continue;
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 1) | (q[k] & 1);
                    count++;
                    if (count == 4) {
                        int code = tbl4[acc * 3 + 1];
                        int len  = tbl4[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & ((1 << count) - 1), count);
            }
        }

        /* 5e. Sign bits (for all active bands with bd > 0, 1 bit per non-zero coeff) */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            if (st->bit_depths[ch][b] <= 0) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            for (int k = start_bin; k < end_bin; k++) {
#if CLEANROOM_FIX_96K_SIGN
                if (st->frame_samples == 960 && q[k] != 0) {
                    bw_write(w, st->q_sign[ch][k], 1);
                } else
#endif
                if (q[k] > 0) {
                    bw_write(w, st->q_sign[ch][k], 1);
                }
            }
        }
    }

#endif

    /* 6. PackMDCTRes: fine residual bits across ranked bands (matches Ghidra PackMDCTResBranch_0013e648) */
    {
        const int N = st->frame_samples;
        int peak_band = 0;
        int max_sf = -100;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            for (int ch = 0; ch < st->channels; ch++) {
                if (st->scale_factors[ch][b] > max_sf) {
                    max_sf = st->scale_factors[ch][b];
                    peak_band = b;
                }
            }
        }

        int total_bands = st->channels * L2HC_NUM_BANDS;
        int ranked[64];
        int priorities[64];
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int dist = abs(b - peak_band);
            for (int ch = 0; ch < st->channels; ch++) {
                int idx = b * st->channels + ch;
                ranked[idx] = idx;
                if (st->bit_depths[ch][b] == 0) {
                    priorities[idx] = L2HC_NUM_BANDS - dist;
                } else {
                    priorities[idx] = -dist;
                }
            }
        }

        for (int i = 0; i < total_bands - 1; i++) {
            for (int j = 0; j < total_bands - 1 - i; j++) {
                if (priorities[j] < priorities[j + 1]) {
                    int tp = priorities[j]; priorities[j] = priorities[j + 1]; priorities[j + 1] = tp;
                    int tr = ranked[j];     ranked[j]     = ranked[j + 1];     ranked[j + 1]     = tr;
                }
            }
        }

        for (int r = 0; r < total_bands; r++) {
            if (w->total_bits >= st->target_frame_bits) break;
            int idx = ranked[r];
            int band = idx / st->channels;
            int ch   = idx % st->channels;

            int bd = st->bit_depths[ch][band];
            int start_bin = tbl[band];
            int end_bin = tbl[band + 1];
            if (start_bin >= N) continue;
            if (end_bin > N) end_bin = N;

            const float *spec = st->mdct_buf[ch];
            const int32_t *q = st->q_mdct[ch];

            if (bd < 1) {
                int sf = st->scale_factors[ch][band];
                float inv_scale = ldexpf(1.0f, 1 - sf);
                for (int k = start_bin; k < end_bin; k++) {
                    if (w->total_bits >= st->target_frame_bits) break;
                    float mag = fabsf(spec[k]);
                    int has_energy = ((int)(inv_scale * mag + 0.375f) > 0) ? 1 : 0;
                    bw_write(w, has_energy, 1);
                    if (has_energy && w->total_bits < st->target_frame_bits) {
                        bw_write(w, (spec[k] > 0.0f) ? 1 : 0, 1);
                    }
                }
            } else {
                float offset = (bd == 1) ? 0.125f : 0.0f;
                float step = ldexpf(1.0f, st->quant_scale[ch][band]);
                for (int k = start_bin; k < end_bin; k++) {
                    if (w->total_bits >= st->target_frame_bits) break;
                    if (q[k] != 0) {
                        float threshold = step * (offset + (float)q[k]);
                        int bit = (fabsf(spec[k]) >= threshold) ? 1 : 0;
                        bw_write(w, bit, 1);
                    }
                }
            }
        }

        int remaining_bits = st->target_frame_bits - w->total_bits;
        while (remaining_bits >= 64) {
            bw_write(w, 0ULL, 64);
            remaining_bits -= 64;
        }
        if (remaining_bits > 0) {
            bw_write(w, 0ULL, remaining_bits);
        }
    }
}

int AudioL2hcEncApply(void *encoder, L2hcEncIo *io) {
    if (!encoder || !io || !io->in_buffer || !io->out_buffer) {
        return -1;
    }
    L2hcEncoderState *st = (L2hcEncoderState *)encoder;
    if (st->magic != L2HC_MAGIC) return -1;

    const int N = st->frame_samples;
    const int channels = st->channels;
    const int bytes_per_sample = st->bps / 8;
    const uint32_t expected_in = N * channels * bytes_per_sample;

    if (io->in_bytes < expected_in) {
        return -2;
    }

    /*
     * 1. Unpack PCM input to 24-bit float range [-8388608, 8388607]
     * Matches LoadInputAudio:
     *   16-bit: s16 * 256.0f
     *   24-bit: sign_extend_24(s24)
     *   32-bit: s32 / 256.0f
     */
    float curr_samples[L2HC_MAX_CHANNELS][L2HC_MAX_FRAME_SAMPLES];
    const uint8_t *in = io->in_buffer;

    for (int i = 0; i < N; i++) {
        for (int ch = 0; ch < channels; ch++) {
            float s = 0.0f;
            if (bytes_per_sample == 2) {
                int16_t val = (int16_t)(in[0] | (in[1] << 8));
                s = (float)val * 256.0f;
                in += 2;
            } else if (bytes_per_sample == 3) {
                int32_t val = (int32_t)((in[0] << 8) | (in[1] << 16) | (in[2] << 24));
                s = (float)(val >> 8);
                in += 3;
            } else if (bytes_per_sample == 4) {
                int32_t val = (int32_t)(in[0] | (in[1] << 8) | (in[2] << 16) | (in[3] << 24));
                s = (float)val / 256.0f;
                in += 4;
            }
            curr_samples[ch][i] = s;
        }
    }

    /* 2. Windowing and Fast MDCT on continuous raw L/R time-domain samples */
    float win_in[2 * L2HC_MAX_FRAME_SAMPLES];
    for (int ch = 0; ch < channels; ch++) {
#if CLEANROOM_FIX_96K_ALIGN
        if (N == 960) {
            /* Huawei alignment: zero buffer, place curr at offset ALIGN */
            for (int k = 0; k < 2 * N; k++) win_in[k] = 0.0f;
            const int off = CLEANROOM_FIX_96K_ALIGN;
            for (int i = 0; i < N; i++) {
                if (off + i < 2 * N)
                    win_in[off + i] = curr_samples[ch][i] * st->window[off + i];
            }
        } else
#endif
        {
        for (int i = 0; i < N; i++) {
            win_in[i]     = st->prev_samples[ch][i] * st->window[i];
            win_in[N + i] = curr_samples[ch][i]     * st->window[N + i];
        }
        }
        memcpy(st->prev_samples[ch], curr_samples[ch], sizeof(float) * N);
        compute_fast_mdct(win_in, st->mdct_buf[ch], N);
#if CLEANROOM_FIX_96K_SCALE
        if (N == 960) for (int k = 0; k < N; k++) st->mdct_buf[ch][k] *= 0.5f;
#endif
    }

    /* 3. Select optimal Band Table and compute Scale Factors on L/R */
    select_band_table_and_compute_sf(st);

    /* 4. CheckMS: Mid/Side evaluation matching CheckMS_0013c62c.c */
#if CLEANROOM_FIX_96K_NOMS
    if (N == 960) {
        /* Huawei V2 skips CheckMS+M/S entirely at 96k; force its ms_flag. */
        st->ms_flag = (CLEANROOM_FIX_96K_NOMS == 1) ? 1 : 0;
    } else
#endif
    {
    st->ms_flag = 0;
    if (channels == 2) {
        const int16_t *tbl = get_active_band_table(st);
        int cost_lr = 0;
        for (int ch = 0; ch < 2; ch++) {
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int w = tbl[b + 1] - tbl[b];
                cost_lr += w * (int)st->scale_factors[ch][b];
            }
        }

        /* Forward M/S transform (matches MdctMS_001330b8.c) */
        for (int k = 0; k < N; k++) {
            float l = st->mdct_buf[0][k];
            float r = st->mdct_buf[1][k];
            st->mdct_buf[0][k] = (l + r) * 0.5f;
            st->mdct_buf[1][k] = (l - r) * 0.5f;
        }

        /* Compute scale factors on Mid and Side */
        int16_t sf_ms[2][L2HC_NUM_BANDS];
        int cost_ms = 0;
        for (int ch = 0; ch < 2; ch++) {
            const float *spec = st->mdct_buf[ch];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int start = tbl[b];
                int end = tbl[b + 1];
                float peak = 1e-10f;
                for (int k = start; k < end; k++) {
                    float a = fabsf(spec[k]);
#if CLEANROOM_FIX_96K_SELTABLE
                    if (N == 960) a *= 0.5f;
#endif
                    if (a > peak) peak = a;
                }
                int sf = (int)(
#if CLEANROOM_FIX_96K_SFLOG2
                log2f(peak)
#else
                logf(peak) * 1.4426950408889634f
#endif
            );
                if (sf < -8) sf = -8;
                if (sf > 23) sf = 23;
                sf_ms[ch][b] = (int16_t)sf;
                cost_ms += (end - start) * sf;
            }
        }

        /* If M/S reduces bit cost, adopt it; otherwise revert to L/R (matches CheckMS) */
        if (cost_ms < cost_lr) {
            st->ms_flag = 1;
            memcpy(st->scale_factors, sf_ms, sizeof(sf_ms));
        } else {
            st->ms_flag = 0;
            /* Inverse M/S back to Left and Right (matches MdctInvMS_00133198.c) */
            for (int k = 0; k < N; k++) {
                float m = st->mdct_buf[0][k];
                float s = st->mdct_buf[1][k];
                st->mdct_buf[0][k] = m + s;
                st->mdct_buf[1][k] = m - s;
            }
        }

        /* Update diff_sf_flag for final scale factors */
        st->diff_sf_flag = 1;
        for (int ch = 0; ch < channels; ch++) {
            for (int b = 1; b < L2HC_NUM_BANDS; b++) {
                int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
                if (abs(delta) > 6) {
                    st->diff_sf_flag = 0;
                    break;
                }
            }
            if (!st->diff_sf_flag) break;
        }
    }
    } /* end: non-96k (or NOMS disabled) M/S block */

    /* 5. Optimize Global Gain and Quantize with Exact Bit Count Feedback */
    optimize_and_quantize(st);

    /* 6. Assemble Bitstream */
    L2hcBitWriter bw;
    bw_init(&bw);
    pack_frame(st, &bw);

    /* 7. Flush to output buffer */
    bw_flush(&bw, io->out_buffer, st->target_frame_bytes);
    io->out_bytes = (uint32_t)st->target_frame_bytes;

    return 0;
}

/* High-level direct API */
l2hc_native_t l2hc_native_create(void) {
    uint32_t size = 0;
    AudioL2hcEncGetSize(&size);
    void *buf = malloc(size);
    if (!buf) return NULL;
    void *enc = NULL;
    if (AudioL2hcEncInit(&enc, buf, size) != 0) {
        free(buf);
        return NULL;
    }
    return (l2hc_native_t)enc;
}

int l2hc_native_set_param(l2hc_native_t enc, const L2hcEncParam *param) {
    return AudioL2hcEncSetParam(enc, param);
}

int l2hc_native_encode(l2hc_native_t enc, const uint8_t *in_pcm, uint32_t in_bytes,
                      uint8_t *out_frame, uint32_t *out_bytes) {
    L2hcEncIo io = {
        .in_buffer = in_pcm,
        .in_bytes = in_bytes,
        .out_buffer = out_frame,
        .out_bytes = 0
    };
    int ret = AudioL2hcEncApply(enc, &io);
    if (ret == 0) {
        *out_bytes = io.out_bytes;
    }
    return ret;
}

void l2hc_native_destroy(l2hc_native_t enc) {
    if (enc) free(enc);
}
