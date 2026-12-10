// 作者：LostMyMind
// Hiecho 应答规则的字节级回归。
//
// 每一对「耳机请求 -> 手机应答」都取自真实抓包（下列常量是从 btsnoop 里
// 逐字节导出的，不��手抄）：
//   华为真机  G:/L2HC/work/logs/huawei/bt_log/btsnoop_hci_20261108_191615.log
//   老项目    G:/L2HC/work/logs/xiaomi/btsnoop_fe35.log
// 规则与真机有分歧的地方一律以真机为准 —— 耳机是按真机的行为写的。
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "l2c_echo_protocol.h"
#include "l2c_echo_rsp.h"
#include "l2c_echo_state.h"

using namespace l2hc::echo;

namespace {

size_t unhex(const char* hex, uint8_t* out, size_t cap) {
    size_t n = 0;
    for (const char* p = hex; p[0] && p[1]; p += 2) {
        assert(n < cap);
        auto nibble = [](char c) -> uint8_t {
            if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
            if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
            return static_cast<uint8_t>(c - 'A' + 10);
        };
        out[n++] = static_cast<uint8_t>((nibble(p[0]) << 4) | nibble(p[1]));
    }
    return n;
}

void expect(const char* what, const uint8_t* got, size_t got_len,
            const char* want_hex) {
    uint8_t want[512];
    const size_t want_len = unhex(want_hex, want, sizeof(want));
    if (got_len != want_len || memcmp(got, want, want_len) != 0) {
        fprintf(stderr, "%s mismatch\n  got  ", what);
        for (size_t i = 0; i < got_len; ++i) fprintf(stderr, "%02x", got[i]);
        fprintf(stderr, "\n  want %s\n", want_hex);
        assert(false);
    }
}

// 跑一遍规则，返回整条应答帧（[F3][svc][cmd][载荷][crc]）。
void check(State* state, Link* lk, const char* what,
           const char* request_hex, const char* want_hex, RspRule want_rule) {
    uint8_t req[512];
    const size_t req_len = unhex(request_hex, req, sizeof(req));
    assert(req_len > 5);
    uint8_t payload[512];
    RspRule rule = kRuleNone;
    const int blen = build_rsp(state, lk, req[1], req[2], req + 3, req_len - 5,
                               payload, sizeof(payload), &rule);
    if (blen <= 0) {
        fprintf(stderr, "case %s: no response (svc=%02x cmd=%02x len=%zu)\n",
                what, req[1], req[2], req_len);
    }
    assert(blen > 0);
    assert(rule == want_rule);
    uint8_t rsp[512];
    const int rlen = build_response(req, payload, static_cast<size_t>(blen), rsp,
                                    sizeof(rsp));
    assert(rlen > 0);
    expect(what, rsp, static_cast<size_t>(rlen), want_hex);
}

// ---- 抓包里的原始帧 ----

// 老项目那��会话（小米）。
constexpr char kCapReq[] = "3f0101010a000102030405070809ffff4f1f";
constexpr char kCapRsp[] = "f30101010a000102030405060708090ab54f";
constexpr char kDts1Req[] = "3f04010103000205018ead";
constexpr char kDts1Rsp[] = "f3040101030002050101af";
constexpr char kStatusReq[] = "3f050e010100013732";
constexpr char kStatusRsp[] = "f3050e7f010001e3ea";
constexpr char kAtBatteryReq[] =
    "3f0403013b0041542b485541574549424154544552593d382c322c3130302c332c30"
    "2c342c3130302c352c302c362c38342c372c302c382c3235352c392c31320d0fd6";
constexpr char kAtBatteryRsp[] = "f304030111002b485541574549424154544552593d4f4bbdcb";
constexpr char kAtXshuaweiReq[] =
    "3f040302820041542b5853485541574549463d342c30303430303733313237485541"
    "5745492046726565436c6970203220e585b8e8978fe7898832303830303030303030"
    "30333034303030313430343032376435303434313133363034303630653730345a41"
    "42323830363030303137333930383030323430343138613032303362303434313133"
    "81d1";
constexpr char kAtXshuaweiRsp[] = "f30403020e002b5853485541574549463a332c3143c4";
constexpr char kEcho1Req[] = "3f050109090000015a81e8030102052190";
constexpr char kAudioCapReq[] =
    "3f080a01040013000000020100010302000401040600400140014001a718";

// 华为真机那几次会话。
constexpr char kInd36Req[] = "3f09020101000002010001b3e9";
constexpr char kInd36Rsp[] = "f309027f010000c9c8";
constexpr char kDts2Req[] = "3f040201010001020100012089";
constexpr char kDts2Rsp[] = "f304027f010000c590";

}  // namespace

