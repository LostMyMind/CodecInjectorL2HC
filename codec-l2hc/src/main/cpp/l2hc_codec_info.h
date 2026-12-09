#pragma once

// Huawei L2HC codec information element (vendor 0x027D, codec 0x4C37), as FreeClip 2 advertises:
//   [0]       codec type: vendor (0xFF)
//   [1..4]    vendor ID, little endian (0x027D)
//   [5..6]    codec ID, little endian (0x4C37)
//   [7]       bits-per-sample code (L2HC 24-bit)
//   [8]       one-hot sample-rate mask (96 kHz)
//   [9..10]   bitrate, vendor-encoded
//   [11]      reserved (0)
//
// The codec ID word the stack uses is 0xff | vendor << 8 | codec << 24, i.e.
// 0x0000004c37027dff -- the same layout LHDC V2 uses with its own IDs.

#include <stddef.h>
#include <stdint.h>

namespace l2hc {

constexpr size_t kInfoSize = 12;
constexpr uint8_t kVendorType = 0xff;
constexpr uint32_t kVendorHuawei = 0x027d;
constexpr uint16_t kCodecL2hcV2 = 0x4c37;
constexpr uint16_t kCodecL2hcV1 = 0x4c37;  // placeholder: V1 id filled in at device bring-up
constexpr uint8_t kBps24Code = 0x02;       // L2HC_BPS_CODE_24
// Huawei one-hot rate bits (from L2HC_FREQ_*): 48 kHz = 0x04, 96 kHz = 0x10.
// A peer advertises 0x14 (48|96). Our local CIE keeps the old 0x08 shape so
// registration stays untouched; both shapes are accepted when reading a peer.
constexpr uint8_t kRate48kMask = 0x04;
constexpr uint8_t kRate96kMask = 0x10;
constexpr uint8_t kRate96kLegacyMask = 0x08;  // old local capability encoding
constexpr uint8_t kAnyUsableRate = kRate48kMask | kRate96kMask | kRate96kLegacyMask;

struct Info {
    uint16_t codec_id;
    uint8_t bits_code;
    uint8_t rate_mask;
    uint16_t bitrate;
};

// Media type, codec type, vendor and codec ID only (A2DP_VendorSourceCodecIndex's question).
bool is_l2hc(const uint8_t* info);
bool parse(const uint8_t* info, Info* out);
// Whether the element allows the profile this source sends: L2HC V2, 24-bit, 96 kHz.
bool supports_profile(const uint8_t* info);
// The local SEP capability (12 bytes).
void make_capability(uint8_t* out);
// The on-wire configuration the stack must send in SET_CONFIGURATION. Captured
// from a working Huawei session: rate 0x14 (48|96) and bitrate mask 0x0F70.
// The stack may send the SEP capability verbatim as the config, so the SEP
// capability and this block must both be a valid, negotiable configuration.
void make_config_cie(uint8_t* out);
// The configuration for that profile; false when the peer does not support it.
// `prefer_96k` selects the 96 kHz CIE when the peer advertises it; otherwise 48 kHz
// wins (the rate this earbud streamed stably). Mirrors the framework's user
// sample-rate request, the same way the author's SSC UHQ hook reads kUser+8.
bool make_config(const uint8_t* peer, uint8_t* out, bool prefer_96k);

}  // namespace l2hc
