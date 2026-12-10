// 作者：LostMyMind
// Hiecho 帧构造的字节级回归。
//
// 期望值全部取自真实抓包，不是手算的：
//   G:/L2HC/work/logs/xiaomi/btsnoop_fe35.log   —— 老项目在小米上跑通的那次会话
//   G:/L2HC/work/logs/huawei/bt_log/btsnoop_hci_20261108_191615.log —— 华为真机
// 每一帧都要能逐字节复现，否则上机就是白试。
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "l2c_echo_protocol.h"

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

void report(const char* what, const uint8_t* got, size_t got_len,
            const uint8_t* want, size_t want_len) {
    fprintf(stderr, "%s mismatch\n  got  ", what);
    for (size_t i = 0; i < got_len; ++i) fprintf(stderr, "%02x", got[i]);
    fprintf(stderr, "\n  want ");
    for (size_t i = 0; i < want_len; ++i) fprintf(stderr, "%02x", want[i]);
    fprintf(stderr, "\n");
}

// 逐字节比对。
void expect(const char* what, const uint8_t* got, size_t got_len,
            const uint8_t* want, size_t want_len) {
    if (got_len != want_len || memcmp(got, want, want_len) != 0) {
        report(what, got, got_len, want, want_len);
        assert(false);
    }
}

// 与十六进制串比对。
void expect(const char* what, const uint8_t* got, size_t got_len,
            const char* want_hex) {
    uint8_t want[256];
    const size_t want_len = unhex(want_hex, want, sizeof(want));
    expect(what, got, got_len, want, want_len);
}

// --- 抓包里逐字节取来的原始帧 ---

// 耳机的能力请求：[3F][01][01][01][0A 00][01 02 03 04 05 07 08 09 FF FF]
constexpr char kEarbudCapReq[] = "3f0101010a000102030405070809ffff4f1f";
// 耳机对我们能力请求的应答：[F3][01][01][01][0A 00][... FF FF]
constexpr char kEarbudCapRsp[] = "f30101010a000102030405070809ffffe835";
// 耳机的 Echo1 请求（九字节块）
constexpr char kEarbudEcho1Req[] = "3f050109090000015a81e8030102052190";
// 耳机的 Echo1 应答（四个 TLV）
constexpr char kEarbudEcho1Rsp[] = "f3050101010001030400a401ca47040100030502000205bf8d";
// 耳机问的单字节状态字段
constexpr char kEarbudStatusReq[] = "3f050e010100013732";

}  // namespace

