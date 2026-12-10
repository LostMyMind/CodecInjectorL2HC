// 作者：LostMyMind
#include "l2c_echo_protocol.h"

#include <string.h>

namespace l2hc {
namespace echo {
namespace {

constexpr size_t kFrameHeader = 3;  // [magic][svc][cmd]
constexpr size_t kTlvHeader = 3;    // [type][len:u16le]

}  // namespace

void echo1_defaults(Echo1* out) {
    if (out) *out = kDefaultEcho1;
}

int echo1_pack(const Echo1& in, uint8_t out[kEcho1Len]) {
    if (!out) return -1;
    out[0] = 0;  // 保留
    out[1] = in.mode;
    out[2] = static_cast<uint8_t>(in.profiles);
    out[3] = static_cast<uint8_t>(in.profiles >> 8);
    out[4] = static_cast<uint8_t>(in.profiles >> 16);
    out[5] = static_cast<uint8_t>(in.profiles >> 24);
    out[6] = in.product;
    out[7] = static_cast<uint8_t>(in.version);
    out[8] = static_cast<uint8_t>(in.version >> 8);
    return static_cast<int>(kEcho1Len);
}

int echo1_unpack(const uint8_t in[kEcho1Len], Echo1* out) {
    if (!in || !out) return -1;
    out->mode = in[1];
    out->profiles = static_cast<uint32_t>(in[2]) |
                    (static_cast<uint32_t>(in[3]) << 8) |
                    (static_cast<uint32_t>(in[4]) << 16) |
                    (static_cast<uint32_t>(in[5]) << 24);
    out->product = in[6];
    out->version = static_cast<uint16_t>(in[7] | (in[8] << 8));
    return 0;
}

int echo1_pack_tlv(const Echo1& in, uint8_t* out, size_t cap) {
    if (!out || cap < kEcho1TlvLen) return -1;
    out[0] = kEcho1TlvType;
    out[1] = static_cast<uint8_t>(kEcho1Len);
    out[2] = 0;
    return echo1_pack(in, out + kTlvHeader) < 0 ? -1
                                                : static_cast<int>(kEcho1TlvLen);
}

int echo1_unpack_tlv(const uint8_t* value, size_t len, Echo1* out) {
    if (!value || !out) return -1;
    if (len == kEcho1Len) return echo1_unpack(value, out);
    if (len < kEcho1TlvLen) return -1;
    if (value[0] != kEcho1TlvType) return -1;
    size_t tlv_len = static_cast<size_t>(value[1] | (value[2] << 8));
    if (tlv_len != kEcho1Len) return -1;
    return echo1_unpack(value + kTlvHeader, out);
}

uint16_t crc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x8005)
                                 : static_cast<uint16_t>(crc << 1);
    }
    return crc;
}

