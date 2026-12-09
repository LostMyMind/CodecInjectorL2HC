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
};

class State {
public:
    State();

    // 为这个地址查找或创建槽位。过期会话（空闲 > kIdleMs）会重置，
    // 避免「negotiated」标志在一次重连后依然残留。
    Link* link(const uint8_t bd[6], bool create, uint32_t now_ms);

    // 是否有任意链路完成了 audio-SDP 交换（codec 选择路径需要的宽松形式；
    // 那一刻它还没有地址）。
    bool negotiated_recent() const;
    bool negotiated(const uint8_t bd[6]) const;

    // 记住我们发出的一帧，并检测入站帧是否是从 l2cu_process_echo_data
    // 回环回来的、我们自己的回声。CRC + 长度足够判断：回声是逐字节相同的。
    // 命中后只消费一次。
    void note_tx(const uint8_t* frame, size_t len);
    bool is_own_echo(const uint8_t* frame, size_t len);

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

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_STATE_H
