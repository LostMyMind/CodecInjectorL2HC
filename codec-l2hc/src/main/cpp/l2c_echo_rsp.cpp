// 作者：LostMyMind
#include "l2c_echo_rsp.h"

#include <string.h>

#include "l2c_echo_protocol.h"

namespace l2hc {
namespace echo {
namespace {

// AT 隧道的回复文本。老项目在小米上跑通的那次会话，线上就是这两句。
//
//   AT+HUAWEIBATTERY=...  ->  "+HUAWEIBATTERY=OK"
//   AT+XSHUAWEIF=...     ->  "+XSHUAWEIF:3,1"
//
// 华为真机对这两条请求是原样退回请求体；老项目换成短回复，小米上一样成。
constexpr char kAtBatteryReply[] = "+HUAWEIBATTERY=OK";
constexpr char kAtXshuaweiReply[] = "+XSHUAWEIF:3,1";

// FreeClip 2 向华为手机上报的值：value 19、absVolume 1、join 385 ms，
// music / HWA / other 各 280 ms。默认值在 l2c_echo_protocol.h 里。

// 通用应答：[msgid][01 00][00]。
// msgid 优先取 (svc,cmd) 表里的那个；不知道这一对就退回请求自己的首字节，
// 和华为默认分支的做法一样。
int generic_ack(uint8_t* out, size_t cap, uint8_t svc, uint8_t cmd,
                const uint8_t* p) {
    static const uint8_t kZero = 0;
    int msgid = msgid_of(svc, cmd);
    if (msgid < 0) msgid = p[0];
    if (msgid <= 0 || msgid > 0xFF) return -1;
    return tlv_put(out, cap, static_cast<uint8_t>(msgid), 1, &kZero);
}

// result TLV：[7F][01 00][value]。
// 对端把它当状态结果收回来，值就是那个状态。
int result_tlv(uint8_t* out, size_t cap, uint8_t value) {
    return tlv_put(out, cap, kMsgResult, 1, &value);
}

}  // namespace

int build_rsp(State* state, Link* lk, uint8_t svc, uint8_t cmd,
              const uint8_t* payload, size_t payload_len, uint8_t* out, size_t cap,
              RspRule* rule) {
    if (rule) *rule = kRuleNone;
    if (!state || !lk || payload_len < 3) return -1;
    const uint8_t type = payload[0];
    const size_t vl = static_cast<size_t>(payload[1] | (payload[2] << 8));
    if (3 + vl > payload_len) return -1;
    const uint8_t* val = payload + 3;

    // ---- svc 1 / cmd 1：服务能力列表 ----
    //
    // 答的是「我们实现了哪些服务」，绝不能把对方发来的原样退回去。
    // 华为那边 hwHiechoServiceCap() 把这份列表存下来，之后每次发消息前都要
    // 走一遍 hwHiechoIsSupportSid()；这一条错了，整段对话会静默失效。
    if (svc == kSvcServiceCap && cmd == kCmdServiceCap) {
        note_sids(lk, val, vl);
        if (rule) *rule = kRuleSid;
        return tlv_put(out, cap, kMsgServiceCap, sizeof(kServiceCap), kServiceCap);
    }

    // ---- svc 5 / cmd 1：Echo1 音频 SDP 块 ----
    if (svc == kSvcPairConn && cmd == kCmdSdp) {
        Echo1 peer{};
        if (echo1_unpack_tlv(payload, payload_len, &peer) != 0) {
            // svc 5 / cmd 1 也带别的东西：真机上有过两个一字节 TLV 的帧，
            // 拿九字节块去答就是往线上放一个对端没要过的形状。
            if (rule) *rule = kRuleGeneric;
            return generic_ack(out, cap, svc, cmd, payload);
        }
        lk->peer = peer;
        lk->got_sdp = true;
        const int n = echo1_pack_tlv(kDefaultEcho1, out, cap);
        if (n < 0) return -1;
        lk->negotiated = true;
        state->note_negotiated(lk);
        if (rule) *rule = kRuleEcho1;
        return n;
    }

    // ---- svc 8 / cmd 0x0a：音频能力交换 ----
    //
    // 耳机在 SET_CONFIGURATION 前后各问一次，华为手机两次都答。
    // HiechoSendAudioCapRsp 是原生的，Java 层那个通用零应答不是这里该发的，
    // 所以自己发扁平化的 13 字节能力值。
    if (svc == kSvcAudio && cmd == kCmdAudioCap) {
        uint8_t caps[kAudioCapLen];
        const int flat = audio_cap_flatten(payload, payload_len, caps);
        if (flat == 0) {
            memcpy(lk->caps, caps, sizeof(caps));
            lk->has_caps = true;
        } else {
            memcpy(caps, kAudioCapDefault, sizeof(caps));
        }
        if (rule) *rule = kRuleAudioCap;
        return tlv_put(out, cap, kMsgAudioCap, kAudioCapLen, caps);
    }

    // ---- svc 4 / cmd 3：AT 隧道 ----
    if (svc == kSvcDts && cmd == 0x03) {
        if (vl >= 16 && !memcmp(val, "AT+HUAWEIBATTERY", 16)) {
            if (rule) *rule = kRuleAt;
            return tlv_put(out, cap, type, strlen(kAtBatteryReply),
                           reinterpret_cast<const uint8_t*>(kAtBatteryReply));
        }
        if (vl >= 12 && !memcmp(val, "AT+XSHUAWEIF", 12)) {
            if (rule) *rule = kRuleAt;
            return tlv_put(out, cap, type, strlen(kAtXshuaweiReply),
                           reinterpret_cast<const uint8_t*>(kAtXshuaweiReply));
        }
        // 不认识的 AT 命令保持沉默。
        return -1;
    }

    // ---- svc 5 / cmd 0x0e：单字节状态字段 ----
    //
    // 华为真机回 [F3][05][0E][7F][01 00][01]：值就是请求里那个字段的值。
    if (svc == kSvcPairConn && cmd == 0x0e && vl == 1 &&
        3 + vl == payload_len) {
        if (rule) *rule = kRuleResult;
        return result_tlv(out, cap, val[0]);
    }

    // ---- svc 9：设备服务 ----
    //
    // 耳机在收到 msgid 35 之后发两次 Ind 36（svc 9 / cmd 2）。华为真机两次都
    // 回 [F3][09][02][7F][01 00][00]，值是 0（成功）。
    if (svc == kSvcDevice) {
        if (rule) *rule = kRuleResult;
        return result_tlv(out, cap, 0);
    }

    // ---- svc 4 / cmd 2 ----
    //
    // 耳机发的是两个字段（01 01 00 x  02 01 00 y），华为真机回 [7F][01 00][00]。
    if (svc == kSvcDts && cmd == 0x02) {
        if (rule) *rule = kRuleResult;
        return result_tlv(out, cap, 0);
    }

    // 其余的单字节状态字段：对端期待拿它当状态结果收回来。
    // HiechoCommonResultComb 拒掉 len != 1 和值 0xFF，所以也照抄。
    if (vl == 1 && val[0] != 0xFF && 3 + vl == payload_len) {
        if (rule) *rule = kRuleResult;
        return result_tlv(out, cap, 0);
    }

    // 其余一切：把请求体原样退回。这正是 P60 的组合器对 svc 1/1 和 4/1 做的事
    //（抓包里 svc 4 / cmd 1 的应答与请求逐字节相同）。
    if (payload_len > cap) return -1;
    memcpy(out, payload, payload_len);
    if (rule) *rule = kRuleEcho;
    return static_cast<int>(payload_len);
}

}  // namespace echo
}  // namespace l2hc
