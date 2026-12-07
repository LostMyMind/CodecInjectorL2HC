// Huawei Hiecho / Echo1 audio-SDP handshake protocol, kept free of stack and
// Android dependencies so it can be unit-tested on the host.
//
// The earbud only advertises the L2HC SEP after this exchange completes: the
// phone must answer the earbud's Echo1 audio-SDP request with its own profile
// block. This is the piece a stock A2DP vendor-codec plugin never sees, because
// it assumes the peer declares L2HC in plain GET_CAPABILITIES.
//
// Wire facts (read out of lib_hiecho.so and confirmed on a FreeClip 2):
//   frame  = [0x3F request | 0xF3 response][svc][cmd][TLV...][crc16le]
//   TLV    = [type:u8][len:u16le][value:len]
//   Echo1  = msgid 9 on svc 0x05 / cmd 0x01, value is a 9-byte block
//   CRC    = CRC-16/BUYPASS poly 0x8005 init 0, MSB-first, no xorout
#ifndef L2HC_L2C_ECHO_PROTOCOL_H
#define L2HC_L2C_ECHO_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

namespace l2hc {
namespace echo {

constexpr uint8_t kReqMagic = 0x3F;
constexpr uint8_t kRspMagic = 0xF3;
constexpr uint8_t kSvcPairConn = 0x05;   // msgid 9 (Echo1) rides here
constexpr uint8_t kCmdSdp = 0x01;
constexpr uint8_t kEcho1TlvType = 0x09;
constexpr size_t kEcho1Len = 9;
constexpr size_t kEcho1TlvLen = 3 + kEcho1Len;

// Profile block. Wire order differs from struct order: the serializer writes
// mode, profiles(u32 LE), product, version(u16 LE) with byte 0 reserved.
struct Echo1 {
    uint8_t mode;
    uint16_t version;
    uint32_t profiles;
    uint8_t product;
};

// Defaults a Huawei phone sends to a FreeClip 2 (from the P60 serializer).
constexpr Echo1 kDefaultEcho1{1, 0x0502, 0x03E8815Au, 1};

// Profiles bit 26 is the UHD switch; the Xiaomi controller cannot light it
// (no HCI vendor event 0xFE), so it stays clear. Kept named for diagnostics.
constexpr uint32_t kProfileBit26 = 0x04000000u;

void echo1_defaults(Echo1* out);
int echo1_pack(const Echo1& in, uint8_t out[kEcho1Len]);
int echo1_unpack(const uint8_t in[kEcho1Len], Echo1* out);
int echo1_pack_tlv(const Echo1& in, uint8_t* out, size_t cap);
int echo1_unpack_tlv(const uint8_t* value, size_t len, Echo1* out);

// CRC-16/BUYPASS over the frame bytes preceding the trailer.
uint16_t crc16(const uint8_t* data, size_t len);

// Build a full Echo1 request frame: [3F][05][01][09][09 00][block][crc16le].
// Returns total length (17), or -1 if cap is too small.
int build_echo1_request(uint8_t* out, size_t cap, const Echo1& echo);

// Build a full Echo1 response frame from an inbound request: magic flipped to
// F3, svc/cmd echoed, our own 9-byte block as the value, fresh CRC.
// Returns total length, or -1 on malformed input / insufficient capacity.
int build_echo1_response(const uint8_t* request, size_t len, const Echo1& echo,
                         uint8_t* out, size_t cap);

// True if `request` is a well-formed Echo1 audio-SDP request that carries the
// 9-byte block. A svc5/cmd1 frame with other TLVs is deliberately not treated
// as Echo1 (a real capture showed such frames).
bool is_echo1_request(const uint8_t* data, size_t len);

// Given a response from the peer, decode the Echo1 block if present. Accepts
// three wire forms seen on a FreeClip 2: the bare 9-byte block, the 12-byte
// [09][09 00] TLV, and the 25-byte four-TLV form (type 1=mode, 3=profiles,
// 4=product, 5=version) that the earbud actually answers with. Returns 0 on
// success. `data` is the frame (header + payload + crc).
int decode_peer_echo1(const uint8_t* data, size_t len, Echo1* out);

// Parses a sequence of [type][len:u16le][value] TLVs into an Echo1 block.
// This is the earbud's answer shape; all four fields are required.
int decode_echo1_tlvs(const uint8_t* value, size_t len, Echo1* out);

// Generic Hiecho frame: [3F][svc][cmd][payload][crc16le]. A Huawei phone sends
// one of these the moment A2DP START completes (msgid 2 = svc 0x02 / cmd 0x01,
// one-byte payload, answered within ~70 ms); the earbud then starts decoding.
int build_frame(uint8_t svc, uint8_t cmd, const uint8_t* payload, size_t len,
                uint8_t* out, size_t cap);

// Response frame: same shape but magic F3 and svc/cmd echoed from the request.
int build_response(const uint8_t* request, const uint8_t* payload, size_t len,
                   uint8_t* out, size_t cap);

// msgid 45 (svc 0x08 / cmd 0x0a): the earbud sends four TLVs describing its
// audio capabilities and a Huawei phone answers with the flattened 13-byte
// value. Layout: type1=value(u32), type2=absVolume(1), type3=join(u16),
// type4=music/HWA/other(u16 x3). Returns 0 on success, -1 when a field is
// missing or malformed (caller then falls back to the captured defaults).
int audio_cap_flatten(const uint8_t* tlv, size_t len, uint8_t out[13]);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_PROTOCOL_H
