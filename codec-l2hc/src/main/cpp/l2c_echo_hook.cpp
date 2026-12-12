// 作者：LostMyMind
#include "l2c_echo_hook.h"

#include <atomic>
#include <string.h>
#include <time.h>

#include "elf_symbols.h"
#include "l2c_echo_protocol.h"
#include "l2c_echo_rsp.h"
#include "l2c_echo_state.h"
#include "l2c_sdp_forge.h"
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

// 配对期握手包（SDP 0xFE35 注入 + msgid 1/35/17/44/45）恒发送：
// 这是 HIECHO 握手本体，不是可关实验。2026-12-11 22:30 移除 kPairingFramesOn
// 开关，所有发送点改为无条件执行（详见 docs/route-fix-teardown-and-build.md §1.4）。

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
// 512 字节不是随手写的：耳机最长的一帧是 138 字节的 AT+XSHUAWEIF 请求，
// 「原样退回请求体」那条规则要求缓冲装得下整个应答。
//
uint8_t s_response[512];
uint8_t s_request[64];
// 主动路径单独用一块暂存区：bta_av_conn_cback 与 L2CAP 回声数据回调可能在不同线程上运行，
// 因此不能共用同一个请求缓冲区。
//
uint8_t s_proactive[64];
// 配对期我们自己主动发出的帧（能力请求、msgid 35/17/44、音频能力请求），
// 走 L2CAP 回调线程。
uint8_t s_out[64];
// 应答体暂存区。规则里有「原样退回请求体」这一条，所以它要装得下整个请求
// （耳机最长的一帧是 138 字节的 AT+XSHUAWEIF）。同样只跑在 L2CAP 线程上。
uint8_t s_payload[512];

unsigned int s_cap_logs;
unsigned int s_sid_logs;
unsigned int s_echo_logs;
unsigned int s_ack_logs;
unsigned int s_at_logs;

// msgid 35 的 mode 字段。老项目配置里是 1，华为真机发的也是 1。
//
constexpr uint8_t kDescMode = 1;

// 能力请求最多问两次：一次在 AVDTP 建链时（华为的做法，比耳机先开口），
// 一次在应答耳机的能力请求之后（老项目的做法）。两次都失败就不再问。
//
constexpr unsigned kMaxCapAsks = 2;

// bta_av_conn_cback 的 event 是 AVDTP 控制事件。ROM 0x6622c0 的分支与
// AOSP avdt_api.h 一致：0x10=AVDT_CONNECT_IND_EVT，0x11=AVDT_DISCONNECT_IND_EVT。
// 文档早期把 0x16 误写成断连；真机日志里 proactive a=9 是 CLOSE_CFM，
// 发生在关蓝牙时，不是建链。
constexpr uint8_t kAvdtConnectEvt = 0x10;
constexpr uint8_t kAvdtDisconnectEvt = 0x11;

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

// ---- 配对期的主动帧 -------------------------------------------------
//
// 全部移植自老项目 hiecho.c 的 send_msg() / cap_send() / desc_send() /
// adv_send() / acct_send() / audio_cap_req_send()，帧的字节与线上抓包一致。
//

// msgid 1：问对端实现了哪些服务（SID 列表）。
// 只应答是不够的 —— 华为那边 hwHiechoServiceCap() 只有在「应答过」的那一半
// 才会走到 hwHiechoServiceInitSend()，而 msgid 35 正是从那里发出来的。
// 老项目的原话：「So we have to ask as well」。
void cap_send(Link* lk, uint8_t* buf, size_t cap) {
    if (!lk || !buf) return;
    const int len = build_cap_request(buf, cap);
    if (len <= 0) return;
    if (!send_request(lk->bd, buf, len)) return;   // 没发出去就不计数
    ++lk->cap_asks;
    port::info("echo_cap_sent", len, static_cast<int>(lk->cap_asks));
}
// msgid 17：宣告本机服务。value[0] = 2，其后 38 字节。
// 老项目没有本机地址可填，留零：填错地址比留空更糟，耳机两边都照收。
void adv_send(Link* lk) {
    if (!lk) return;
    uint8_t value[39];
    memset(value, 0, sizeof(value));
    value[0] = 2;
    const int len = build_msgid_frame(kSvcPairConn, kCmdSevAdv, kMsgSevAdv,
                                      value, sizeof(value), s_out, sizeof(s_out));
    if (len > 0) send_request(lk->bd, s_out, len);
}

