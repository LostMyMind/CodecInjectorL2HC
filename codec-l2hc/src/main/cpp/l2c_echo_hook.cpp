#include "l2c_echo_hook.h"

#include <atomic>
#include <string.h>
#include <time.h>

#include "elf_symbols.h"
#include "l2c_echo_protocol.h"
#include "l2c_echo_state.h"
#include "port_api.h"

namespace l2hc {
namespace echo {
namespace {

// l2c_echo_data_cb(const RawAddress& addr, uint16_t len, uint8_t* data, uint16_t id)
using EchoDataCb = void (*)(const void*, uint16_t, uint8_t*, uint16_t);
// l2cu_send_peer_echo_req(tL2C_LCB* lcb, uint8_t* data, uint16_t len)
using SendPeerReq = void (*)(void*, uint8_t*, uint16_t);
// l2c_echo_response(const RawAddress& addr, int id, uint8_t* data, uint16_t len) -> int
using EchoResponse = int (*)(const void*, int, const uint8_t*, uint16_t);
// l2cu_find_lcb_by_bd_addr(const RawAddress& addr, tBT_TRANSPORT transport) -> tL2C_LCB*
using FindLcbByBd = void* (*)(const void*, int);
// bta_av_conn_cback(uint8 handle, const RawAddress& addr, uint8 event,
//                   tAVDT_CTRL* ctrl, uint8 scb_index)  -- AVDTP link-up,
// early enough to inject our Echo1 before GET_CAPABILITIES.
using AvdtConnCb = void (*)(uint8_t, const void*, uint8_t, void*, uint8_t);

constexpr char kSymDataCb[] = "_ZL16l2c_echo_data_cbRK10RawAddresstPhh";
constexpr char kSymSendReq[] = "_Z23l2cu_send_peer_echo_reqP8tL2C_LCBPht";
constexpr char kSymResponse[] = "_ZL17l2c_echo_responseRK10RawAddressiPht";
constexpr char kSymFindLcb[] = "_Z24l2cu_find_lcb_by_bd_addrRK10RawAddress13tBT_TRANSPORT";
constexpr char kSymConnCb[] = "_Z17bta_av_conn_cbackhRK10RawAddresshP10tAVDT_CTRLh";

std::atomic<bool> g_enabled{true};
std::atomic<bool> g_installed{false};

EchoDataCb original_data_cb = nullptr;
SendPeerReq send_peer_req = nullptr;
EchoResponse echo_response = nullptr;
FindLcbByBd find_lcb_by_bd = nullptr;
AvdtConnCb original_conn_cb = nullptr;

State state;

uint32_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint32_t>(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

// Output scratch: echo processing runs on the L2CAP thread, so file-scope
// buffers are safe and keep the callback frame small.
uint8_t s_response[64];
uint8_t s_request[64];
// Separate scratch for the proactive path: bta_av_conn_cback and the L2CAP
// echo data callback can run on different threads, so they must not share the
// request buffer.
uint8_t s_proactive[64];

// msgid 45 = svc 0x08 / cmd 0x0a: the audio-capability exchange. The earbud asks
// once before SET_CONFIGURATION and again right after it; a Huawei phone answers
// both with a 13-byte flattened value. Skipping it leaves the sink without the
// parameters it reads before accepting media.
constexpr uint8_t kSvcAudioCap = 0x08;
constexpr uint8_t kCmdAudioCap = 0x0a;
constexpr uint8_t kMsgAudioCap = 0x2d;
constexpr size_t kAudioCapLen = 13;
// What a FreeClip 2 reports to a Huawei phone: value 19, absVolume 1,
// join 385 ms, music / HWA / other 280 ms each.
constexpr uint8_t kAudioCapDefault[kAudioCapLen] = {
    0x13, 0x00, 0x00, 0x00, 0x01, 0x81, 0x01,
    0x18, 0x01, 0x18, 0x01, 0x18, 0x01};
unsigned int s_cap_logs;

// msgid 1 = svc 0x01 / cmd 0x01: the service-capability list. The earbud asks
// which Hiecho services (SIDs) the phone implements; a Huawei phone answers with
// the literal list 1..10 (HwHiechoServiceEx.mServiceCap). SID 10 is the audio
// path, so an empty or missing answer leaves the earbud without the audio
// service it needs. This is the first message of every connection.
constexpr uint8_t kSvcServiceCap = 0x01;
constexpr uint8_t kCmdServiceCap = 0x01;
constexpr uint8_t kMsgServiceCap = 0x01;
constexpr uint8_t kServiceCap[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
unsigned int s_sid_logs;
unsigned int s_ack_logs;

bool send_request(const uint8_t* bd, const uint8_t* frame, int len) {
    if (!send_peer_req || !find_lcb_by_bd || !bd || len <= 0) return false;
    // tBT_TRANSPORT_BR_EDR = 1. Resolve lcb from the address rather than
    // reading lcb+0x38: no struct layout dependency.
    void* lcb = find_lcb_by_bd(bd, 1);
    if (!lcb) {
        // This fires on every 10 ms A2DP enqueue tick when no LCB is present;
        // logging it unconditionally floods logcat and loads the same thread
        // that pads our audio. Throttle to one line per 10 s (1024 calls).
        static unsigned int missing_logs;
        if ((missing_logs++ & 0x3ff) == 0)
            port::info("echo_lcb_missing", 0, 0);
        return false;
    }
    send_peer_req(lcb, const_cast<uint8_t*>(frame), static_cast<uint16_t>(len));
    state.note_tx(frame, static_cast<size_t>(len));
    port::info("echo_req_sent", len, frame[1]);
    return true;
}

void hook_data_cb(const void* addr, uint16_t len, uint8_t* data, uint16_t id) {
    const uint8_t* bd = static_cast<const uint8_t*>(addr);
    bool handled = false;

    if (g_enabled.load(std::memory_order_relaxed) && data && len > 2) {
        // Drop our own frames looping back from the stack's echo table before
        // they can start an infinite request/response storm.
        if (data[0] == kReqMagic && state.is_own_echo(data, len)) {
            port::info("echo_own_dropped", id, len);
            handled = true;  // swallow: do not feed back to the stack either
        } else if (data[0] == kRspMagic) {
            // Diagnostic: log every inbound response early (a=(svc<<8|cmd), b=len).
            if (state.rsp_total() < 40)
                port::info("echo_rx_rsp", (data[1] << 8) | data[2], len);
            state.note_rsp();
            // Peer answering our own Echo1 request: if it carries the block,
            // the exchange is complete.
            Echo1 peer{};
            if (decode_peer_echo1(data, len, &peer) == 0) {
                Link* lk = state.link(bd, true, now_ms());
                if (lk) {
                    lk->got_sdp = true;
                    lk->negotiated = true;
                    lk->peer = peer;
                }
                port::info("echo_negotiated_rsp", id, peer.product);
            }
        } else if (data[0] == kReqMagic) {
            // Diagnostic: log every inbound request early (a=(magic<<8|svc), b=(cmd<<8|len_lo)).
            if (state.req_total() < 40)
                port::info("echo_rx_req", (data[0] << 8) | data[1], (data[2] << 8) | (len & 0xFF));
            Link* lk = state.link(bd, true, now_ms());
            if (lk) {
                lk->seen = true;
                ++lk->req;
            }
            state.note_req();

            if (is_echo1_request(data, len)) {
                Echo1 peer{};
                int peer_len = static_cast<int>(len) - 3 - 2;  // header + crc
                if (decode_peer_echo1(data + 3, peer_len, &peer) == 0) {
                    if (lk) {
                        lk->got_sdp = true;
                        lk->peer = peer;
                    }
                    // Answer with our own block; mark the exchange complete.
                    int rlen = build_echo1_response(data, len, kDefaultEcho1,
                                                    s_response, sizeof(s_response));
                    if (rlen > 0 && echo_response && bd) {
                        echo_response(bd, static_cast<int>(id), s_response,
                                      static_cast<uint16_t>(rlen));
                        state.note_tx(s_response, static_cast<size_t>(rlen));
                        port::info("echo_sdp_answered", id, rlen);
                    }
                    if (lk) lk->negotiated = true;
                    port::info("echo_negotiated_req", id, peer.product);
                }
            }

            // msgid 1: answer the service-capability list. The earbud asks this
            // first on every connection and a Huawei phone answers 1..10.
            if (data[1] == kSvcServiceCap && data[2] == kCmdServiceCap) {
                uint8_t payload[3 + sizeof(kServiceCap)];
                payload[0] = kMsgServiceCap;
                payload[1] = static_cast<uint8_t>(sizeof(kServiceCap) & 0xff);
                payload[2] = 0;
                memcpy(payload + 3, kServiceCap, sizeof(kServiceCap));
                const int rlen = build_response(data, payload, sizeof(payload),
                                                s_response, sizeof(s_response));
                if (rlen > 0 && echo_response && bd) {
                    echo_response(bd, static_cast<int>(id), s_response,
                                  static_cast<uint16_t>(rlen));
                    state.note_tx(s_response, static_cast<size_t>(rlen));
                    if (s_sid_logs < 8) {
                        ++s_sid_logs;
                        port::info("echo_sid_rsp", rlen, len);
                    }
                }
            }

            // NOTE: proactively re-asking msgid 1 on msgid 45 was tried and
            // reverted: the earbud answers (echo_rx_rsp svc1/cmd1, 18 bytes),
            // but the ROM does not rebuild its codec selectable list from that
            // response on an existing Hiecho link -- L2HC still fell to AAC.
            // The stack only reads SID 10 during fresh A2DP connection setup.

            // msgid 45: answer the audio-capability exchange the earbud asks for
            // before and after SET_CONFIGURATION. A Huawei phone replies to both.
            if (data[1] == kSvcAudioCap && data[2] == kCmdAudioCap && len > 5) {
                uint8_t caps[kAudioCapLen];
                const int flat = audio_cap_flatten(data + 3, len - 5, caps);
                if (flat < 0) memcpy(caps, kAudioCapDefault, sizeof(caps));
                uint8_t payload[3 + kAudioCapLen];
                payload[0] = kMsgAudioCap;
                payload[1] = static_cast<uint8_t>(kAudioCapLen & 0xff);
                payload[2] = 0;
                memcpy(payload + 3, caps, sizeof(caps));
                const int rlen = build_response(data, payload, sizeof(payload),
                                                s_response, sizeof(s_response));
                if (rlen > 0 && echo_response && bd) {
                    echo_response(bd, static_cast<int>(id), s_response,
                                  static_cast<uint16_t>(rlen));
                    state.note_tx(s_response, static_cast<size_t>(rlen));
                    if (s_cap_logs < 8) {
                        ++s_cap_logs;
                        port::info("echo_audio_cap_rsp", flat == 0 ? 1 : 0, caps[0]);
                    }
                }
            }

            // Generic acknowledgement for everything else, mirroring the P50
            // Pocket's Java default branch (hwHiechoProcessParseData): reply
            // [msgType][len=1][0x00] where msgType is the request's first
            // payload byte. A peer that gets no answer at all assumes the phone
            // is not listening and stops using the services it just asked about.
            const bool known =
                (data[1] == kSvcServiceCap && data[2] == kCmdServiceCap) ||
                (data[1] == kSvcAudioCap && data[2] == kCmdAudioCap) ||
                // Exclude the Echo1 svc/cmd by identity, not only by payload
                // shape: some svc5/cmd1 frames carry other TLVs, and answering
                // those with the generic ack breaks the audio-SDP exchange.
                (data[1] == kSvcPairConn && data[2] == kCmdSdp);
            if (!known && len > 5) {
                uint8_t ack[4];
                ack[0] = data[3];
                ack[1] = 1;
                ack[2] = 0;
                ack[3] = 0;
                const int rlen = build_response(data, ack, sizeof(ack), s_response,
                                                sizeof(s_response));
                if (rlen > 0 && echo_response && bd) {
                    echo_response(bd, static_cast<int>(id), s_response,
                                  static_cast<uint16_t>(rlen));
                    state.note_tx(s_response, static_cast<size_t>(rlen));
                    if (s_ack_logs < 12) {
                        ++s_ack_logs;
                        port::info("echo_generic_ack", static_cast<int>(data[1]),
                                   static_cast<int>(data[2]));
                    }
                }
            }

            // If we have not spoken yet, take our own turn: the earbud only
            // starts codec discovery once the phone has sent an Echo1.
            if (lk && lk->seen && !lk->negotiated && !lk->sent_sdp) {
                int qlen = build_echo1_request(s_request, sizeof(s_request),
                                                kDefaultEcho1);
                if (qlen > 0) {
                    lk->sent_sdp = true;
                    send_request(bd, s_request, qlen);
                }
            }
        }
    }

    // Always forward to the original callback so the stack's own JNI echo
    // delivery keeps working.
    if (original_data_cb) original_data_cb(addr, len, data, id);
    (void)handled;
}

// Proactive Echo1 on AVDTP link-up. The passive path waits for the peer to
// speak first (lk->seen), which pushes our SDP exchange — and therefore the
// earbud's L2HC capability advertisement — past the initial codec negotiation.
// By sending the same Echo1 request as soon as the AVDTP signaling link comes
// up, L2HC can be present in selectable capabilities at connect time, matching
// the "fresh connection current" timing that lets SSC establish its software
// session cleanly.
//
// Guards:
//   - one attempt per peer per session (sent_sdp), identical to passive path;
//   - only set sent_sdp if send actually succeeded (LCB resolved), so a too-
//     early call with no LCB still leaves the passive retry available;
//   - only when enabled; always forward the event to the original callback.
void hook_conn_cb(uint8_t handle, const void* addr, uint8_t event, void* ctrl,
                  uint8_t scb_index) {
    if (g_enabled.load(std::memory_order_relaxed) && addr) {
        const uint8_t* bd = static_cast<const uint8_t*>(addr);
        Link* lk = state.link(bd, true, now_ms());
        if (lk && !lk->seen && !lk->sent_sdp && !lk->negotiated) {
            int qlen = build_echo1_request(s_proactive, sizeof(s_proactive),
                                           kDefaultEcho1);
            if (qlen > 0) {
                if (send_request(bd, s_proactive, qlen)) {
                    lk->sent_sdp = true;
                    port::info("echo_proactive", event, qlen);
                }
            }
        }
    }
    if (original_conn_cb)
        original_conn_cb(handle, addr, event, ctrl, scb_index);
}

}  // namespace

bool install(const port::StackApi& stack) {
    if (g_installed.load()) return true;
    void* data_cb = nullptr;
    void* send_req = nullptr;
    void* response = nullptr;
    void* find_lcb = nullptr;
    void* conn_cb = nullptr;
    port::SymbolQuery queries[] = {
        {kSymDataCb, &data_cb},
        {kSymSendReq, &send_req},
        {kSymResponse, &response},
        {kSymFindLcb, &find_lcb},
        {kSymConnCb, &conn_cb},
    };
    // conn_cback is optional: if this stack build hides it, proactive Echo1
    // is simply unavailable and the original passive path still works.
    size_t found = port::resolve_symbols(stack.image, stack.base, queries, 5);
    port::info("echo_symbols", static_cast<int>(found), 5);
    // The four core symbols must resolve; a partial set cannot sustain the
    // passive handshake at all.
    if (data_cb && send_req && response && find_lcb) {
        send_peer_req = reinterpret_cast<SendPeerReq>(send_req);
        echo_response = reinterpret_cast<EchoResponse>(response);
        find_lcb_by_bd = reinterpret_cast<FindLcbByBd>(find_lcb);

        void* backup = nullptr;
        if (port::add_hook(data_cb, reinterpret_cast<void*>(&hook_data_cb),
                           &backup) == 0 && backup) {
            original_data_cb = reinterpret_cast<EchoDataCb>(backup);
        } else {
            port::info("echo_hook_failed", 0, 0);
        }
    }

    // Proactive Echo1 hook on AVDTP link-up. Install independently of the
    // passive path: even if data_cb failed, an early Echo1 can still help.
    if (conn_cb && send_peer_req && find_lcb_by_bd) {
        void* conn_backup = nullptr;
        if (port::add_hook(conn_cb, reinterpret_cast<void*>(&hook_conn_cb),
                           &conn_backup) == 0 && conn_backup) {
            original_conn_cb = reinterpret_cast<AvdtConnCb>(conn_backup);
            port::info("echo_conn_installed", 0, 0);
        } else {
            port::info("echo_conn_hook_failed", 0, 0);
        }
    }

    g_installed.store(true);
    port::info("echo_installed", 0, 0);
    // Installed only if at least the data path is live.
    return send_peer_req != nullptr && find_lcb_by_bd != nullptr;
}

void set_enabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
}

bool is_enabled() { return g_enabled.load(std::memory_order_relaxed); }

bool negotiated_recent() { return state.negotiated_recent(); }

}  // namespace echo
}  // namespace l2hc
