// Huawei L2HC as a core codec plugin: codec information and negotiation in
// l2hc_codec_info / l2hc_codec_state, and Huawei's own encoder loaded from
// libl2hcV2.so at bind time (l2hc_vendor / l2hc_interface / l2hc_packet).
//
// The bitstream is byte-identical to a Huawei phone's, because the encoder is
// the same proprietary library. Packets go through the stack's native enqueue
// callback (no direct transmit): the stack builds the RTP header and drives
// AVDTP, which is what keeps the link state machine intact.

#include "l2hc_codec.h"

#include <string.h>

#include "l2c_echo_hook.h"
#include "l2hc_codec_info.h"
#include "l2hc_codec_state.h"
#include "l2hc_codec_table.h"
#include "l2hc_interface.h"
#include "port_api.h"

namespace l2hc {
namespace {

port::EncoderInterface observed_encoder{};

bool bind_encoder(const port::StackApi& stack) {
    // Install the Hiecho audio-SDP handshake before negotiation. The earbud
    // only declares L2HC in GET_CAPABILITIES after this exchange; without it
    // the codec would register but never be selected (peer offers AAC only).
    // Failure is non-fatal: the codec still binds.
    echo::install(stack);

    const port::EncoderInterface* encoder = bind(stack);
    if (!encoder) {
        port::info("l2hc_encoder_unavailable", 0, 0);
        return false;
    }
    observed_encoder = *encoder;
    port::info("l2hc_encoder_bound", 0, 0);
    return true;
}

bool source_valid(const uint8_t* codec) { return supports_profile(codec); }

bool init_capability(uint8_t* capability) {
    // The stack hands over the raw SEP capability buffer and does not add the
    // A2DP Media Codec IE header for a vendor codec -- that is the plugin's job.
    // A captured SEP element reads
    //   0C 00 | FF 7D 02 00 00 37 4C 02 10 01 60
    //   LOSC   media  codec-specific (12 bytes)
    // Writing only the 12 codec bytes left the element two bytes short, so the
    // sink parsed the codec block at the wrong offset: SET_CONFIGURATION still
    // succeeded (that CIE is built by make_config, which the stack frames
    // correctly) but the advertised SEP never matched what was configured.
    capability[0] = 0x0c;  // LOSC: number of bytes that follow
    capability[1] = 0x00;  // Media Type: audio
    // The stack sends this SEP block verbatim as SET_CONFIGURATION. It must be
    // a valid chosen config, not the capability placeholder (rate 0x08,
    // bitrate 0) that made the sink ABORT ~32 frames into the stream. The
    // audible capture on this earbud uses rate 0x04 (48 kHz) / 0x0160.
    make_config_cie(capability + 2);
    return true;
}

const port::EncoderInterface* get_encoder() { return &observed_encoder; }

// No-op. The packetizer now writes the full legacy layout itself:
//   [RTP headroom 12][payload header 1][codec frame]
// with BT_HDR.offset already including the payload header. On this ROM the
// generic build-header hook ran before the RTP bytes were written, so the
// `frames` byte it inserted was overwritten / landed at 0 on the air. The
// legacy port writes 0x01 for the first fragment and 0x00 for continuations
// directly in the packet buffer, which is what the sink expects.
bool build_header(const uint8_t*, port::BtHdr* packet, uint16_t) {
    return packet != nullptr;
}

// L2HC timestamps are read from the 4-byte field at the packet data head, which
// the packetizer fills with the running frame timestamp.
bool packet_timestamp(const uint8_t*, const uint8_t* data, uint32_t* timestamp) {
    memcpy(timestamp, data, sizeof(*timestamp));
    return true;
}

// CodecPlugin::make_config adapter. The core hands us the live A2dpCodecConfig
// object; prefer_96k_for() reads the framework's requested sample rate from it
// (the developer-options "Bluetooth audio sample rate" dropdown writes kUser+8),
// using the same decision as select_codec() so the chosen CIE and the on-wire
// SET_CONFIGURATION always agree.
bool make_config_adapter(const void* codec, const uint8_t* peer, uint8_t* result) {
    return make_config(peer, result, prefer_96k_for(codec));
}

const port::CodecPlugin kPlugin{
    "L2HC",
    kIndex,
    UINT64_C(0x0000004c37027dff),  // 0xff | vendor << 8 | codec << 24
    1200000,  // prefer L2HC over the legacy codecs when the peer offers it
    make_codec_table,
    bind_encoder,
    is_l2hc,
    source_valid,
    init_capability,
    get_encoder,
    build_header,
    packet_timestamp,
    make_config_adapter,
};
}  // namespace

const port::CodecPlugin* plugin() { return &kPlugin; }

}  // namespace l2hc