// msgid 44：账号哈希。value[0] = 4，其后 32 字节。
// 真正的账号 id 我们没有，所以发零 —— 要紧的是这条消息本身，不是那串数。
void acct_send(Link* lk) {
    if (!lk) return;
    uint8_t value[33];
    memset(value, 0, sizeof(value));
    value[0] = 4;
    const int len = build_msgid_frame(kSvcPairConn, kCmdAcctHash, kMsgAcctHash,
                                      value, sizeof(value), s_out, sizeof(s_out));
    if (len > 0) send_request(lk->bd, s_out, len);
}

// 我们自己的 msgid 35：设备描述。
//
// 这是融合配对的触发开关。华为的 hwHiechoServiceInitSend() 在对端的能力列表
// 到达之后只发这一条消息，而耳机就是靠它开始整套 fusion-pair 对话。
// 老项目的原话：「Nothing else in the sequence matters until this one has been sent.」
void desc_send(Link* lk) {
    if (!lk || lk->sent_desc) return;
    const int len = build_desc_request(s_out, sizeof(s_out), kDescMode);
    if (len <= 0) return;
    if (!send_request(lk->bd, s_out, len)) return;
    lk->sent_desc = true;
    port::info("echo_desc_sent", len, kMsgDeviceDesc);
    // 老项目：msgid 35 之后紧接着这两条。
    adv_send(lk);
    acct_send(lk);
}

// msgid 35 的门控。移植自老项目的 desc_tick()：
// 必须等对端的 SID 列表（含 9）到齐、并且我们的问题被应答了才发。
// 老项目注释说得很清楚，华为只在对端「应答」的那一半才走到这里，
// 要求那个应答复现了华为的顺序；试过 svc/cmd 0x23/0x23、0x09/0x23 等八种
// 组合，耳机一个都不理 —— 问题出在顺序，不在地址。
void desc_tick(Link* lk) {
    if (!lk || lk->sent_desc) return;
    if (lk->sid_n == 0) return;       // 对端还没声明自己的 SID
    if (!lk->cap_acked) return;       // 我们的问题还没被应答
    bool has9 = false;
    for (uint8_t i = 0; i < lk->sid_n; ++i) {
        if (lk->sids[i] == 9) { has9 = true; break; }
    }
    if (!has9) {
        // 华为那边也是卡在 SID 9 上，不再重试。
        lk->sent_desc = true;
        port::info("echo_desc_skipped", lk->sid_n, 0);
        return;
    }
    desc_send(lk);
}

// 我们自己的 msgid 45：音频能力请求。原生发起的形状 —— 四个 TLV，25 字节，
// 没有 [msgType][len] 前缀。
void audio_cap_req_send(Link* lk) {
    if (!lk || lk->sent_caps) return;
    lk->sent_caps = true;
    uint8_t caps[kAudioCapLen];
    memcpy(caps, lk->has_caps ? lk->caps : kAudioCapDefault, sizeof(caps));
    const int len = build_audio_cap_request(s_out, sizeof(s_out), caps);
    if (len > 0) {
        send_request(lk->bd, s_out, len);
        port::info("echo_audiocap_sent", len, lk->has_caps ? 1 : 0);
    }
}

