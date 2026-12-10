// 作者：LostMyMind
// Hiecho 请求 -> 应答的映射规则。
//
// 每一条规则都对应华为手机上的一个组合器（P50 Pocket 的
// hwHiechoProcessParseData、P60 的 Comb 类），线上抓包逐条核对过：
//   G:/L2HC/work/logs/huawei/bt_log/btsnoop_hci_20261108_191615.log —— 华为真机
//   G:/L2HC/work/logs/xiaomi/btsnoop_fe35.log   —— 老项目在小米上跑通的那次会话
//
// 规则与真机有分歧的地方，一律以华为真机为准：耳机是按真机的行为写的。
#ifndef L2HC_L2C_ECHO_RSP_H
#define L2HC_L2C_ECHO_RSP_H

#include <stddef.h>
#include <stdint.h>

#include "l2c_echo_state.h"

namespace l2hc {
namespace echo {

// 命中的规则编号，诊断用。
enum RspRule {
    kRuleNone = 0,
    kRuleSid = 1,       // svc 1 / cmd 1：服务能力列表
    kRuleEcho1 = 2,     // svc 5 / cmd 1：Echo1 音频 SDP 块
    kRuleAudioCap = 3,  // svc 8 / cmd 0x0a：音频能力
    kRuleAt = 4,        // svc 4 / cmd 3：AT 隧道
    kRuleResult = 5,    // 单字节状态字段 -> result TLV 0x7F
    kRuleGeneric = 6,   // 通用应答 [msgid][01 00][00]
    kRuleEcho = 7,      // 原样退回请求体
};

// 请求载荷 -> 应答载荷。
// `payload` 是整帧去掉 [magic][svc][cmd] 与尾部 CRC 之后的部分，
// 也就是 [type][len:u16le][value...] 这一串 TLV。
// 返回应答载荷长度；-1 表示保持沉默（对端什么都不该收到）。
// `rule` 带回命中的规则编号，可以为 nullptr。
int build_rsp(State* state, Link* lk, uint8_t svc, uint8_t cmd,
              const uint8_t* payload, size_t payload_len, uint8_t* out, size_t cap,
              RspRule* rule);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_RSP_H
