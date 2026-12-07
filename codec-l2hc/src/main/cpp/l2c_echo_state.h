// Per-peer Hiecho session state. Address-scoped so one earbud's handshake can
// never arm codec behaviour for another. Pure logic: the hook layer feeds it
// parsed frames plus the RawAddress supplied by the stack callback.
#ifndef L2HC_L2C_ECHO_STATE_H
#define L2HC_L2C_ECHO_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "l2c_echo_protocol.h"

namespace l2hc {
namespace echo {

constexpr size_t kMaxLinks = 8;
constexpr uint32_t kIdleMs = 30000u;   // gap that starts a fresh session
constexpr size_t kTxRing = 32;         // own-frame CRC ring for echo filtering

struct Link {
    uint8_t bd[6];
    bool used;
    uint32_t last_ms;
    unsigned req;
    unsigned rsp;
    bool seen;           // at least one Hiecho frame from this peer
    bool sent_sdp;       // we already sent our Echo1 request
    bool got_sdp;        // peer sent its Echo1 block
    bool negotiated;     // audio-SDP exchange completed
    Echo1 peer;          // last block we decoded from the peer
};

class State {
public:
    State();

    // Find or create a slot for this address. Stale sessions (idle > kIdleMs)
    // are reset so a "negotiated" flag cannot survive a reconnect.
    Link* link(const uint8_t bd[6], bool create, uint32_t now_ms);

    // True if any link completed the audio-SDP exchange (the loose form the
    // codec-selection path needs; it has no address at that point).
    bool negotiated_recent() const;
    bool negotiated(const uint8_t bd[6]) const;

    // Remember a frame we transmitted, and test whether an inbound frame is
    // our own echo looping back through l2cu_process_echo_data. CRC + length
    // is enough: the echo is byte-identical. A match is consumed once.
    void note_tx(const uint8_t* frame, size_t len);
    bool is_own_echo(const uint8_t* frame, size_t len);

    // Total frames decoded, for diagnostics.
    void note_req() { ++req_total_; }
    void note_rsp() { ++rsp_total_; }
    unsigned req_total() const { return req_total_; }
    unsigned rsp_total() const { return rsp_total_; }

private:
    static bool bd_eq(const uint8_t* a, const uint8_t* b);
    Link links_[kMaxLinks];
    Link* recent_neg_;
    struct { uint16_t crc; uint16_t len; } own_[kTxRing];
    unsigned own_n_;
    unsigned req_total_;
    unsigned rsp_total_;
};

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_STATE_H
