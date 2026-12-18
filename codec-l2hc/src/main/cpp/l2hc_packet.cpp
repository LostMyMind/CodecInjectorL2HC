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
    capacity_ = limit;
}

// 构造并发出一个分片。包所有权始终归 enqueue 回调（成功失败都一样），
// 所以每次尝试都重新分配、重新填充，绝不复用已经交出去的指针。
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
    size_t offset = 0;
    bool first_fragment = true;
    while (offset < size) {
        const size_t chunk = size - offset > capacity_ ? capacity_ : size - offset;
        bool sent = false;
        // 高码率下一帧被切成多片，任一片 enqueue 失败原本会让整帧出现
        // 静音洞，而 RTP 时钟照推。这里对单片做有限次重发；仍失败才整帧失败。
        // kMaxFragmentAttempts = 1 即关闭重发，回到基线行为。
        for (int attempt = 0; attempt < kMaxFragmentAttempts && !sent; ++attempt) {
            sent = send_fragment(allocate_, enqueue_, frame, offset, chunk, timestamp_,
                                 first_fragment, pcm_bytes, &enqueue_ok_);
        }
        if (!sent) {
            // 只在重试全部耗尽时才计一次失败：重试成功说明抖动已被吸收，
            // 不需要触发自适应降档；按尝试次数计会把阈值放大 3 倍导致误降。
            ++enqueue_fail_;
            return false;
        }
        first_fragment = false;
        offset += chunk;
    }
    // 整帧所有分片都已交给栈，记录待推进的采样数；真正推进由 commit() 完成。
    pending_samples_ = frame_samples;
    return true;
}

}  // namespace l2hc
