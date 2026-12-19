// 作者：LostMyMind
#include "l2hc_packet.h"

#include <string.h>

namespace l2hc {

Packetizer::Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue)
    : allocate_(allocate), enqueue_(enqueue) {
    // 预留 12 字节给栈自己的 RTP 头（AVDTP media 路径会写），
    // 再加上我们自己 stage 的 1 字节 L2HC payload 头。
    // 绝不能把 RTP 头写进发出的 payload：栈已经加了一个，
    // 两个 RTP 头会让对方在约 32 帧后 ABORT。
    const size_t reserve = kRtpHeaderSize + kPayloadHeaderSize;
    size_t limit = mtu > reserve ? mtu - reserve : 128;
    if (limit > kMaxFrameBytes) limit = kMaxFrameBytes;
    if (limit > kPayloadMax - kPayloadHeaderSize) limit = kPayloadMax - kPayloadHeaderSize;
    // 只用于 effective_frame_size() 与旧自分片回退路径，不再限制单帧长度。
    mtu_capacity_ = limit;
    // 一帧一包模式的上限：受 BT_HDR 缓冲区和 kMaxFrameBytes 双重约束。
    frame_capacity_ = kMaxFrameBytes < kPayloadMax - kPayloadHeaderSize
                              ? kMaxFrameBytes
                              : kPayloadMax - kPayloadHeaderSize;
}

// 构造并发出一个包。包所有权始终归 enqueue 回调（成功失败都一样），
// 所以每次尝试都重新分配、重新填充，绝不复用已经交出去的指针。
//
// 一帧一包模式下 offset=0、chunk=完整帧长、first_fragment=true；
// 旧自分片模式下 chunk<=mtu_capacity_，续片 first_fragment=false。
static bool send_fragment(Allocate allocate, Enqueue enqueue, const uint8_t* frame,
                          size_t offset, size_t chunk, uint32_t timestamp,
                          bool first_fragment, uint32_t pcm_bytes, uint32_t* ok) {
    auto* packet = static_cast<BtHdr*>(allocate(kBufferBytes));
    if (!packet) return false;
    memset(packet, 0, sizeof(BtHdr) + kMediaOffset);
    // 发出的 payload 只有 1 字节 L2HC 头 + 帧数据。AVDTP media 路径
    // 把 12 字节 RTP 头写进预留区；legacy port 也是这么做的
    // （pump_strip_rtp）。这里若再写 RTP，空中会出现两个 80 60 头，
    // 对方在约 32 帧后 ABORT。
    packet->len = static_cast<uint16_t>(kPayloadHeaderSize + chunk);
    packet->offset = kMediaOffset;
    packet->layer_specific = 0;
    auto* data = reinterpret_cast<uint8_t*>(packet + 1);
    // A2DP_GetPacketTimestamp 从包头部读时间戳。
    memcpy(data, &timestamp, sizeof(timestamp));
    // staged payload 开头的 1 字节 L2HC payload 头：
    // 首分片 0x01，续片 0x00。重发沿用同一个 first_fragment 标记。
    uint8_t* payload = data + kMediaOffset;
    payload[0] = first_fragment ? 0x01 : 0x00;
    memcpy(payload + kPayloadHeaderSize, frame + offset, chunk);
    if (enqueue(packet, 1, pcm_bytes)) {
        ++*ok;
        return true;
    }
    return false;
}

bool Packetizer::emit(const uint8_t* frame, size_t size, uint32_t pcm_bytes,
                      uint32_t frame_samples) {
    if (!allocate_ || !enqueue_ || !frame || size == 0 || size > kMaxFrameBytes) return false;
    last_frame_bytes_ = size;
    last_packet_count_ = 0;

    // 新路径：一个编码帧只交一个 BT_HDR 给栈，由 bta_av_data_path 做
    // RTP-compatible fragmentation（超过 stream_mtu 时共享 timestamp、
    // 只有最后一个分片置 marker bit）。这样帧边界由 RTP marker 表达，
    // 不会出现「两个各自带 RTP 头的独立媒体包」被对方当成两帧解析。
    if (kSinglePacketPerFrame) {
        if (size > frame_capacity_) {  // 缓冲区不够：整帧失败，不推进 RTP 时钟
            ++enqueue_fail_;
            return false;
        }
        uint32_t before = enqueue_ok_;
        if (!send_fragment(allocate_, enqueue_, frame, 0, size, timestamp_,
                           true, pcm_bytes, &enqueue_ok_)) {
            ++enqueue_fail_;
            return false;
        }
        last_packet_count_ = static_cast<uint32_t>(enqueue_ok_ - before);
        pending_samples_ = frame_samples;
        return true;
    }

    // 回退路径：自己按 MTU 切片（kSinglePacketPerFrame=false 时才走）。
    size_t offset = 0;
    bool first_fragment = true;
    while (offset < size) {
        const size_t chunk = size - offset > mtu_capacity_ ? mtu_capacity_ : size - offset;
        bool sent = false;
        for (int attempt = 0; attempt < kMaxFragmentAttempts && !sent; ++attempt) {
            sent = send_fragment(allocate_, enqueue_, frame, offset, chunk, timestamp_,
                                 first_fragment, pcm_bytes, &enqueue_ok_);
            if (sent) ++last_packet_count_;
        }
        if (!sent) {
            ++enqueue_fail_;
            return false;
        }
        first_fragment = false;
        offset += chunk;
    }
    pending_samples_ = frame_samples;
    return true;
}

}  // namespace l2hc
