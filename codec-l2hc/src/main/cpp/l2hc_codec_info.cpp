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
}  // namespace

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

bool supports_profile(const uint8_t* info) {
    Info parsed;
    return parse(info, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && (parsed.rate_mask & kAnyUsableRate);
}

void make_capability(uint8_t* out) {
    // 保持本地 12 字节形状（标记在 0、rate 在字节 8），让 codec object
    // 和 codec_rate() 与现有注册逻辑保持一致。
    serialize({kCodecL2hcV2, kBps24Code, kRate96kLegacyMask, 0}, out);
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

bool make_config(const uint8_t* peer, uint8_t* out, bool prefer_96k) {
    Info parsed;
    if (!parse(peer, &parsed) || parsed.codec_id != kCodecL2hcV2 ||
        parsed.bits_code != kBps24Code)
        return false;
    // 只选一个 rate —— 与有声 SET_CONFIGURATION 抓包相同的单热形式
    // （0x04 / 0x0160）。绝不发 0x14（48|96）：早期用 0x14 加 0x0F70
    // 码率掩码的尝试在约 32 帧后 ABORT。96 kHz 用纯 0x10 位加正常的
    // 0x0160 码率，这正是参考栈在用户请求 96 kHz 时协商出的配置。
    //
    // 优先级仿照原作者的 SSC UHQ hook：对方通告时尊重框架的显式
    // 96 kHz 请求，否则停留在 48 kHz。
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
    // 0x0160 既匹配对方声明的码率掩码，也匹配有声 SET_CONFIGURATION 抓包。
    // 之前的代码在这里写的是零。
    serialize({kCodecL2hcV2, kBps24Code, rate, 0x0160}, out);
    return true;
}

}  // namespace l2hc