int main() {
    uint8_t buf[256];

    // ---- 主动的能力请求：问对端实现了哪些 SID ----
    // 华为真机与老项目在同一次会话里发出的这一帧完全相同。
    {
        const int n = build_cap_request(buf, sizeof(buf));
        assert(n == 18);
        expect("cap_request", buf, static_cast<size_t>(n),
               "3f0101010a000102030405060708090a1265");
    }

    // ---- 主动的 msgid 35：设备描述，融合配对的触发开关 ----
    {
        const int n = build_desc_request(buf, sizeof(buf), 1);
        assert(n == 9);
        expect("desc_request", buf, static_cast<size_t>(n),
               "3f0901230100019fb8");
    }

    // ---- 主动的 msgid 17：服务宣告 ----
    // [3F][05][0B][11][27 00][02][38 个 0][9A EE]
    {
        uint8_t value[39];
        memset(value, 0, sizeof(value));
        value[0] = 2;
        const int n = build_msgid_frame(kSvcPairConn, kCmdSevAdv, kMsgSevAdv,
                                        value, sizeof(value), buf, sizeof(buf));
        assert(n == 47);
        uint8_t want[47];
        memset(want, 0, sizeof(want));
        want[0] = 0x3f; want[1] = 0x05; want[2] = 0x0b; want[3] = 0x11;
        want[4] = 0x27; want[5] = 0x00; want[6] = 0x02;
        want[45] = 0x9a; want[46] = 0xee;
        expect("sev_adv", buf, static_cast<size_t>(n), want, sizeof(want));
    }

    // ---- 主动的 msgid 44：账号哈希 ----
    // [3F][05][0D][2C][21 00][04][32 个 0][97 6A]
    {
        uint8_t value[33];
        memset(value, 0, sizeof(value));
        value[0] = 4;
        const int n = build_msgid_frame(kSvcPairConn, kCmdAcctHash, kMsgAcctHash,
                                        value, sizeof(value), buf, sizeof(buf));
        assert(n == 41);
        uint8_t want[41];
        memset(want, 0, sizeof(want));
        want[0] = 0x3f; want[1] = 0x05; want[2] = 0x0d; want[3] = 0x2c;
        want[4] = 0x21; want[5] = 0x00; want[6] = 0x04;
        want[39] = 0x97; want[40] = 0x6a;
        expect("acct_hash", buf, static_cast<size_t>(n), want, sizeof(want));
    }

    // ---- 主动的 msgid 45：音频能力，四个 TLV，没有 [msgType][len] 前缀 ----
    {
        const uint8_t caps[13] = {0x13, 0x00, 0x00, 0x00, 0x01, 0x81, 0x01,
                                  0x18, 0x01, 0x18, 0x01, 0x18, 0x01};
        const int n = build_audio_cap_request(buf, sizeof(buf), caps);
        assert(n == 30);
        expect("audio_cap_request", buf, static_cast<size_t>(n),
               "3f080a010400130000000201000103020081010406001801180118019a08");
    }

    // ---- 对端的 SID 列表 ----
    // 耳机通告的是 {1,2,3,4,5,7,8,9,FF,FF}：没有 6，末尾两字节是填充。
    // msgid 35 的门控要在这里找 9，找不到就不发。
    {
        uint8_t req[64];
        const size_t req_len = unhex(kEarbudCapReq, req, sizeof(req));
        uint8_t sids[10];
        const int n = decode_sid_list(req + 3, req_len - 5, sids, sizeof(sids));
        assert(n == 10);
        assert(sids[0] == 1 && sids[4] == 5 && sids[5] == 7);
        assert(sids[7] == 9 && sids[8] == 0xFF && sids[9] == 0xFF);

        uint8_t rsp[64];
        const size_t rsp_len = unhex(kEarbudCapRsp, rsp, sizeof(rsp));
        uint8_t sids2[10];
        const int n2 = decode_sid_list(rsp + 3, rsp_len - 5, sids2, sizeof(sids2));
        assert(n2 == 10);
        assert(memcmp(sids, sids2, 10) == 0);
    }

    // ---- Echo1 的往返 ----
    {
        uint8_t req[64];
        const size_t req_len = unhex(kEarbudEcho1Req, req, sizeof(req));
        assert(is_echo1_request(req, req_len));
        Echo1 peer{};
        // decode_peer_echo1 收的是整帧（头部 + 载荷 + 校验）。
        assert(decode_peer_echo1(req, req_len, &peer) == 0);
        // 耳机的块：mode 1、profiles 0x03e8815a、product 1、version 0x0502
        assert(peer.mode == 1);
        assert(peer.profiles == 0x03E8815Au);
        assert(peer.product == 1);
        assert(peer.version == 0x0502);

        // 应答我们 Echo1 请求时，耳机用的是四个 TLV。
        uint8_t rsp[64];
        const size_t rsp_len = unhex(kEarbudEcho1Rsp, rsp, sizeof(rsp));
        Echo1 peer2{};
        assert(decode_peer_echo1(rsp, rsp_len, &peer2) == 0);
        // mode 1、profiles 0x47ca01a4、product 3、version 0x0502
        assert(peer2.mode == 1);
        assert(peer2.profiles == 0x47CA01A4u);
        assert(peer2.product == 3);
        assert(peer2.version == 0x0502);

        // 载荷单独解（build_rsp 走的就是这条路径）：
        // TLV type 0x09、长度 9，值就是那个九字节块。
        Echo1 peer3{};
        assert(echo1_unpack_tlv(req + 3, req_len - 5, &peer3) == 0);
        assert(peer3.mode == 1 && peer3.profiles == 0x03E8815Au);
        assert(peer3.product == 1 && peer3.version == 0x0502);
    }

    // ---- (svc,cmd) -> msgid 表 ----
    {
        assert(msgid_of(0x09, 0x01) == 35);
        assert(msgid_of(0x09, 0x02) == 36);
        assert(msgid_of(0x09, 0x03) == 37);
        assert(msgid_of(0x05, 0x01) == 9);
        assert(msgid_of(0x05, 0x0b) == 17);
        assert(msgid_of(0x05, 0x0d) == 44);
        assert(msgid_of(0x05, 0x0e) == 46);
        assert(msgid_of(0x04, 0x02) == 6);
        assert(msgid_of(0x08, 0x0a) == 45);
        assert(msgid_of(0x01, 0x01) == -1);   // 这一对走 msgType 1，不走表
        assert(msgid_of(0x02, 0x01) == -1);
    }

    // ---- TLV 写入的拒绝条件 ----
    {
        const uint8_t zero[1] = {0};
        const uint8_t ff[2] = {0xFF, 0xFF};
        const uint8_t ok[2] = {0x01, 0x02};
        assert(tlv_put(buf, sizeof(buf), 0x7f, 1, zero) == 4);
        assert(buf[0] == 0x7f && buf[1] == 1 && buf[2] == 0 && buf[3] == 0);
        // type 0 被拒
        assert(tlv_put(buf, sizeof(buf), 0, 1, zero) == -1);
        // 整段 0xFF 被拒
        assert(tlv_put(buf, sizeof(buf), 0x7f, 2, ff) == -1);
        // 容量不足
        assert(tlv_put(buf, 4, 0x7f, 2, ok) == -1);
    }

    // ---- 单字节状态字段的应答形状 ----
    // 耳机发 [3F][05][0E][01][01 00][01]，老项目与华为都答 [F3][05][0E][7F][01 00][01]。
    {
        uint8_t req[64];
        const size_t req_len = unhex(kEarbudStatusReq, req, sizeof(req));
        const uint8_t* payload = req + 3;
        const size_t plen = req_len - 5;
        const size_t vl = payload[1] | (payload[2] << 8);
        assert(vl == 1 && payload[3] != 0xFF && 3 + vl == plen);
        const int n = tlv_put(buf, sizeof(buf), kMsgResult, 1, payload + 3);
        assert(n == 4);
        uint8_t rsp[64];
        const int rlen = build_response(req, buf, static_cast<size_t>(n), rsp,
                                        sizeof(rsp));
        assert(rlen == 9);
        expect("result_tlv", rsp, static_cast<size_t>(rlen),
               "f3050e7f010001e3ea");
    }

    // ---- svc 4 / cmd 1 的应答是请求体原样退回 ----
    // 耳机的请求：[3F][04][01][01][03 00][02 05 01][8E AD]
    // 载荷是那个 TLV 本身（6 字节），应答逐字节相同。
    {
        const uint8_t req[11] = {0x3f, 0x04, 0x01, 0x01, 0x03, 0x00, 0x02,
                                 0x05, 0x01, 0x8e, 0xad};
        uint8_t rsp[64];
        const int rlen = build_response(req, req + 3, 6, rsp, sizeof(rsp));
        assert(rlen == 11);
        expect("dts1_echo", rsp, static_cast<size_t>(rlen),
               "f3040101030002050101af");
    }

    // ---- 音频能力的扁平化与反解 ----
    {
        // 耳机上报的四个 TLV：value 19、absVolume 1、join 0x0104、三个 0x0140
        uint8_t tlv[25];
        const size_t tlv_len = unhex("01040013000000020100010302000401040600400140014001",
                                     tlv, sizeof(tlv));
        uint8_t caps[13];
        assert(audio_cap_flatten(tlv, tlv_len, caps) == 0);
        assert(caps[0] == 0x13 && caps[4] == 0x01);
        assert(caps[5] == 0x04 && caps[6] == 0x01);
        assert(caps[7] == 0x40 && caps[8] == 0x01);
    }

    printf("l2c_echo_protocol_test: all assertions passed\n");
    return 0;
}
