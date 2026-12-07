#pragma once

// Huawei L2HC media packets: one encoded frame per packet, behind the one-byte
// L2HC payload header (frame count: 0x01 first fragment, 0x00 continuation).
// The packetizer writes that header into the staged payload itself, the way
// AAC-ELD writes its AU headers; the stack adds the RTP header in the headroom.
//
// Wire layout: [RTP 12][frames:1][frame bytes]

#include <stddef.h>
#include <stdint.h>

#include "a2dp_types.h"

namespace l2hc {

using port::Allocate;
using port::BtHdr;
using port::Enqueue;

constexpr size_t kBufferBytes = 0x1010;
constexpr uint16_t kMediaOffset = 23;  // BT_HDR + room for AVDTP/RTP headers
constexpr size_t kRtpHeaderSize = 12;
constexpr size_t kPayloadHeaderSize = 1;
constexpr size_t kMaxFrameBytes = 1400;
constexpr size_t kPayloadMax = kBufferBytes - sizeof(BtHdr) - kMediaOffset;

// Builds packets in stack buffers and hands each to the enqueue callback, which
// owns the packet regardless of the result.
class Packetizer {
public:
    Packetizer() = default;
    Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue);
    size_t capacity() const { return capacity_; }
    uint32_t enqueue_ok() const { return enqueue_ok_; }
    uint32_t enqueue_fail() const { return enqueue_fail_; }

    // Splits one encoded frame into MTU-sized fragments; each fragment carries
    // the one-byte header in front of its chunk. timestamp advances by
    // frame_samples after the frame. Returns false on a null frame or a failed
    // allocation.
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
