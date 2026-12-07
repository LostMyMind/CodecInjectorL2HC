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
    out[0] = 0;  // reserved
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
    // svc/cmd are echoed from the request; magic is flipped.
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
            case 1:  // value, u32 LE
                if (vl == 4) { memcpy(tmp, v, 4); got |= 0x1; }
                break;
            case 2:  // absolute volume, 1 byte
                if (vl == 1) { tmp[4] = v[0]; got |= 0x2; }
                break;
            case 3:  // join latency, u16 LE
                if (vl == 2) { tmp[5] = v[0]; tmp[6] = v[1]; got |= 0x4; }
                break;
            case 4:  // music / HWA / other latencies, u16 LE x3
                if (vl == 6) { memcpy(tmp + 7, v, 6); got |= 0x8; }
                break;
            default:
                break;
        }
        off += kTlvHeader + vl;
    }
    if (got != 0xF) return -1;  // all four fields required
    memcpy(out, tmp, sizeof(tmp));
    return 0;
}

bool is_echo1_request(const uint8_t* data, size_t len) {
    if (!data || len < kFrameHeader + 2) return false;
    if (data[0] != kReqMagic) return false;
    if (data[1] != kSvcPairConn || data[2] != kCmdSdp) return false;
    size_t payload = len - kFrameHeader - 2;  // strip header + crc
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
            case 1:  // mode
                if (vl == 1) { tmp.mode = v[0]; got |= 0x1; }
                break;
            case 3:  // profiles, u32 LE
                if (vl == 4) {
                    tmp.profiles = static_cast<uint32_t>(v[0]) |
                                   (static_cast<uint32_t>(v[1]) << 8) |
                                   (static_cast<uint32_t>(v[2]) << 16) |
                                   (static_cast<uint32_t>(v[3]) << 24);
                    got |= 0x2;
                }
                break;
            case 4:  // product
                if (vl == 1) { tmp.product = v[0]; got |= 0x4; }
                break;
            case 5:  // version, u16 LE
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
    if (got != 0xF) return -1;  // all four fields required
    *out = tmp;
    return 0;
}

int decode_peer_echo1(const uint8_t* data, size_t len, Echo1* out) {
    if (!data || !out || len < kFrameHeader + 2) return -1;
    size_t payload = len - kFrameHeader - 2;
    const uint8_t* value = data + kFrameHeader;
    // The earbud's answer to our Echo1 request comes back as four TLVs, not
    // the 9-byte block. Try that first, then the bare/TLV block forms.
    if (decode_echo1_tlvs(value, payload, out) == 0) return 0;
    return echo1_unpack_tlv(value, payload, out);
}

}  // namespace echo
}  // namespace l2hc
