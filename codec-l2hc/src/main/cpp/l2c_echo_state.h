// 作者：LostMyMind
// 按对方划分的 Hiecho 会话状态。按地址隔离，一副耳机的握手绝不会
// 给另一副耳机错误地激活 codec 行为。纯逻辑层：挂钩层把解析好的帧
// 加上栈回调给出的 RawAddress 喂进来即可。
#ifndef L2HC_L2C_ECHO_STATE_H
#define L2HC_L2C_ECHO_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "l2c_echo_protocol.h"

namespace l2hc {
namespace echo {

constexpr size_t kMaxLinks = 8;
constexpr uint32_t kIdleMs = 30000u;   // 开启新会话的空闲间隔
constexpr size_t kTxRing = 32;         // 自己发帧的 CRC 环，用于回声过滤

struct Link {
    uint8_t bd[6];
    bool used;
    uint32_t last_ms;
    unsigned req;
    unsigned rsp;
    bool seen;           // 至少收到过这个对方的一帧 Hiecho
    bool sent_sdp;       // 我们已经发出 Echo1 请求
    bool got_sdp;        // 对方发来了它的 Echo1 块
    bool negotiated;     // audio-SDP 交换完成
    Echo1 peer;          // 从这个对方解出的最后一个块

    // —— 配对期的状态，移植自老项目 hiecho.c 的 hlink_t ——
    //
    uint8_t sids[10];    // 对端通告的 SID 列表
    uint8_t sid_n;       // 列表长度
    unsigned cap_asks;   // 我们主动问过几次对端的能力列表
    bool cap_acked;      // 对端应答了我们的能力请求
    bool sent_desc;      // 我们已经发出 msgid 35（设备描述）
    bool sent_caps;      // 我们已经主动发出自己的 msgid 45 请求
    uint8_t caps[13];    // 对端上报的音频能力（扁平化）
    bool has_caps;       // 对端的能力值是有效的（否则用抓包得到的默认值）
};

class State {
public:
    State();

    // 为这个地址查找或创建槽位。过期会话（空闲 > kIdleMs）会重置，
    // 避免「negotiated」标志在一次重连后依然残留。
    Link* link(const uint8_t bd[6], bool create, uint32_t now_ms);

    // 物理断连后只清握手状态，保留 bd/used/last_ms。
    // 否则摘戴间隔 < kIdleMs 时，断连前后的 Echo 帧会共用同一套
    // seen/sent_sdp/negotiated，重连时主动 Echo1 被旧状态挡住。
    void reset_handshake(const uint8_t bd[6]);

    // 是否有任意链路完成了 audio-SDP 交换（codec 选择路径需要的宽松形式；
    // 那一刻它还没有地址）。
    bool negotiated_recent() const;
    bool negotiated(const uint8_t bd[6]) const;
    // 最近一次完成 audio-SDP 交换的对方地址；空间音效命令注入要沿这条
    // 已建立的 Hiecho 链路发送。没有命中返回 false。
    bool recent_bd(uint8_t out[6]) const;

    // 记住我们发出的一帧，并检测入站帧是否是从 l2cu_process_echo_data
    // 回环回来的、我们自己的回声。CRC + 长度足够判断：回声是逐字节相同的。
    // 命中后只消费一次。
    void note_tx(const uint8_t* frame, size_t len);
    bool is_own_echo(const uint8_t* frame, size_t len);

    // 记住最近一次完成音频 SDP 交换的链路。codec 选择路径用的是这个宽松形式
    // （那一刻还没有地址）。
    void note_negotiated(Link* lk);

    // 已解码帧总数，用于诊断。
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

// 记下对端通告的 SID 列表。返回列表里有没有 SID 9 ——
// msgid 35 的门控要靠它（华为那边也是卡在 SID 9 上）。
bool note_sids(Link* lk, const uint8_t* value, size_t vl);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_STATE_H
