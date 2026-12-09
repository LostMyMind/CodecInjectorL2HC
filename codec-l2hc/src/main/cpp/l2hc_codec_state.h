#pragma once

// Operations on an already constructed Android 17 A2dpCodecConfig object for
// Huawei L2HC V2. Construction, synchronisation and registration belong to the
// core (stack.cpp), exactly as for SSC and AAC-ELD.

#include <stdint.h>

namespace l2hc {

// The source codec slot. 16 is a free UNKNOWN source index on this stack
// (17=AAC-ELD, 18=SSC are ours; 21..29 are sink slots). Kept as a single
// constant so bring-up on another ROM only needs one edit.
constexpr int32_t kIndex = 16;

bool init_codec(void* object);
bool set_peer_capability(void* object, const uint8_t* peer);
uint8_t select_codec(void* object, const uint8_t* peer, bool is_capability,
                     uint8_t* selected);
// Fallback sample-rate preference for connections where the framework requests
// no explicit rate (mirrors the author's SSC set_uhq_preferred). An explicit
// per-connection kUser request still takes priority over this.
void set_rate_preference(bool prefer_96k);
// Effective 96 kHz preference for a live codec object: the framework's explicit
// kUser rate request (developer-options sample-rate dropdown) wins; when absent,
// the persisted preference set by set_rate_preference() is the fallback. Used by
// both select_codec() and the setCodecConfig adapter so the chosen CIE and the
// on-wire SET_CONFIGURATION never disagree.
bool prefer_96k_for(const void* object);

}  // namespace l2hc