int build_echo1_request(uint8_t* out, size_t cap, const Echo1& echo) {
    constexpr size_t kLen = kFrameHeader + kEcho1TlvLen + 2;
    if (!out || cap < kLen) return -1;
    uint8_t tlv[kEcho1TlvLen];
    if (echo1_pack_tlv(echo, tlv, sizeof(tlv)) < 0) return -1;
    out[0] = kReqMagic;
    out[1] = kSvcPairConn;
    out[2] = kCmdSdp;
    memcpy(out + kFrameHeader, tlv, kEcho1TlvLen);
    uint16_t crc = crc16(out, kFrameHeader + kEcho1TlvLen);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int build_echo1_response(const uint8_t* request, size_t len, const Echo1& echo,
                         uint8_t* out, size_t cap) {
    constexpr size_t kLen = kFrameHeader + kEcho1TlvLen + 2;
    if (!request || !out || cap < kLen || len < kFrameHeader + 2) return -1;
    // svc/cmd 照抄请求里的值；magic 取反。
    out[0] = kRspMagic;
    out[1] = request[1];
    out[2] = request[2];
    uint8_t tlv[kEcho1TlvLen];
    if (echo1_pack_tlv(echo, tlv, sizeof(tlv)) < 0) return -1;
    memcpy(out + kFrameHeader, tlv, kEcho1TlvLen);
    uint16_t crc = crc16(out, kLen - 2);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int build_frame(uint8_t svc, uint8_t cmd, const uint8_t* payload, size_t len,
                uint8_t* out, size_t cap) {
    if (!out || cap < kFrameHeader + len + 2) return -1;
    out[0] = kReqMagic;
    out[1] = svc;
    out[2] = cmd;
    if (len && payload) memcpy(out + kFrameHeader, payload, len);
    uint16_t crc = crc16(out, kFrameHeader + len);
    out[kFrameHeader + len] = static_cast<uint8_t>(crc);
    out[kFrameHeader + len + 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kFrameHeader + len + 2);
}

int build_response(const uint8_t* request, const uint8_t* payload, size_t len,
                   uint8_t* out, size_t cap) {
    if (!request || !out || cap < kFrameHeader + len + 2) return -1;
    out[0] = kRspMagic;
    out[1] = request[1];
    out[2] = request[2];
    if (len && payload) memcpy(out + kFrameHeader, payload, len);
    uint16_t crc = crc16(out, kFrameHeader + len);
    out[kFrameHeader + len] = static_cast<uint8_t>(crc);
    out[kFrameHeader + len + 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kFrameHeader + len + 2);
}

int audio_cap_flatten(const uint8_t* tlv, size_t len, uint8_t out[13]) {
    if (!tlv || !out || len < kTlvHeader) return -1;
    uint8_t tmp[13];
    memset(tmp, 0, sizeof(tmp));
    size_t off = 0;
    unsigned got = 0;
    while (off + kTlvHeader <= len) {
        const uint8_t type = tlv[off];
        const size_t vl = static_cast<size_t>(tlv[off + 1] | (tlv[off + 2] << 8));
        const uint8_t* v = tlv + off + kTlvHeader;
        if (off + kTlvHeader + vl > len) return -1;
        switch (type) {
            case 1:  // value，u32 小端
                if (vl == 4) { memcpy(tmp, v, 4); got |= 0x1; }
                break;
            case 2:  // 绝对音量，1 字节
                if (vl == 1) { tmp[4] = v[0]; got |= 0x2; }
                break;
            case 3:  // join 时延，u16 小端
                if (vl == 2) { tmp[5] = v[0]; tmp[6] = v[1]; got |= 0x4; }
                break;
            case 4:  // music / HWA / other 时延，u16 小端 x3
                if (vl == 6) { memcpy(tmp + 7, v, 6); got |= 0x8; }
                break;
            default:
                break;
        }
        off += kTlvHeader + vl;
    }
    if (got != 0xF) return -1;  // 四个字段都必须有
    memcpy(out, tmp, sizeof(tmp));
    return 0;
}

bool is_echo1_request(const uint8_t* data, size_t len) {
    if (!data || len < kFrameHeader + 2) return false;
    if (data[0] != kReqMagic) return false;
    if (data[1] != kSvcPairConn || data[2] != kCmdSdp) return false;
    size_t payload = len - kFrameHeader - 2;  // 去掉头部 + 校验
    if (payload < kTlvHeader) return false;
    if (data[kFrameHeader] != kEcho1TlvType) return false;
    size_t tlv_len = static_cast<size_t>(data[kFrameHeader + 1] |
                                         (data[kFrameHeader + 2] << 8));
    return tlv_len == kEcho1Len && payload >= kEcho1TlvLen;
}

int decode_echo1_tlvs(const uint8_t* value, size_t len, Echo1* out) {
    if (!value || !out || len < kTlvHeader) return -1;
    Echo1 tmp = kDefaultEcho1;
    unsigned got = 0;
    size_t off = 0;
    while (off + kTlvHeader <= len) {
        uint8_t type = value[off];
        size_t vl = static_cast<size_t>(value[off + 1] | (value[off + 2] << 8));
        const uint8_t* v = value + off + kTlvHeader;
        if (off + kTlvHeader + vl > len) return -1;
        switch (type) {
            case 1:  // 模式
                if (vl == 1) { tmp.mode = v[0]; got |= 0x1; }
                break;
            case 3:  // profiles，u32 小端
                if (vl == 4) {
                    tmp.profiles = static_cast<uint32_t>(v[0]) |
                                   (static_cast<uint32_t>(v[1]) << 8) |
                                   (static_cast<uint32_t>(v[2]) << 16) |
                                   (static_cast<uint32_t>(v[3]) << 24);
                    got |= 0x2;
                }
                break;
            case 4:  // 产品
                if (vl == 1) { tmp.product = v[0]; got |= 0x4; }
                break;
            case 5:  // 版本，u16 小端
                if (vl == 2) {
                    tmp.version = static_cast<uint16_t>(v[0] | (v[1] << 8));
                    got |= 0x8;
                }
                break;
            default:
                break;
        }
        off += kTlvHeader + vl;
    }
    if (got != 0xF) return -1;  // 四个字段都必须有
    *out = tmp;
    return 0;
}

int decode_peer_echo1(const uint8_t* data, size_t len, Echo1* out) {
    if (!data || !out || len < kFrameHeader + 2) return -1;
    size_t payload = len - kFrameHeader - 2;
    const uint8_t* value = data + kFrameHeader;
    // 耳机对我们 Echo1 请求的应答是四个 TLV，而不是那个 9 字节块。
    // 先试这种，再试裸块 / TLV 块形式。
    if (decode_echo1_tlvs(value, payload, out) == 0) return 0;
    return echo1_unpack_tlv(value, payload, out);
}

int msgid_of(uint8_t svc, uint8_t cmd) {
    if (svc == kSvcDts && cmd == 0x02) return 6;
    if (svc == kSvcPairConn && cmd == kCmdSdp) return 9;
    if (svc == kSvcPairConn && cmd == kCmdSevAdv) return 17;
    if (svc == kSvcPairConn && cmd == kCmdAcctHash) return 44;
    if (svc == kSvcPairConn && cmd == 0x0e) return 46;
    if (svc == kSvcAudio && cmd == kCmdAudioCap) return 45;
    if (svc == kSvcDevice && cmd == kCmdDeviceDesc) return 35;
    if (svc == kSvcDevice && cmd == 0x02) return 36;
    if (svc == kSvcDevice && cmd == 0x03) return 37;
    return -1;
}

int tlv_put(uint8_t* out, size_t cap, uint8_t type, size_t len, const uint8_t* val) {
    if (!out || !val || len == 0 || type == 0) return -1;
    if (cap < len + kTlvHeader) return -1;
    // 整段值都是 0xFF 的 TLV 会被对端拒掉。
    bool all_ff = true;
    for (size_t i = 0; i < len; ++i) {
        if (val[i] != 0xFF) { all_ff = false; break; }
    }
    if (all_ff) return -1;
    out[0] = type;
    out[1] = static_cast<uint8_t>(len & 0xFF);
    out[2] = static_cast<uint8_t>(len >> 8);
    memcpy(out + kTlvHeader, val, len);
    return static_cast<int>(len + kTlvHeader);
}

int build_cap_request(uint8_t* out, size_t cap) {
    constexpr size_t kLen = kFrameHeader + kTlvHeader + 10 + 2;
    if (!out || cap < kLen) return -1;
    out[0] = kReqMagic;
    out[1] = kSvcServiceCap;
    out[2] = kCmdServiceCap;
    out[3] = kMsgServiceCap;   // msgid 1
    out[4] = 10;
    out[5] = 0;
    memcpy(out + kFrameHeader + kTlvHeader, kServiceCap, sizeof(kServiceCap));
    const uint16_t crc = crc16(out, kLen - 2);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int build_desc_request(uint8_t* out, size_t cap, uint8_t mode) {
    constexpr size_t kLen = kFrameHeader + kTlvHeader + 1 + 2;
    if (!out || cap < kLen) return -1;
    out[0] = kReqMagic;
    out[1] = kSvcDevice;
    out[2] = kCmdDeviceDesc;
    out[3] = kMsgDeviceDesc;   // msgid 35
    out[4] = 1;
    out[5] = 0;
    out[6] = mode;
    const uint16_t crc = crc16(out, kLen - 2);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int build_msgid_frame(uint8_t svc, uint8_t cmd, uint8_t msgid,
                      const uint8_t* value, size_t value_len,
                      uint8_t* out, size_t cap) {
    if (!out || !value || value_len == 0) return -1;
    const size_t kLen = kFrameHeader + kTlvHeader + value_len + 2;
    if (cap < kLen) return -1;
    out[0] = kReqMagic;
    out[1] = svc;
    out[2] = cmd;
    out[3] = msgid;
    out[4] = static_cast<uint8_t>(value_len & 0xFF);
    out[5] = static_cast<uint8_t>(value_len >> 8);
    memcpy(out + kFrameHeader + kTlvHeader, value, value_len);
    const uint16_t crc = crc16(out, kLen - 2);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int build_audio_cap_request(uint8_t* out, size_t cap, const uint8_t caps[13]) {
    if (!out || !caps) return -1;
    // 四个 TLV：1=值(u32)、2=绝对音量(1)、3=join(u16)、4=music/HWA/other(u16 x3)。
    uint8_t tlv[25];
    size_t n = 0;
    tlv[n++] = 1; tlv[n++] = 4; tlv[n++] = 0;
    memcpy(tlv + n, caps, 4); n += 4;
    tlv[n++] = 2; tlv[n++] = 1; tlv[n++] = 0;
    tlv[n++] = caps[4];
    tlv[n++] = 3; tlv[n++] = 2; tlv[n++] = 0;
    tlv[n++] = caps[5]; tlv[n++] = caps[6];
    tlv[n++] = 4; tlv[n++] = 6; tlv[n++] = 0;
    memcpy(tlv + n, caps + 7, 6); n += 6;

    const size_t kLen = kFrameHeader + n + 2;
    if (cap < kLen) return -1;
    out[0] = kReqMagic;
    out[1] = kSvcAudio;
    out[2] = kCmdAudioCap;
    memcpy(out + kFrameHeader, tlv, n);
    const uint16_t crc = crc16(out, kLen - 2);
    out[kLen - 2] = static_cast<uint8_t>(crc);
    out[kLen - 1] = static_cast<uint8_t>(crc >> 8);
    return static_cast<int>(kLen);
}

int decode_sid_list(const uint8_t* payload, size_t len, uint8_t* out, size_t cap) {
    if (!payload || !out || len < kTlvHeader) return -1;
    const size_t vl = static_cast<size_t>(payload[1] | (payload[2] << 8));
    if (vl == 0 || vl > 10 || cap < vl) return -1;
    if (kTlvHeader + vl > len) return -1;
    memcpy(out, payload + kTlvHeader, vl);
    return static_cast<int>(vl);
}

}  // namespace echo
}  // namespace l2hc
