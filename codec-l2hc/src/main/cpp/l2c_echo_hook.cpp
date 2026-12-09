// 作者：LostMyMind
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
// 足够早，能在 GET_CAPABILITIES 之前注入我们的 Echo1。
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

// 输出暂存区：回声处理在 L2CAP 线程上运行，用文件级缓冲区是安全的，且能保持回调栈帧精简。
//
uint8_t s_response[64];
uint8_t s_request[64];
// 主动路径单独用一块暂存区：bta_av_conn_cback 与 L2CAP 回声数据回调可能在不同线程上运行，
// 因此不能共用同一个请求缓冲区。
//
uint8_t s_proactive[64];

// msgid 45 = svc 0x08 / cmd 0x0a：音频能力交换。耳机在 SET_CONFIGURATION 之前问一次、之后紧接着再问一次；
// 华为手机两次都用 13 字节的扁平化值应答。若不回答，耳机就缺少它在接受媒体流前要读取的参数。
//
//
constexpr uint8_t kSvcAudioCap = 0x08;
constexpr uint8_t kCmdAudioCap = 0x0a;
constexpr uint8_t kMsgAudioCap = 0x2d;
constexpr size_t kAudioCapLen = 13;
// FreeClip 2 向华为手机上报的值：value 19、absVolume 1、join 385 ms，music / HWA / other 各 280 ms。
//
constexpr uint8_t kAudioCapDefault[kAudioCapLen] = {
    0x13, 0x00, 0x00, 0x00, 0x01, 0x81, 0x01,
    0x18, 0x01, 0x18, 0x01, 0x18, 0x01};
unsigned int s_cap_logs;

