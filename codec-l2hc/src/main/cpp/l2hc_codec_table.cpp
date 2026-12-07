// The A2dpCodecConfig vtable entries L2HC supplies. Same shape as SSC/AAC-ELD.

#include "l2hc_codec_table.h"

#include "l2hc_codec_state.h"
#include "l2hc_interface.h"
#include "port_api.h"

namespace l2hc {
namespace {

int32_t bitrate(const void*) {
    // Report the bitrate matching the developer-option mode. The encoder reads
    // the same setting so the advertised and actual rate stay in step.
    return static_cast<int32_t>(current_bitrate_bps());
}
bool no_marker(const void*) { return false; }  // L2HC RTP uses PT=96 with marker clear
bool no_offload_extension(const void*) { return false; }
void debug(void*, int32_t) {}

}  // namespace

port::CodecTable make_codec_table(void (*destroy)(void*),
                                  void (*delete_object)(void*)) {
    return {destroy,     delete_object, bitrate,          no_marker,
            no_offload_extension, select_codec, set_peer_capability, init_codec, debug};
}

}  // namespace l2hc
