// Host test for the L2HC codec information element. The reference bytes are a
// captured FreeClip 2 SEP / SET_CONFIGURATION (G:/L2HC/work/recon/*.md).

#include "l2hc_codec_info.h"

#include <cassert>
#include <cstring>

using namespace l2hc;

int main() {
    // Peer capability as advertised by the earbud: marker at offset 2, vendor
    // 0x027d, codec 0x4c37, 24-bit, one-hot rate mask 0x14 (48|96).
    const uint8_t kPeer[12] = {0x0c, 0x00, 0xff, 0x7d, 0x02, 0x00,
                               0x00, 0x37, 0x4c, 0x02, 0x14, 0x60};
    assert(is_l2hc(kPeer));
    Info parsed;
    assert(parse(kPeer, &parsed) && parsed.codec_id == kCodecL2hcV2 &&
           parsed.bits_code == kBps24Code && parsed.rate_mask == 0x14);
    assert(supports_profile(kPeer));

    // Config built from the peer: 48 kHz and big-endian 0x0160, matching the
    // audible SET_CONFIGURATION capture on this earbud.
    uint8_t config[kInfoSize];
    assert(make_config(kPeer, config, false));
    const int off = 0;  // serialize writes the bare 12-byte block (marker at 0)
    assert(config[off + 0] == kVendorType);
    assert(config[off + 8] == kRate48kMask);
    assert(config[off + 9] == 0x01 && config[off + 10] == 0x60);

    // The block handed to the stack as SET_CONFIGURATION must be identical.
    uint8_t cie[kInfoSize];
    make_config_cie(cie);
    assert(memcmp(cie, config, kInfoSize) == 0);

    // A local capability has the marker at 0; both shapes must be recognised.
    uint8_t capability[kInfoSize];
    make_capability(capability);
    assert(capability[0] == kVendorType);
    assert(is_l2hc(capability));

    // Reject another vendor's codec id.
    uint8_t other[12];
    memcpy(other, kPeer, sizeof(other));
    other[5] = 0x00;  // codec id low byte no longer 0x4c37
    other[6] = 0x00;
    assert(!is_l2hc(other));

    return 0;
}
