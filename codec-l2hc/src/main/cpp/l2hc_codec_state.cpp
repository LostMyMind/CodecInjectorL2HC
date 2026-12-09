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

// Default sample-rate preference used when the framework requests no explicit
// rate (same role as the author's SSC uhq_preferred). Java sets this from the
// persisted setting; the framework's per-connection kUser request always wins.
bool prefer_96k = false;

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

    // Sample-rate selection mirrors the author's SSC UHQ hook
    // (ssc_codec_state.cpp::select_ssc_codec): the framework writes the user's
    // requested rate into kUser+8 when the developer-options sample-rate dropdown
    // changes. An explicit 96 kHz request picks 96 kHz; an explicit 48 kHz request
    // picks 48 kHz; when no rate is requested we fall back to the persisted
    // preference. Keeping this in the negotiation path makes the system dropdown
    // and the L2HC stream renegotiate together, with no manual reconnect.
    const bool prefer96 = prefer_96k_for(object);
    if (!make_config(peer, config, prefer96)) return is_capability ? kUnsupported : kBadCodec;

    Info chosen;
    if (!parse(config, &chosen)) return kUnsupported;
    // The audio field rates use the stack's encoding; the CIE carries Huawei's
    // one-hot mask. Translate the selected CIE rate to the field value.
    uint32_t rates = 0;
    if (chosen.rate_mask & kRate48kMask) rates |= kRate48k;
    if (chosen.rate_mask & (kRate96kMask | kRate96kLegacyMask)) rates |= kRate96k;
    if (!rates) rates = kRate48k;

    // A2DP vendor codec info handed to the stack needs the AVDTP service-capability
    // framing: [0]=LOSC (number of CIE bytes), [1]=media type, then the 12-byte
    // CIE from make_config(). Without the 2-byte prefix A2DP_VendorCodecGetCodecId
    // reads [codec_info+7] (0x02,0x04 here) instead of the 0x4c37 codec id, so the
    // stack cannot recognise L2HC and emits an empty MEDIA_CODEC in SET_CONFIGURATION.
    // init_capability() already writes this exact framing for the local SEP.
    uint8_t framed[kInfoSize + 2] = {0};
    framed[0] = 0x0c;   // LOSC: 12 CIE bytes follow
    framed[1] = 0x00;   // media type: audio
    memcpy(framed + 2, config, kInfoSize);
    set_info(selected, framed, sizeof(framed));
    set_info(field(object, kOta), framed, sizeof(framed));
    set_info(field(object, kPeerConfig), peer, kInfoSize);
    set_audio(object, kCurrent, rates);
    return kSuccess;
}

void set_rate_preference(bool enabled) {
    __atomic_store_n(&prefer_96k, enabled, __ATOMIC_RELAXED);
}

bool prefer_96k_for(const void* object) {
    bool want = __atomic_load_n(&prefer_96k, __ATOMIC_RELAXED);
    if (object) {
        const uint32_t requested = get_u32(object, kUser + 8);
        if (requested == kRate96k) want = true;
        else if (requested == kRate48k) want = false;
    }
    return want;
}

}  // namespace l2hc