// 记下对端通告的 SID 列表，并打一行诊断。
// 十个数，每个是一个服务号；hwHiechoIsSupportSid() 逐个比对，
// 所以顺序无所谓，0xFF 只是填充。
void note_peer_sids(Link* lk, const uint8_t* value, size_t vl) {
    const bool has9 = note_sids(lk, value, vl);
    if (!value || vl == 0 || vl > 10) return;
    port::info("echo_peer_sids", static_cast<int>(vl), has9 ? 1 : 0);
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
            Link* lk = state.link(bd, true, now_ms());

                        // 对方应答我们自己的 svc 1 / cmd 1 能力请求：这就是放行
                        // msgid 35 的那一半。
            if (lk && data[1] == kSvcServiceCap && data[2] == kCmdServiceCap) {
                const size_t plen = static_cast<size_t>(len) - 5;
                if (plen >= 3) {
                    uint8_t sids[10];
                    const int n = decode_sid_list(data + 3, plen, sids, sizeof(sids));
                    if (n > 0) note_peer_sids(lk, sids, static_cast<size_t>(n));
                }
                lk->cap_acked = true;
                port::info("echo_cap_acked", static_cast<int>(len), 1);
            }

                        // 对方应答我们自己的 Echo1 请求：若带有数据块，说明交换完成。
                        //
            Echo1 peer{};
            if (decode_peer_echo1(data, len, &peer) == 0) {
                if (lk) {
                    lk->got_sdp = true;
                    lk->negotiated = true;
                    lk->peer = peer;
                    state.note_negotiated(lk);
                }
                port::info("echo_negotiated_rsp", id, peer.product);
            }

                        // msgid 35 的门控在这里也要跑一遍：我们的问题被应答，
                        // 就是该发它的时候了。
            desc_tick(lk);
        } else if (data[0] == kReqMagic) {
                        // 诊断：尽早记录每条入站请求（a=(magic<<8|svc)，b=(cmd<<8|len_lo)）。
            if (state.req_total() < 40)
                port::info("echo_rx_req", (data[0] << 8) | data[1], (data[2] << 8) | (len & 0xFF));
            Link* lk = state.link(bd, true, now_ms());
            if (lk) {
                lk->seen = true;
                ++lk->req;
                        // 第一帧 Hiecho：耳机刚做完它的 SDP 查询（什么也没查到），
                        // AVDTP 还没开始。这是唯一还能改变耳机通告内容的时刻，
                        // 所以往手机的 SDP 数据库里补一条 0xFE35 记录。
                if (lk->req == 1) sdp_forge_trigger();
            }
            state.note_req();

                        // 应答体。规则全部来自 l2c_echo_rsp.cpp，逐条对着
                        // 华为真机与老项目的抓包核过。Echo1 的应答也在这里，
                        // 不另开一条路 —— 同一帧只能有一个应答。
            if (len > 5) {
                const size_t plen = static_cast<size_t>(len) - 5;
                RspRule rule = kRuleNone;
                const int blen = build_rsp(&state, lk, data[1], data[2], data + 3,
                                           plen, s_payload, sizeof(s_payload),
                                           &rule);
                if (blen > 0 && echo_response && bd) {
                    const int rlen = build_response(data, s_payload,
                                                    static_cast<size_t>(blen),
                                                    s_response, sizeof(s_response));
                    if (rlen > 0) {
                        echo_response(bd, static_cast<int>(id), s_response,
                                      static_cast<uint16_t>(rlen));
                        state.note_tx(s_response, static_cast<size_t>(rlen));
                        if (s_ack_logs < 16) {
                            ++s_ack_logs;
                            port::info("echo_rsp_sent", (data[1] << 8) | data[2],
                                       static_cast<int>(rule));
                        }
                        if (rule == kRuleEcho1 && s_echo_logs < 8) {
                            ++s_echo_logs;
                            port::info("echo_sdp_answered", id, rlen);
                        }
                        if (rule == kRuleSid && s_sid_logs < 8) {
                            ++s_sid_logs;
                            port::info("echo_sid_rsp", rlen, static_cast<int>(len));
                        }
                        if (rule == kRuleAudioCap && s_cap_logs < 8) {
                            ++s_cap_logs;
                            port::info("echo_audio_cap_rsp", s_payload[3],
                                       s_payload[7]);
                        }
                        if (rule == kRuleAt && s_at_logs < 8) {
                            ++s_at_logs;
                            port::info("echo_at_rsp", static_cast<int>(data[2]),
                                       rlen);
                        }
                    }
                }
            }

                        // 我们的能力请求：问对端实现了哪些 SID。
                        // 华为从 ACL_CONNECTED 广播里就发这条（比耳机先开口），
                        // 老项目是在应答耳机的请求之后再问。两种顺序都成，
                        // 这里先在 AVDTP 建链时问过一次（见 hook_conn_cb），
                        // 没被应答就再问一次。
            if (lk && !lk->cap_acked && lk->cap_asks < kMaxCapAsks &&
                data[1] == kSvcServiceCap && data[2] == kCmdServiceCap) {
                cap_send(lk, s_out, sizeof(s_out));
            }

                        // 音频 SDP 交换完成后，华为会发自己的 msgid 45 请求并
                        // 注册回调。我们照做。
            if (lk && lk->negotiated) audio_cap_req_send(lk);

                        // 如果我们还没发过言，就轮到自己：耳机只有在手机发出
                        // Echo1 之后才会启动 codec 发现。
            if (lk && lk->seen && !lk->negotiated && !lk->sent_sdp) {
                int qlen = build_echo1_request(s_request, sizeof(s_request),
                                                kDefaultEcho1);
                if (qlen > 0) {
                    lk->sent_sdp = true;
                    send_request(bd, s_request, qlen);
                }
            }

                        // msgid 35 的门控。
            desc_tick(lk);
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

        // G1：物理断连时清掉该地址的握手状态。摘耳机→重戴通常只有几秒，
        // 小于 kIdleMs=30s；不清的话 seen/sent_sdp/negotiated 会残留，
        // 重连的 conn_cb 会被旧状态挡住，主动 Echo1 发不出去。
        if (event == kAvdtDisconnectEvt) {
            state.reset_handshake(bd);
            port::info("echo_reset_on_disconnect", scb_index, event);
        } else {
            // G1b：0x10 建链事件也要重置一次。14:42 失败样本证明：
            // 断连重置后、物理重连前，耳机还会发残留 Echo 帧，把 negotiated
            // 重新置 true；若只在断连时清，0x10 建链时主动 Echo1 仍被挡住。
            // 这里是新 AVDTP 会话的起点，必须重新建立本会话的握手状态。
            if (event == kAvdtConnectEvt) {
                state.reset_handshake(bd);
                port::info("echo_reset_on_connect", scb_index, event);
            }

            // 兜底：后台重试线程可能已经放弃（SDP 服务起来得太晚）。
            // AVDTP 建链时再试一次 —— 至少比第一帧 Hiecho 早。
            sdp_forge_trigger();
            Link* lk = state.link(bd, true, now_ms());

            // 只在新 AVDTP 连接事件发主动 Echo1。旧代码对所有 event 都试，
            // 真机日志里的 proactive a=9（CLOSE_CFM）就是关蓝牙时误发。
            // sent_sdp/negotiated 是幂等闸门；seen 不能挡主动握手，
            // 因为物理重连时耳机先开口会先置 seen。
            if (event == kAvdtConnectEvt && lk && !lk->sent_sdp && !lk->negotiated) {
                int qlen = build_echo1_request(s_proactive, sizeof(s_proactive),
                                               kDefaultEcho1);
                if (qlen > 0) {
                    if (send_request(bd, s_proactive, qlen)) {
                        lk->sent_sdp = true;
                        port::info("echo_proactive", event, qlen);
                    }
                }
            }
                        // 华为手机在 ACL_CONNECTED 广播里就发这条能力请求，
                        // 比耳机先开口。这一步不能省：msgid 35 只在
                        // 「我们的问题被应答」之后才发得出去。
                        // 用 s_proactive 而不是 s_out：这个回调跑在 AVDTP 线程上，
                        // 与 L2CAP 回声回调不是同一个线程，不能共用暂存区。
            if (lk && !lk->cap_acked && lk->cap_asks < kMaxCapAsks)
                cap_send(lk, s_proactive, sizeof(s_proactive));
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
    constexpr size_t kQueryCount = sizeof(queries) / sizeof(queries[0]);
        // conn_cback 是可选的：栈版本隐藏时主动 Echo1 降级，
        // 但被动握手与其余路径仍然工作。
    size_t found = port::resolve_symbols(stack.image, stack.base, queries, kQueryCount);
    port::info("echo_symbols", static_cast<int>(found), static_cast<int>(kQueryCount));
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

    // SDP 数据库的 API。这三个符号是「配对期注入」的另一半：
    // 少了它们，耳机的 0xFE35 查询仍然是零条记录。
    sdp_forge_install(stack);
    // 进程启动即伪造（失败则后台重试）。必须早于耳机的 SDP 查询 ——
    // 否则第一次协商只会落到 AAC，之后再切 L2HC 就是重协商，
    // 对端能力块与握手状态不同步，声音就会出问题。
    sdp_forge_start_early();

    g_installed.store(true);
    port::info("echo_installed", 0, 0);
        // 仅当数据通道至少已就绪时才安装。
    return send_peer_req != nullptr && find_lcb_by_bd != nullptr;
}

void set_enabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
}

bool is_enabled() { return g_enabled.load(std::memory_order_relaxed); }

}  // namespace echo
}  // namespace l2hc
