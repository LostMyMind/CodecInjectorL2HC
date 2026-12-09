#include "l2hc_codec_info.h"

#include <string.h>

namespace l2hc {
namespace {
void put_u16le(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xff);
    out[1] = static_cast<uint8_t>(value >> 8);
}
uint16_t get_u16le(const uint8_t* in) {
    return static_cast<uint16_t>(in[0] | (static_cast<uint16_t>(in[1]) << 8));
}
uint32_t get_u32le(const uint8_t* in) {
    return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
           (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

// The 12-byte codec-specific block. The stack itself prepends the A2DP media
// type byte, so this block starts at the codec type (0xff). A captured
// SET_CONFIGURATION from a working session reads, including that prefix:
//   00 ff 7d 02 00 00 37 4c 02 04 01 60
//   |  |  +-vendor-+  +codec+  |  |  +-bitrate
//   |  |                       |  + rate mask (48 kHz = 0x04)
//   |  + codec type (0xff)     + bits (24-bit = 0x02)
//   + media type, added by the stack
// Writing the media type here as well shifts every field one byte early and the
// sink rejects the stream at OPEN (open_status 7), which is how this was found.
void serialize(const Info& in, uint8_t* out) {
    memset(out, 0, kInfoSize);
    out[0] = kVendorType;
    put_u16le(out + 1, static_cast<uint16_t>(kVendorHuawei & 0xffff));
    out[3] = 0;
    out[4] = 0;
    put_u16le(out + 5, in.codec_id);
    out[7] = in.bits_code;
    out[8] = in.rate_mask;
    // The captured block carries 0x0160 here, big-endian, not zero.
    out[9] = static_cast<uint8_t>(in.bitrate >> 8);
    out[10] = static_cast<uint8_t>(in.bitrate & 0xff);
    out[11] = 0;
}
}  // namespace

// Locates the 0xFF vendor marker of an L2HC CIE. Two shapes occur:
//   - our locally built 12-byte capability: marker at 0, vendor at 1
//   - the peer SEP returned by the earbud: [0C][ver][FF][vendor@3], marker at 2
// Scanning 0..2 for a marker followed by our vendor id handles both without any
// hard-coded assumption about which end produced the block. The marker offset
// is exactly what Huawei's own parser (l2hc_caps_off) uses.
static int marker_offset(const uint8_t* info) {
    if (!info) return -1;
    for (int off = 0; off <= 2; ++off) {
        if (info[off] == kVendorType && get_u32le(info + off + 1) == kVendorHuawei)
            return off;
    }
    return -1;
}

bool is_l2hc(const uint8_t* info) {
    const int off = marker_offset(info);
    if (off < 0) return false;
    return get_u16le(info + off + 5) == kCodecL2hcV2;
}

bool parse(const uint8_t* info, Info* out) {
    if (!out) return false;
    const int off = marker_offset(info);
    if (off < 0) return false;
    out->codec_id = get_u16le(info + off + 5);
    out->bits_code = info[off + 7];
    out->rate_mask = info[off + 8];
    // Big-endian, matching what a Huawei phone writes and reads.
    out->bitrate = static_cast<uint16_t>((info[off + 9] << 8) | info[off + 10]);
    return true;
}

bool supports_profile(const uint8_t* info) {
    Info parsed;
    return parse(info, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && (parsed.rate_mask & kAnyUsableRate);
}

void make_capability(uint8_t* out) {
    // Keep the local 12-byte shape (marker at 0, rate at byte 8) so the codec
    // object and codec_rate() stay consistent with the existing registration.
    serialize({kCodecL2hcV2, kBps24Code, kRate96kLegacyMask, 0}, out);
}

void make_config_cie(uint8_t* out) {
    // On-wire evidence from this exact earbud, not from a different phone/SEP:
    //   work/logs/snoop-145603.log (26561 consecutive media packets, audible)
    //   work/logs/xiaomi/snoop10.log (3977 consecutive media packets, audible)
    // both carry the phone->earbud SET_CONFIGURATION block
    //   00 FF 7D 02 00 00 37 4C 02 04 01 60
    // i.e. one rate (48 kHz, 0x04) and bitrate 0x0160 (mask 320|192|144), which
    // is inside the peer's declared 0x0160. The previous 0x14/0x0F70 value came
    // from a different capture; it advertises 96 kHz and 960/640 kbps that this
    // earbud never declared, and the sink ABORTs after ~32 frames.
    // The stack sends this block verbatim as SET_CONFIGURATION, so it has to be
    // the *chosen config*, not the wide capability mask.
    serialize({kCodecL2hcV2, kBps24Code, kRate48kMask, 0x0160}, out);
}

bool make_config(const uint8_t* peer, uint8_t* out, bool prefer_96k) {
    Info parsed;
    if (!parse(peer, &parsed) || parsed.codec_id != kCodecL2hcV2 ||
        parsed.bits_code != kBps24Code)
        return false;
    // Pick exactly one rate -- the same one-hot form the audible SET_CONFIGURATION
    // capture carries (0x04 / 0x0160). Never send 0x14 (48|96): an early attempt
    // with 0x14 plus a 0x0F70 bitrate mask ABORTed after ~32 frames. 96 kHz uses
    // the pure 0x10 bit with the normal 0x0160 bitrate, which is the config the
    // reference stack negotiates when the user asks for 96 kHz.
    // Priority follows the author's SSC UHQ hook: honour the framework's explicit
    // 96 kHz request when the peer advertises it, otherwise stay on 48 kHz.
    const uint8_t has96 = static_cast<uint8_t>(parsed.rate_mask & (kRate96kMask | kRate96kLegacyMask));
    uint8_t rate = 0;
    if (prefer_96k && has96) {
        rate = (parsed.rate_mask & kRate96kMask) ? kRate96kMask : kRate96kLegacyMask;
    } else if (parsed.rate_mask & kRate48kMask) {
        rate = kRate48kMask;
    } else if (has96) {
        rate = (parsed.rate_mask & kRate96kMask) ? kRate96kMask : kRate96kLegacyMask;
    }
    if (!rate) return false;
    // 0x0160 matches both the peer's declared bitrate mask and the audible
    // SET_CONFIGURATION capture. The previous code wrote zero here.
    serialize({kCodecL2hcV2, kBps24Code, rate, 0x0160}, out);
    return true;
}

}  // namespace l2hc
