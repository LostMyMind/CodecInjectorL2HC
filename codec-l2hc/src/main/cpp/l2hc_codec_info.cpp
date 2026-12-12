// 作者：LostMyMind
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

// 12 字节 codec 专用块。栈自己会加上 A2DP 媒体类型字节，所以本块从
// codec 类型（0xff）开始。一次可用会话抓到的 SET_CONFIGURATION 连同该前缀读作：
//
//   00 ff 7d 02 00 00 37 4c 02 04 01 60
//   |  |  +-vendor-+  +codec+  |  |  +-码率
//   |  |                       |  + 采样率掩码（48 kHz = 0x04）
//   |  + codec 类型（0xff）     + 位深（24-bit = 0x02）
//   + 媒体类型，由栈添加
// 这里若也写媒体类型，会让每个字段提前一字节，对方在 OPEN 阶段就拒绝码流
// （open_status 7），这个坑就是这样发现的。
void serialize(const Info& in, uint8_t* out) {
    memset(out, 0, kInfoSize);
    out[0] = kVendorType;
    put_u16le(out + 1, static_cast<uint16_t>(kVendorHuawei & 0xffff));
    out[3] = 0;
    out[4] = 0;
    put_u16le(out + 5, in.codec_id);
    out[7] = in.bits_code;
    out[8] = in.rate_mask;
    // 抓到的块在这里是大端的 0x0160，不是零。
    out[9] = static_cast<uint8_t>(in.bitrate >> 8);
    out[10] = static_cast<uint8_t>(in.bitrate & 0xff);
    out[11] = 0;
}

// 码率档位表：掩码的 bit4..bit11 依次对应这 8 档。
constexpr uint16_t kBitrateKbps[kBitrateLadderSize] = {
    96, 144, 192, 256, 320, 528, 640, 960,
};
}  // namespace

uint16_t bitrate_bit(uint16_t kbps) {
    for (size_t i = 0; i < kBitrateLadderSize; ++i) {
        if (kBitrateKbps[i] == kbps)
            return static_cast<uint16_t>(kBitrateMaskFirst << i);
    }
    return 0;
}

uint16_t max_bitrate(uint16_t mask) {
    uint16_t best = 0;
    for (size_t i = 0; i < kBitrateLadderSize; ++i) {
        if ((mask & (kBitrateMaskFirst << i)) == 0) continue;
        if (kBitrateKbps[i] > best) best = kBitrateKbps[i];
    }
    return best;
}

size_t bitrate_ladder(uint16_t mask, uint16_t* out, size_t capacity) {
    size_t count = 0;
    for (size_t i = kBitrateLadderSize; i-- > 0;) {
        if ((mask & (kBitrateMaskFirst << i)) == 0) continue;
        if (count >= capacity) break;
        if (out) out[count] = kBitrateKbps[i];
        ++count;
    }
    return count;
}

// 定位 L2HC CIE 的 0xFF vendor 标记。有两种形态：
//   - 我们本地构造的 12 字节 capability：标记在 0，vendor 在 1
//   - 耳机返回的 peer SEP：[0C][ver][FF][vendor@3]，标记在 2
// 扫描 0..2 找后面跟着我们 vendor id 的标记，就能同时处理两种，
// 而不对块来自哪一端做任何硬编码假设。标记偏移正是华为自己的解析器
// （l2hc_caps_off）所用的。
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
    // 大端，与华为手机读写一致。
    out->bitrate = static_cast<uint16_t>((info[off + 9] << 8) | info[off + 10]);
    return true;
}

uint32_t rate_from_mask(uint8_t rate_mask) {
    // 按优先级取最高档；单热掩码通常只有一位，多位置时取最高保证安全。
    if (rate_mask & kRate96kMask) return 96000;
    if (rate_mask & kRate88200Mask) return 88200;
    if (rate_mask & kRate48kMask) return 48000;
    if (rate_mask & kRate44100Mask) return 44100;
    return 0;  // 32k(0x01) 等编码器不支持的值一律忽略
}

// 采样率 Hz -> CIE 单热掩码；编码器不支持的返回 0。
uint8_t mask_from_rate(uint32_t hz) {
    switch (hz) {
        case 44100: return kRate44100Mask;
        case 48000: return kRate48kMask;
        case 88200: return kRate88200Mask;
        case 96000: return kRate96kMask;
        default: return 0;  // 192000/32000/22050 等不支持
    }
}