int main() {
    State state;
    uint8_t bd[6] = {0x32, 0x5d, 0x96, 0x79, 0xe5, 0xc0};   // 抓包里的耳机地址
    Link* lk = state.link(bd, true, 1000);
    assert(lk != nullptr);

    // ---- svc 1 / cmd 1：服务能力列表 ----
    // 耳机发自己的列表，我们回自己的 {1..10} —— 不是把对方的原样退回去。
    check(&state, lk, "sid_rsp", kCapReq, kCapRsp, kRuleSid);
    // 记下的是耳机那一侧的列表：{1,2,3,4,5,7,8,9,FF,FF}，含 9。
    assert(lk->sid_n == 10);
    assert(lk->sids[7] == 9 && lk->sids[8] == 0xFF);

    // ---- svc 4 / cmd 1：请求体原样退回 ----
    check(&state, lk, "dts1_rsp", kDts1Req, kDts1Rsp, kRuleEcho);

    // ---- svc 5 / cmd 0x0e：单字节状态字段 -> result TLV ----
    // 华为真机与老项目在这一帧上逐字节相同：7F 01 00 01。
    check(&state, lk, "status_rsp", kStatusReq, kStatusRsp, kRuleResult);

    // ---- svc 9 / cmd 2：耳机的 Ind 36 ----
    // 耳机在收到 msgid 35 之后发两次，华为真机两次都回 7F 01 00 00。
    check(&state, lk, "ind36_rsp", kInd36Req, kInd36Rsp, kRuleResult);

    // ---- svc 4 / cmd 2：两个字段的状态 ----
    // 华为真机回 7F 01 00 00。
    check(&state, lk, "dts2_rsp", kDts2Req, kDts2Rsp, kRuleResult);

    // ---- svc 4 / cmd 3：AT 隧道 ----
    // 华为真机是原样退回请求体；老项目换成短回复，小米上一样成。
    check(&state, lk, "at_battery_rsp", kAtBatteryReq, kAtBatteryRsp, kRuleAt);
    check(&state, lk, "at_xshuaweif_rsp", kAtXshuaweiReq, kAtXshuaweiRsp, kRuleAt);

    // ---- svc 5 / cmd 1：Echo1 音频 SDP 块 ----
    // 耳机发九字节块，我们回同样形状的块（我们的默认值）。
    {
        uint8_t req[64];
        const size_t req_len = unhex(kEcho1Req, req, sizeof(req));
        uint8_t payload[64];
        RspRule rule = kRuleNone;
        const int blen = build_rsp(&state, lk, req[1], req[2], req + 3,
                                   req_len - 5, payload, sizeof(payload), &rule);
        assert(blen == 12);
        assert(rule == kRuleEcho1);
        // 载荷是 [09][09 00] + 我们的九字节块。
        assert(payload[0] == 0x09 && payload[1] == 9 && payload[2] == 0);
        Echo1 mine{};
        assert(echo1_unpack_tlv(payload, static_cast<size_t>(blen), &mine) == 0);
        assert(mine.mode == 1);
        assert(mine.profiles == 0x03E8815Au);
        assert(mine.product == 1);
        assert(mine.version == 0x0502);
        // 交换完成。
        assert(lk->negotiated && lk->got_sdp);
        assert(state.negotiated_recent());
    }

    // ---- svc 8 / cmd 0x0a：音频能力 ----
    // 耳机上报 value 19、absVolume 1、join 0x0104、三个 0x0140；
    // 我们回扁平化的 13 字节，形状是 [2D][0D 00] + 13 字节。
    {
        uint8_t req[64];
        const size_t req_len = unhex(kAudioCapReq, req, sizeof(req));
        uint8_t payload[64];
        RspRule rule = kRuleNone;
        const int blen = build_rsp(&state, lk, req[1], req[2], req + 3,
                                   req_len - 5, payload, sizeof(payload), &rule);
        assert(blen == 16);
        assert(rule == kRuleAudioCap);
        assert(payload[0] == 0x2d && payload[1] == 13 && payload[2] == 0);
        // 我们记住对端的能力值，好在合适的时候原样回敬。
        assert(lk->has_caps);
        assert(lk->caps[0] == 0x13 && lk->caps[4] == 0x01);
        assert(lk->caps[5] == 0x04 && lk->caps[6] == 0x01);
    }

    // ---- 不认识的 AT 命令：保持沉默 ----
    {
        uint8_t req[64];
        const size_t req_len = unhex(
            "3f040301050041542b4e4f50454b4e4f574e0d0fd6", req, sizeof(req));
        uint8_t payload[64];
        RspRule rule = kRuleNone;
        const int blen = build_rsp(&state, lk, req[1], req[2], req + 3,
                                   req_len - 5, payload, sizeof(payload), &rule);
        assert(blen < 0);
        assert(rule == kRuleNone);
    }

    printf("l2c_echo_rsp_test: all assertions passed\n");
    return 0;
}