// msgid 1 = svc 0x01 / cmd 0x01：服务 capability 列表。耳机询问手机实现了哪些 Hiecho 服务（SID）；
// 华为手机用字面列表 1..10 应答（HwHiechoServiceEx.mServiceCap）。SID 10 是音频通路，所以空答或漏答会让
// 耳机缺少所需的音频服务。这是每次连接的第一条消息。
//
//
constexpr uint8_t kSvcServiceCap = 0x01;
constexpr uint8_t kCmdServiceCap = 0x01;
constexpr uint8_t kMsgServiceCap = 0x01;
constexpr uint8_t kServiceCap[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
unsigned int s_sid_logs;
unsigned int s_ack_logs;

bool send_request(const uint8_t* bd, const uint8_t* frame, int len) {
    if (!send_peer_req || !find_lcb_by_bd || !bd || len <= 0) return false;
        // tBT_TRANSPORT_BR_EDR = 1。按地址解析 lcb，而不是去读 lcb+0x38：不依赖结构体布局。
        //
    void* lcb = find_lcb_by_bd(bd, 1);
    if (!lcb) {
                // 当没有 LCB 时，这个函数会在每个 10 ms A2DP 发包 tick 上触发；
                // 无条件打印会把 logcat 刷爆，并拖累正在给我们音频补 padding 的同一个线程。
                // 节流为每 10 秒一行（1024 次调用）。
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
                // 在栈的回声表里回环的、我们自己发出的帧，要在它们引发无限请求/响应风暴之前丢弃。
                //
        if (data[0] == kReqMagic && state.is_own_echo(data, len)) {
            port::info("echo_own_dropped", id, len);
            handled = true;  // 吞掉：也不回喂给栈
        } else if (data[0] == kRspMagic) {
                        // 诊断：尽早记录每条入站响应（a=(svc<<8|cmd)，b=len）。
            if (state.rsp_total() < 40)
                port::info("echo_rx_rsp", (data[1] << 8) | data[2], len);
            state.note_rsp();
                        // 对方应答我们自己的 Echo1 请求：若带有数据块，说明交换完成。
                        //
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
                        // 诊断：尽早记录每条入站请求（a=(magic<<8|svc)，b=(cmd<<8|len_lo)）。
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
                int peer_len = static_cast<int>(len) - 3 - 2;  // 去掉头部 + 校验
                if (decode_peer_echo1(data + 3, peer_len, &peer) == 0) {
                    if (lk) {
                        lk->got_sdp = true;
                        lk->peer = peer;
                    }
                                        // 用我们自己的数据块应答；标记交换完成。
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

                        // msgid 1：应答服务 capability 列表。耳机每次连接最先问这个，华为手机应答 1..10。
                        //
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

                        // 注意：曾尝试在 msgid 45 上主动重问 msgid 1，但已回退：
                        // 耳机会应答（echo_rx_rsp svc1/cmd1，18 字节），但 ROM 在已有 Hiecho 链路上
                        // 不会依据这个响应重建 codec selectable 列表 —— L2HC 依然回落到 AAC。
                        // 栈只在全新的 A2DP 连接建立期间读取 SID 10。
                        //

                        // msgid 45：应答耳机在 SET_CONFIGURATION 前后询问的音频能力交换。
                        // 华为手机对两者都应答。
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

                        // 对其它一切消息做通用应答，仿照 P50 Pocket 的 Java 默认分支
                        // (hwHiechoProcessParseData)：回复 [msgType][len=1][0x00]，其中 msgType 是请求的首个
                        // payload 字节。若对方完全收不到应答，它会认为手机没在监听，从而停止使用刚询问过的服务。
                        //
                        //
            const bool known =
                (data[1] == kSvcServiceCap && data[2] == kCmdServiceCap) ||
                (data[1] == kSvcAudioCap && data[2] == kCmdAudioCap) ||
                                // 按身份（而非仅按 payload 形状）排除 Echo1 的 svc/cmd：
                                // 某些 svc5/cmd1 帧携带其它 TLV，用通用应答回复会破坏音频-SDP 交换。
                                //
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

                        // 如果我们还没发过言，就轮到自己：耳机只有在手机发出 Echo1 之后才会启动 codec 发现。
                        //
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

        // 始终转发给原回调，让栈自身的 JNI 回声传递继续工作。
        //
    if (original_data_cb) original_data_cb(addr, len, data, id);
    (void)handled;
}

// AVDTP 链路建立时的主动 Echo1。被动路径要等对方先开口（lk->seen），这会把我们的 SDP 交换 ——
// 进而把耳机的 L2HC 能力通告 —— 推到初始 codec 协商之后。
// 通过在 AVDTP 信令链路刚建立时就发出同样的 Echo1 请求，L2HC 能在连接时就出现在 selectable
// capability 中，匹配让 SSC 能干净建立软件会话的「新连接 current」时序。
//
//
//
//
// 保护措施：
//   - 每个对方每次会话只尝试一次（sent_sdp），与被动路径一致；
//   - 仅当发送确实成功（解析到 LCB）才置 sent_sdp，这样过早调用、没有 LCB 时
//     仍保留被动重试机会；
//   - 仅在启用时执行；事件始终转发给原回调。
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
        // conn_cback 是可选的：若这个栈版本隐藏了它，主动 Echo1 就不可用，
        // 但原被动路径仍然工作。
    size_t found = port::resolve_symbols(stack.image, stack.base, queries, 5);
    port::info("echo_symbols", static_cast<int>(found), 5);
        // 四个核心符号必须解析成功；缺一个就无法维持被动握手。
        //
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

        // AVDTP 链路建立时挂主动 Echo1。与被动路径独立安装：
        // 即便 data_cb 挂钩失败，一个较早的 Echo1 仍可能有用。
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
        // 仅当数据通道至少已就绪时才安装。
    return send_peer_req != nullptr && find_lcb_by_bd != nullptr;
}

void set_enabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
}

bool is_enabled() { return g_enabled.load(std::memory_order_relaxed); }

bool negotiated_recent() { return state.negotiated_recent(); }

}  // namespace echo
}  // namespace l2hc