bool supports_profile(const uint8_t* info) {
    Info parsed;
    return parse(info, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && (parsed.rate_mask & kAnyUsableRate);
}

void make_capability(uint8_t* out) {
    // 保持本地 12 字节形状（标记在 0、rate 在字节 8），让 codec object
    // 和 codec_rate() 与现有注册逻辑保持一致。
    // 旧代码写 kRate96kLegacyMask(0x08)，但 0x08 实为 88200 —— 等于错误地
    // 向栈宣告 88.2k 能力。改为 48k(0x04)：这副耳机实际声明 48|96，48k
    // 是有抓包证明能出声的默认档；96k 仍由 set_audio() 的能力位单独宣告。
    serialize({kCodecL2hcV2, kBps24Code, kRate48kMask, 0}, out);
}

void make_config_cie(uint8_t* out) {
    // 来自这副耳机本身的线上证据，不是别的手机/SEP：
    //   work/logs/snoop-145603.log（26561 个连续媒体包，有声）
    //   work/logs/xiaomi/snoop10.log（3977 个连续媒体包，有声）
    // 两者都带有手机->耳机的 SET_CONFIGURATION 块
    //   00 FF 7D 02 00 00 37 4C 02 04 01 60
    // 即单一 rate（48 kHz、0x04）和码率 0x0160（掩码 320|192|144），
    // 落在对方声明的 0x0160 之内。之前的 0x14/0x0F70 来自另一份抓包，
    // 它通告的 96 kHz 和 960/640 kbps 这副耳机从未声明过，对方会在约 32 帧后 ABORT。
    //
    // 栈把这个块原样作为 SET_CONFIGURATION 发出，所以它必须是
    // *已选配置*，而不是宽泛的 capability 掩码。
    serialize({kCodecL2hcV2, kBps24Code, kRate48kMask, 0x0160}, out);
}

bool make_config_for_rate(const uint8_t* peer, uint8_t* out, uint32_t want_hz) {
    Info parsed;
    if (!parse(peer, &parsed) || parsed.codec_id != kCodecL2hcV2 ||
        parsed.bits_code != kBps24Code)
        return false;
    // 只选一个 rate —— 与有声 SET_CONFIGURATION 抓包相同的单热形式。
    // 绝不发多位掩码：早期用 0x14 加 0x0F70 的尝试在约 32 帧后 ABORT。
    //
    // 优先级：框架显式请求（want_hz）且在对方声明+编码器支持范围内 → 用它；
    // 否则按 rate_from_mask 的顺序取对方声明的最高档（96k > 88.2k > 48k > 44.1k），
    // 与 rate_from_mask 的多位取值保持一致。192000 等不支持值由 mask_from_rate
    // 返回 0，自然被忽略。
    uint8_t want_mask = mask_from_rate(want_hz);
    uint8_t rate = 0;
    if (want_mask && (parsed.rate_mask & want_mask)) {
        rate = want_mask;  // 用户显式选的档，耳机也声明了
    } else if (parsed.rate_mask & kRate96kMask) {
        rate = kRate96kMask;
    } else if (parsed.rate_mask & kRate88200Mask) {
        rate = kRate88200Mask;
    } else if (parsed.rate_mask & kRate48kMask) {
        rate = kRate48kMask;
    } else if (parsed.rate_mask & kRate44100Mask) {
        rate = kRate44100Mask;
    }
    if (!rate) return false;
    // 码率字段宣告的是*掩码*，不是单一码率 —— 参考抓包里耳机通告 0x0160，
    // 手机在 SET_CONFIGURATION 里也宣告 0x0160，实际流跑的是掩码里的最高档
    // 320 kbps（400 字节/帧 = 320 kbps，与 413 字节的 RTP 包完全吻合）。
    //
    // 关键：编码器必须落在宣告的掩码内。之前这里宣告 0x0160（{144,192,320}）
    // 却让编码器跑 960 kbps —— 超出对方通告的范围，对方解不出来，
    // 结果就是连上、握手成功、码流照发、耳机没声音。
    //
    // 宣告对方的掩码原样，编码器取掩码里的最高档。
    uint16_t mask = parsed.bitrate;
    if (!max_bitrate(mask)) mask = kDefaultBitrateMask;
    serialize({kCodecL2hcV2, kBps24Code, rate, mask}, out);
    return true;
}

bool make_config(const uint8_t* peer, uint8_t* out, bool prefer_96k) {
    return make_config_for_rate(peer, out, prefer_96k ? 96000 : 0);
}

}  // namespace l2hc
