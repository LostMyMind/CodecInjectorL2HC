#pragma once

// Serialized L2HC source session: accumulates the stack's packed 24-bit PCM
// into encoder blocks, drives Huawei's libl2hcV2 encoder, and hands each frame
// to the stack's enqueue callback through the L2HC packetizer. One plugin-wide
// session, like SSC and AAC-ELD (the stack runs one source encoder at a time).

#include "a2dp_types.h"
#include "codec_plugin.h"

namespace l2hc {

// Binds the vendor encoder and returns the eight-slot interface the stack uses.
// Returns nullptr when libl2hcV2.so or its entry points are unavailable.
const port::EncoderInterface* bind(const port::StackApi& stack);

// Bitrate mode from developer options: 0 adaptive (start at 640 kbps, step
// down on ACL congestion), 1/2/3 fixed 640/320/192 kbps. Applies immediately
// to a live stream and at the next encoder init.
void set_quality_mode(uint32_t mode);
// Current bitrate in bps, reported by the codec table.
int32_t current_bitrate_bps();

}  // namespace l2hc
