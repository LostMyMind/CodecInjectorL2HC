#include "l2hc_packet.h"

#include <string.h>

namespace l2hc {

Packetizer::Packetizer(uint16_t mtu, Allocate allocate, Enqueue enqueue)
    : allocate_(allocate), enqueue_(enqueue) {
    // Room for the 12-byte RTP header and one-byte L2HC payload header. Both
    // are written into the sent payload (build_header hook never fires here).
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
        packet->len = static_cast<uint16_t>(kRtpHeaderSize + kPayloadHeaderSize + chunk);
        packet->offset = kMediaOffset;
        packet->layer_specific = 0;
        auto* data = reinterpret_cast<uint8_t*>(packet + 1);
        // The stack's generic encoder path does NOT call A2DP_BuildCodecHeader for
        // our vendor codec, so write the full RTP header into the *sent* payload
        // ourselves, byte-for-byte like the working legacy port (encoder.c:572):
        //   [RTP 12][L2HC payload hdr 1][frame]  with len = 13 + frame.
        // offset points at data[kMediaOffset]; everything from there to len is
        // transmitted, so the RTP header must live at offset, not in headroom.
        uint8_t* rtp = data + kMediaOffset;
        rtp[0] = 0x80;                    // V=2, P=0, X=0, CC=0
        rtp[1] = 96;                      // PT=96, marker=0
        const uint16_t seq = sequence_++;
        rtp[2] = static_cast<uint8_t>(seq >> 8);
        rtp[3] = static_cast<uint8_t>(seq & 0xff);
        rtp[4] = static_cast<uint8_t>(timestamp_ >> 24);
        rtp[5] = static_cast<uint8_t>(timestamp_ >> 16);
        rtp[6] = static_cast<uint8_t>(timestamp_ >> 8);
        rtp[7] = static_cast<uint8_t>(timestamp_ & 0xff);
        rtp[8] = 0; rtp[9] = 0; rtp[10] = 0; rtp[11] = 1;  // SSRC = 1
        // A2DP_GetPacketTimestamp reads the timestamp from the packet head.
        memcpy(data, &timestamp_, sizeof(timestamp_));
        // One-byte L2HC payload header after RTP: 0x01 first fragment, else 0x00.
        rtp[kRtpHeaderSize] = first_fragment ? 0x01 : 0x00;
        memcpy(rtp + kRtpHeaderSize + kPayloadHeaderSize, frame + offset, chunk);
        if (enqueue_(packet, 1, pcm_bytes)) ++enqueue_ok_;
        else ++enqueue_fail_;
        first_fragment = false;
        offset += chunk;
    }
    timestamp_ += frame_samples;
    return true;
}

}  // namespace l2hc
