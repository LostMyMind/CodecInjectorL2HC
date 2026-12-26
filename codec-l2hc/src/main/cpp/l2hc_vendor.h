// 作者：LostMyMind
#pragma once

// 华为私有的 L2HC 编码器，运行时从 libl2hcV2.so 加载。
//
// 下面的 C ABI 和两个结构体布局是从 P60 Pro 固件逆向出来的，
// 并在真机上对照独立 L2HC port 验证过：本库发出的码流与华为手机逐字节一致。
// 在华为镜像上这是系统库；在本模块里随 APK 打包，
// 从模块自身的 native-library 目录 dlopen。
//

#include <stddef.h>
#include <stdint.h>

namespace l2hc {

// AudioL2hcEncGetParam / AudioL2hcEncSetParam 的参数。
struct VendorParams {
    int32_t rate;      // +0x00
    int16_t bits;      // +0x04
    int16_t channels;  // +0x06
    int16_t frame;     // +0x08 每帧采样数（480 或 960；SetParam 拒绝 441/882）
    int16_t bitrate;   // +0x0a kbps
    int16_t reserved[2];
};
static_assert(sizeof(VendorParams) == 16, "vendor params ABI");

// AudioL2hcEncApply 的参数。两个指针都必须 8 字节对齐：
// 当 (in & 7) != 0 时编码器返回 -31。
struct VendorIo {
    void* in;          // +0x00 packed 24-bit 交错 PCM
    int in_bytes;      // +0x08 必须等于 frame * channels * (bits / 8)
    int pad0;          // +0x0c
    void* out;         // +0x10 码流缓冲（8 字节对齐）
    int out_bytes;     // +0x18 由编码器回写
    uint8_t tail[56];  // +0x1c，结构体补齐到 8 字节对齐（共 88）
};
static_assert(offsetof(VendorIo, in) == 0x00, "vendor io ABI");
static_assert(offsetof(VendorIo, in_bytes) == 0x08, "vendor io ABI");
static_assert(offsetof(VendorIo, out) == 0x10, "vendor io ABI");
static_assert(offsetof(VendorIo, out_bytes) == 0x18, "vendor io ABI");
static_assert(sizeof(VendorIo) == 88, "vendor io ABI");

// 解析库及其五个入口点，分配 64 字节对齐的状态块并读取默认参数。
// 可重复调用。就绪可编码时返回 true。
// 就绪可编码时返回 true。
bool vendor_open();
// 释放编码器状态和 dlopen 引用。
void vendor_close();
// 应用 rate/bits/channels/frame/bitrate，保留其它所有默认值。
// 库拒绝参数时返回 false。
bool vendor_configure(uint32_t rate, int bits, int channels, int frame, int bitrate);
// 编码一个 PCM 块。两个缓冲都必须 8 字节对齐。返回编码字节数（>0），
// 负值表示库错误 / 容量溢出。
int vendor_encode(const uint8_t* pcm, uint32_t bytes, uint8_t* out, uint32_t capacity);
bool vendor_ready();
// 最近一次 GetParam 读回的码率（诊断用，0=从未读回 / 无 GetParam）。
// 华为 so 内部量化后的值可能与 set_param 写入值不同，供界面显示「请求 vs 内部值」。
int vendor_readback_bitrate();

}  // namespace l2hc
