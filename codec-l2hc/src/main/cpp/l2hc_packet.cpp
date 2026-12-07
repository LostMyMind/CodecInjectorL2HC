#include "l2hc_packet.h"

#include <string.h>

namespace l2hc {

Packetizer::Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue)
    : allocate_(allocate), enqueue_(enqueue) {
    // Room for the RTP header and the one-byte L2HC payload header.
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
        packet->len = static_cast<uint16_t>(kPayloadHeaderSize + chunk);
        packet->offset = kMediaOffset;
        packet->layer_specific = 0;
        auto* data = reinterpret_cast<uint8_t*>(packet + 1);
        // A2DP_GetPacketTimestamp reads the RTP timestamp from the start of the data.
        memcpy(data, &timestamp_, sizeof(timestamp_));
        // The one-byte L2HC header lives at the start of the staged payload, like
        // AAC-ELD's AU headers: 0x01 for the first fragment of a frame, else 0x00.
        data[kMediaOffset] = first_fragment ? 0x01 : 0x00;
        memcpy(data + kMediaOffset + kPayloadHeaderSize, frame + offset, chunk);
        enqueue_(packet, 1, pcm_bytes);
        first_fragment = false;
        offset += chunk;
    }
    timestamp_ += frame_samples;
    return true;
}

}  // namespace l2hc
