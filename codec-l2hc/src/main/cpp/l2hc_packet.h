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
// 96 kHz / 24-bit / 960 kbps 的 10 ms 帧是 1200 B；2048 给 vendor 的帧头
// 和码率抖动留出余量。1400 时 vendor 多写十几字节就会返回 -1，
// send_frames() 随即置 faulted，表现为「960 档几秒后彻底静音」。
// kBufferBytes(0x1010) - BT_HDR - kMediaOffset 约 4050 B，2048 仍安全。
constexpr size_t kMaxFrameBytes = 2048;
// 单个 ACL 分片 enqueue 失败时最多重发的次数（1 = 不重发，回到基线行为）。
// 只在「自己分片」回退路径里生效；一帧一包模式下没有分片可重发。
//
// 2026-12-19 真机回退：3 次重发在高码率（640/960，一帧切成 2 片）下把 ACL 拥塞
// 放大 3 倍，重发包与正常包争抢同一条链路，制造出的断续比它要掩盖的丢帧更严重；
// 用户实测华为原版（无重发）在同码率下并不断续。回到 1 = 每片只发一次，
// 整帧失败仍由 commit() 保证 RTP 时钟不推进（这个修复保留）。
constexpr int kMaxFragmentAttempts = 1;  // 不重发：每片只尝试一次
constexpr size_t kPayloadMax = kBufferBytes - sizeof(BtHdr) - kMediaOffset;

// 一帧只 enqueue 一个 BT_HDR，交给栈做 RTP 兼容分片。true = 新行为，false = 旧的自分片。
//
// 依据（AOSP bta_av_aact.cc::bta_av_data_path）：
//   "Fragment the payload if larger than the MTU. NOTE: The fragmentation is
//    RTP-compatible." —— 栈已经会把超过 stream_mtu 的媒体包拆成多个 L2CAP 包，
//    共享同一个 timestamp，只给最后一个分片置 RTP marker bit。
// 本项目 PR-FULL.md 的真机实验也记录："the stack re-fragments at AVDT using
//  its own peer MTU (~883)"。
//
// 旧实现的问题：packetizer 自己把一个 1200 B 的编码帧切成 2 个独立 BT_HDR，
// 各自 enqueue → 栈把它们当作 2 个独立媒体包，各加一个 RTP 头、RTP 序列号
// 各递增一次。对方按"两个独立帧"解析，续片头 0x00 又声明 0 帧，
// 结果是 640 断续、960 完全不生效（320 帧 400 B 小于单包容量，恰好不受影响）。
// 交给栈分片后，帧边界由 marker bit 正确表达，高码率才与原版一致。
constexpr bool kSinglePacketPerFrame = true;

// 在栈缓冲里构造包并逐个交给 enqueue 回调，无论结果如何包归回调所有。
// 无论结果如何，包都归回调所有。
class Packetizer {
public:
    Packetizer() = default;
    Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue);
    // effective_frame_size() 用这个值：必须始终是协商 MTU 减去 RTP/头预留，
    // 不能因为改成一帧一包就变大，否则会惊动栈重新协商 MTU。
    size_t capacity() const { return mtu_capacity_; }
    // 一个 BT_HDR 里能容纳的最大压缩帧长度（一帧一包模式的上限）。
    size_t frame_capacity() const { return frame_capacity_; }
    uint32_t enqueue_ok() const { return enqueue_ok_; }
    uint32_t enqueue_fail() const { return enqueue_fail_; }
    // 最近一帧诊断：压缩帧长度与本帧实际交给栈的包数（1 = 单包）。
    size_t last_frame_bytes() const { return last_frame_bytes_; }
    uint32_t last_packet_count() const { return last_packet_count_; }
    // 驱动层主动丢弃的帧数（tx 队列水位护栏触发；时间戳仍推进，由耳机做丢帧隐藏）。
    uint32_t skipped() const { return skipped_; }

    // 把一个编码帧交给栈；一帧一包模式下不切片，旧模式下切成 MTU 大小的片。
    // 帧为空、分配失败或所有分片都发送失败时返回 false。
    // 成功时**不**推进时间戳；调用方必须在整帧成功后调用 commit()。
    // 这样 enqueue 失败的一帧不会把 RTP 时钟推到未送达的音频上。
    bool emit(const uint8_t* frame, size_t size, uint32_t pcm_bytes, uint32_t frame_samples);
    // 仅在 emit() 成功后调用：按该帧的采样数推进时间戳。
    void commit() { timestamp_ += pending_samples_; pending_samples_ = 0; }
    // 主动丢弃一帧（链路/队列拥塞时的降级）：不分配、不入队，但推进 RTP 时间戳，
    // 让接收端看到一个 10 ms 时间缺口并做丢帧隐藏，而不是让栈清空整队、
    // 造成数百毫秒的断音。与 commit() 一样只在帧边界调用。
    // last_frame_bytes_/last_packet_count_ 保持「最近一次真正发出的帧」的诊断值。
    void skip(uint32_t frame_samples) {
        pending_samples_ = 0;
        timestamp_ += frame_samples;
        ++skipped_;
    }
    void reset() {
        timestamp_ = 0;
        sequence_ = 0;
        pending_samples_ = 0;
        last_frame_bytes_ = 0;
        last_packet_count_ = 0;
        skipped_ = 0;
    }

private:
    Allocate allocate_ = nullptr;
    Enqueue enqueue_ = nullptr;
    size_t mtu_capacity_ = 0;
    size_t frame_capacity_ = 0;
    uint32_t timestamp_ = 0;
    uint16_t sequence_ = 0;
    uint32_t pending_samples_ = 0;  // emit() 成功但尚未 commit() 的帧采样数
    uint32_t enqueue_ok_ = 0;
    uint32_t enqueue_fail_ = 0;
    size_t last_frame_bytes_ = 0;
    uint32_t last_packet_count_ = 0;
    uint32_t skipped_ = 0;
};

}  // namespace l2hc
