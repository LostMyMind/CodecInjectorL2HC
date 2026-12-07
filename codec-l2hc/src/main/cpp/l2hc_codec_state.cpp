// L2HC codec-object state: set the config blocks the stack reads to negotiate
// and report the stream. The object itself is built and registered by the core.
// The layout follows SSC/AAC-ELD; only the codec information (Huawei one-hot
// rate mask, big-endian bitrate) is L2HC-specific.

#include "l2hc_codec_state.h"

#include <string.h>

#include "codec_object.h"
#include "l2hc_codec_info.h"

namespace l2hc {
using namespace port::codec_object;

namespace {

void set_audio(void* object, size_t offset, uint32_t rates) {
    port::codec_object::set_audio(object, offset, kIndex, rates, kBits24, kStereo);
}

void set_info(uint8_t* target, const uint8_t* source, size_t size) {
    port::codec_object::set_info(target, source, size);
}

}  // namespace

bool init_codec(void* object) {
    uint8_t capability[kInfoSize];
    make_capability(capability);
    set_audio(object, kLocal, kRate48k | kRate96k);
    set_info(field(object, kOta), capability, kInfoSize);
    return true;
}

bool set_peer_capability(void* object, const uint8_t* peer) {
    if (!supports_profile(peer)) return false;
    set_audio(object, kLocal, kRate48k | kRate96k);
    set_audio(object, kSelectable, kRate48k | kRate96k);
    set_info(field(object, kPeerCapability), peer, kInfoSize);
    return true;
}

uint8_t select_codec(void* object, const uint8_t* peer, bool is_capability,
                     uint8_t* selected) {
    uint8_t config[kInfoSize];
    if (!make_config(peer, config)) return is_capability ? kUnsupported : kBadCodec;

    Info chosen;
    if (!parse(config, &chosen)) return kUnsupported;
    // The audio field rates use the stack's encoding; the CIE carries Huawei's
    // one-hot mask. Translate the selected CIE rate to the field value.
    uint32_t rates = 0;
    if (chosen.rate_mask & kRate48kMask) rates |= kRate48k;
    if (chosen.rate_mask & kRate96kMask) rates |= kRate96k;
    if (!rates) rates = kRate48k;

    set_info(selected, config, kInfoSize);
    set_info(field(object, kOta), config, kInfoSize);
    set_info(field(object, kPeerConfig), peer, kInfoSize);
    set_audio(object, kCurrent, rates);
    return kSuccess;
}

}  // namespace l2hc
