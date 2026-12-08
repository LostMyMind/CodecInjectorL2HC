#include "l2hc_packet.h"

#include <string.h>

namespace l2hc {

Packetizer::Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue)
    : allocate_(allocate), enqueue_(enqueue) {
    // Keep 12 bytes of headroom for the stack's own RTP header (the AVDTP media
    // path writes it) plus the one-byte L2HC payload header we stage ourselves.
    // We must NOT write an RTP header into the sent payload: the stack already
    // prepends one, and two RTP headers make the sink ABORT ~32 frames in.
    const size_t reserve = kRtpHeaderSize + kPayloadHeaderSize;
    size_t limit = mtu > reserve ? mtu - reserve : 128;
    if (limit > kMaxFrameBytes) limit = kMaxFrameBytes;
    if (limit > kPayloadMax - kPayloadHeaderSize) limit = kPayloadMax - kPayloadHeaderSize;
    capacity_ = limit;
}

bool Packetizer::emit(const uint8_t* frame, size_t size, uint32_t pcm_bytes,
                      uint32_t frame_samples) {
    if (!allocate_ || !enqueue_ || !frame || size == 0 || size > kMaxFrameBytes) return false;
    size_t offset = 0;
    bool first_fragment = true;
    while (offset < size) {
        const size_t chunk = size - offset > capacity_ ? capacity_ : size - offset;
        auto* packet = static_cast<BtHdr*>(allocate_(kBufferBytes));
        if (!packet) return false;
        memset(packet, 0, sizeof(BtHdr) + kMediaOffset);
        // Sent payload is only the one-byte L2HC header + frame. The AVDTP media
        // path prepends the 12-byte RTP header into the reserved headroom; the
        // legacy port does the same (pump_strip_rtp). Writing RTP here too puts
        // two 80 60 headers on the wire and the sink ABORTs after ~32 frames.
        packet->len = static_cast<uint16_t>(kPayloadHeaderSize + chunk);
        packet->offset = kMediaOffset;
        packet->layer_specific = 0;
        auto* data = reinterpret_cast<uint8_t*>(packet + 1);
        // A2DP_GetPacketTimestamp reads the timestamp from the packet head.
        memcpy(data, &timestamp_, sizeof(timestamp_));
        // One-byte L2HC payload header at the start of the staged payload:
        // 0x01 first fragment, 0x00 continuation.
        uint8_t* payload = data + kMediaOffset;
        payload[0] = first_fragment ? 0x01 : 0x00;
        memcpy(payload + kPayloadHeaderSize, frame + offset, chunk);
        if (enqueue_(packet, 1, pcm_bytes)) ++enqueue_ok_;
        else ++enqueue_fail_;
        first_fragment = false;
        offset += chunk;
    }
    timestamp_ += frame_samples;
    return true;
}

}  // namespace l2hc
