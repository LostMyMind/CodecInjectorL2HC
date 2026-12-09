// 作者：LostMyMind
// L2HC 提供的 A2dpCodecConfig vtable 项。结构与 SSC/AAC-ELD 相同。

#include "l2hc_codec_table.h"

#include "l2hc_codec_state.h"
#include "l2hc_interface.h"
#include "port_api.h"

namespace l2hc {
namespace {

int32_t bitrate(const void*) {
    // 上报与开发者选项档位一致的码率。编码器读同一个设置，
    // 保证对外声明与实际速率同步。
    return static_cast<int32_t>(current_bitrate_bps());
}
bool no_marker(const void*) { return false; }  // L2HC RTP 用 PT=96 且 marker 清零
bool no_offload_extension(const void*) { return false; }
void debug(void*, int32_t) {}

}  // namespace

port::CodecTable make_codec_table(void (*destroy)(void*),
                                  void (*delete_object)(void*)) {
    return {destroy,     delete_object, bitrate,          no_marker,
            no_offload_extension, select_codec, set_peer_capability, init_codec, debug};
}

}  // namespace l2hc
