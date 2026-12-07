// Host test for the Hiecho/Echo1 wire data. All bytes here come from the P60
// Pro serializer and a FreeClip 2 capture (see G:/L2HC/work/recon/ECHO1-SDP.md);
// the point is to pin the byte order that is easy to get wrong.

#include "l2c_echo_protocol.h"

#include <cassert>
#include <cstring>

using namespace l2hc::echo;

int main() {
    // The nine-byte block a Huawei phone sends: byte 0 reserved, mode 1,
    // profiles 0x03E8815A little endian, product 1, version 0x0502 little endian.
    const uint8_t kExpected[9] = {0x00, 0x01, 0x5a, 0x81, 0xe8, 0x03, 0x01, 0x02, 0x05};
    uint8_t block[9];
    assert(echo1_pack(kDefaultEcho1, block) == 9);
    assert(memcmp(block, kExpected, 9) == 0);

    Echo1 decoded{};
    assert(echo1_unpack(kExpected, &decoded) == 0);
    assert(decoded.mode == 1 && decoded.profiles == 0x03E8815Au &&
           decoded.product == 1 && decoded.version == 0x0502);

    // TLV wrapper: [09][09 00][block].
    uint8_t tlv[12];
    assert(echo1_pack_tlv(kDefaultEcho1, tlv, sizeof(tlv)) == 12);
    assert(tlv[0] == 0x09 && tlv[1] == 0x09 && tlv[2] == 0x00);
    assert(memcmp(tlv + 3, kExpected, 9) == 0);

    // Full Echo1 request frame: [3F][05][01][09][09 00][block][crc16le] = 17.
    uint8_t frame[32];
    const int len = build_echo1_request(frame, sizeof(frame), kDefaultEcho1);
    assert(len == 17);
    assert(frame[0] == kReqMagic && frame[1] == 0x05 && frame[2] == 0x01);
    assert(memcmp(frame + 3, tlv, 12) == 0);
    const uint16_t crc = crc16(frame, 15);
    assert(frame[15] == static_cast<uint8_t>(crc & 0xff));
    assert(frame[16] == static_cast<uint8_t>(crc >> 8));

    assert(is_echo1_request(frame, 17));
    uint8_t bad[17];
    memcpy(bad, frame, 17);
    bad[1] = 0x06;  // wrong service
    assert(!is_echo1_request(bad, 17));

    // Response from a request: magic flips to F3, svc/cmd echoed, our block in.
    uint8_t response[32];
    const int rlen = build_echo1_response(frame, 17, kDefaultEcho1, response, sizeof(response));
    assert(rlen == 17);
    assert(response[0] == kRspMagic && response[1] == 0x05 && response[2] == 0x01);
    assert(crc16(response, 15) ==
           static_cast<uint16_t>(response[15] | (response[16] << 8)));

    return 0;
}
