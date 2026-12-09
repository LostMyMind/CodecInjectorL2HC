// 作者：LostMyMind
#pragma once

// 华为 L2HC 媒体包：每包一个编码帧，前面是 1 字节 L2HC payload 头
// （帧计数：首分片 0x01、续片 0x00）。packetizer 自己把这个头写进
// staged payload，就像 AAC-ELD 写它的 AU 头一样；栈在预留区写 RTP 头。
//
// 线上布局：[RTP 12][frames:1][帧数据]
//

#include <stddef.h>
#include <stdint.h>

#include "a2dp_types.h"

namespace l2hc {

using port::Allocate;
using port::BtHdr;
using port::Enqueue;

constexpr size_t kBufferBytes = 0x1010;
constexpr uint16_t kMediaOffset = 23;  // BT_HDR + 给 AVDTP/RTP 头预留的空间
constexpr size_t kRtpHeaderSize = 12;
constexpr size_t kPayloadHeaderSize = 1;
constexpr size_t kMaxFrameBytes = 1400;
constexpr size_t kPayloadMax = kBufferBytes - sizeof(BtHdr) - kMediaOffset;

// 在栈缓冲里构造包并逐个交给 enqueue 回调，无论结果如何包归回调所有。
// 无论结果如何，包都归回调所有。
class Packetizer {
public:
    Packetizer() = default;
    Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue);
    size_t capacity() const { return capacity_; }
    uint32_t enqueue_ok() const { return enqueue_ok_; }
    uint32_t enqueue_fail() const { return enqueue_fail_; }

    // 把一个编码帧切成 MTU 大小的片；每片在数据块前带 1 字节头。
    // 整帧发完后时间戳递增 frame_samples。帧为空或分配失败时返回 false。
    //
    //
    bool emit(const uint8_t* frame, size_t size, uint32_t pcm_bytes, uint32_t frame_samples);
    void reset() { timestamp_ = 0; sequence_ = 0; }

private:
    Allocate allocate_ = nullptr;
    Enqueue enqueue_ = nullptr;
    size_t capacity_ = 0;
    uint32_t timestamp_ = 0;
    uint16_t sequence_ = 0;
    uint32_t enqueue_ok_ = 0;
    uint32_t enqueue_fail_ = 0;
};

}  // namespace l2hc
