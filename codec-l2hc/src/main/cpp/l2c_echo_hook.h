// Installs the Hiecho handshake hook into the Bluetooth stack.
//
// Hook points (all resolved by symbol name at runtime, no offsets, no map):
//   l2c_echo_data_cb        - inbound echo frames, first arg is the RawAddress
//   l2cu_send_peer_echo_req - send our own request (bumps the L2CAP echo id)
//   l2c_echo_response       - answer the peer's request
//   l2cu_find_lcb_by_bd_addr- RawAddress -> lcb, so we never read lcb+0x38
//
// The L2HC codec calls install() at bind time (stack image already loaded).
// A failed resolve/hook only disables the handshake; it never fails codec bind.
#ifndef L2HC_L2C_ECHO_HOOK_H
#define L2HC_L2C_ECHO_HOOK_H

#include <stdint.h>

#include "codec_plugin.h"

namespace l2hc {
namespace echo {

// Returns true if the hook was installed. Safe to call once per process.
bool install(const port::StackApi& stack);

// Runtime enable switch from the Java feature (default on). Atomic.
void set_enabled(bool enabled);
bool is_enabled();

// True once any peer completed the Echo1 audio-SDP exchange.
bool negotiated_recent();

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_HOOK_H
