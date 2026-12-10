// 作者：LostMyMind
#pragma once

// 华为 L2HC codec 信息元素（vendor 0x027D、codec 0x4C37），按 FreeClip 2 通告的格式：
//   [0]       codec 类型：vendor（0xFF）
//   [1..4]    vendor ID，小端（0x027D）
//   [5..6]    codec ID，小端（0x4C37）
//   [7]       位深码（L2HC 24-bit）
//   [8]       单热采样率掩码（96 kHz）
//   [9..10]   码率，vendor 编码
//   [11]      保留（0）
//
// 栈使用的 codec ID 字是 0xff | vendor << 8 | codec << 24，即
// 0x0000004c37027dff —— 与 LHDC V2 用自己 ID 的布局相同。

#include <stddef.h>
#include <stdint.h>

namespace l2hc {

constexpr size_t kInfoSize = 12;
constexpr uint8_t kVendorType = 0xff;
constexpr uint32_t kVendorHuawei = 0x027d;
constexpr uint16_t kCodecL2hcV2 = 0x4c37;
constexpr uint16_t kCodecL2hcV1 = 0x4c37;  // 占位：V1 id 在设备上电时填入
constexpr uint8_t kBps24Code = 0x02;       // L2HC_BPS_CODE_24
// 华为单热 rate 位（来自 L2HC_FREQ_*）：48 kHz = 0x04、96 kHz = 0x10。
// 对方通告 0x14（48|96）。本地 CIE 保留旧的 0x08 形状以
// 保持注册逻辑不变；读取对方时两种形状都接受。
constexpr uint8_t kRate48kMask = 0x04;
constexpr uint8_t kRate96kMask = 0x10;
constexpr uint8_t kRate96kLegacyMask = 0x08;  // 旧的本地 capability 编码
constexpr uint8_t kAnyUsableRate = kRate48kMask | kRate96kMask | kRate96kLegacyMask;

// 华为 L2HC 的码率掩码是 16 位位图：档位从 bit4 到 bit11 依次是
// 96 / 144 / 192 / 256 / 320 / 528 / 640 / 960 kbps。
// 两个独立来源对这个映射给出同样的结论：
//   - 耳机在 GET_CAPABILITIES 里通告 0x0160 = {144, 192, 320}；
//   - 参考栈宣告过 0x0F70 = bit4..bit11 = 全部 8 档。
// 0x0160 的三个置位正好落在 bit5/bit6/bit8 = {144,192,320}，0x0F70 覆盖
// bit4..bit11，两个掩码同时成立当且仅当档位按上面的顺序排列。
constexpr uint16_t kBitrateMaskFirst = 0x0010;  // bit4 = 96 kbps
constexpr uint16_t kBitrateMaskLast = 0x0800;   // bit11 = 960 kbps
constexpr size_t kBitrateLadderSize = 8;
// 耳机实际通告的掩码：{144, 192, 320} kbps。对方没通告时用它兜底。
constexpr uint16_t kDefaultBitrateMask = 0x0160;
// 掩码里最高的一档码率（kbps）。掩码为空时返回 0。
uint16_t max_bitrate(uint16_t mask);
// 掩码里从高到低列出所有可用档位（kbps），返回写出的个数。
size_t bitrate_ladder(uint16_t mask, uint16_t* out, size_t capacity);
// 某档码率在掩码里对应的位；该档不在掩码里时返回 0。
uint16_t bitrate_bit(uint16_t kbps);

struct Info {
    uint16_t codec_id;
    uint8_t bits_code;
    uint8_t rate_mask;
    uint16_t bitrate;
};

// 仅媒体类型、codec 类型、vendor 与 codec ID（A2DP_VendorSourceCodecIndex 的问题）。
bool is_l2hc(const uint8_t* info);
bool parse(const uint8_t* info, Info* out);
// 该元素是否允许本源发送的 profile：L2HC、24-bit、96 kHz。
bool supports_profile(const uint8_t* info);
// 本地 SEP capability（12 字节）。
void make_capability(uint8_t* out);
// 栈必须在 SET_CONFIGURATION 里发出的线上配置。抓自一次可用的华为会话：
// rate 0x14（48|96）、bitrate 掩码 0x0F70。
// 栈可能把 SEP capability 原样当配置发出，所以 SEP capability 与这个块
// 都必须是合法、可协商的配置。
void make_config_cie(uint8_t* out);
// 该 profile 的配置；对方不支持时返回 false。
// `prefer_96k` 在对方通告时选 96 kHz CIE，否则选 48 kHz
// （这副耳机稳定跑的速率）。仿照框架的用户采样率请求，
// 与原作者 SSC UHQ hook 读 kUser+8 的方式一致。
bool make_config(const uint8_t* peer, uint8_t* out, bool prefer_96k);

}  // namespace l2hc
