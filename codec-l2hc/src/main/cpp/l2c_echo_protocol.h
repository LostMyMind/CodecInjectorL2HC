// 作者：LostMyMind
// 华为 Hiecho / Echo1 audio-SDP 握手协议，刻意不依赖栈和 Android，
// 以便在主机上做单元测试。
//
// 耳机只有在这次交换完成后才会通告 L2HC SEP：手机必须用自带的 profile
// 数据块应答耳机的 Echo1 audio-SDP 请求。这是标准 A2DP vendor codec 插件永远
// 看不到的一环，因为它假设对方会在普通 GET_CAPABILITIES 里声明 L2HC。
//
//
// 线上事实（从 lib_hiecho.so 读出并在 FreeClip 2 上确认）：
//   帧  = [0x3F 请求 | 0xF3 应答][svc][cmd][TLV...][crc16le]
//   TLV = [type:u8][len:u16le][value:len]
//   Echo1 = svc 0x05 / cmd 0x01 上的 msgid 9，value 是一个 9 字节块
//   CRC = CRC-16/BUYPASS 多项式 0x8005 初值 0，高位在前，无 xorout
#ifndef L2HC_L2C_ECHO_PROTOCOL_H
#define L2HC_L2C_ECHO_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

namespace l2hc {
namespace echo {

constexpr uint8_t kReqMagic = 0x3F;
constexpr uint8_t kRspMagic = 0xF3;
constexpr uint8_t kSvcPairConn = 0x05;   // msgid 9（Echo1）走这里
constexpr uint8_t kCmdSdp = 0x01;
constexpr uint8_t kEcho1TlvType = 0x09;
constexpr size_t kEcho1Len = 9;
constexpr size_t kEcho1TlvLen = 3 + kEcho1Len;

// profile 数据块。线上顺序与结构体顺序不同：序列化器依次写
// mode、profiles(u32 小端)、product、version(u16 小端)，第 0 字节保留。
struct Echo1 {
    uint8_t mode;
    uint16_t version;
    uint32_t profiles;
    uint8_t product;
};

// 华为手机发给 FreeClip 2 的默认值（来自 P60 序列化器）。
constexpr Echo1 kDefaultEcho1{1, 0x0502, 0x03E8815Au, 1};

// profiles 的 bit 26 是 UHD 开关；小米控制器点不亮它
// （没有 HCI 厂商事件 0xFE），所以保持清零。保留命名仅为诊断用。
constexpr uint32_t kProfileBit26 = 0x04000000u;

void echo1_defaults(Echo1* out);
int echo1_pack(const Echo1& in, uint8_t out[kEcho1Len]);
int echo1_unpack(const uint8_t in[kEcho1Len], Echo1* out);
int echo1_pack_tlv(const Echo1& in, uint8_t* out, size_t cap);
int echo1_unpack_tlv(const uint8_t* value, size_t len, Echo1* out);

// 对帧尾之前的所有字节做 CRC-16/BUYPASS。
uint16_t crc16(const uint8_t* data, size_t len);

// 构造完整的 Echo1 请求帧：[3F][05][01][09][09 00][block][crc16le]。
// 返回总长度（17），容量不足返回 -1。
int build_echo1_request(uint8_t* out, size_t cap, const Echo1& echo);

// 由入站请求构造完整的 Echo1 应答帧：magic 翻为
// F3，svc/cmd 照抄，value 用我们自己的 9 字节块，重算 CRC。
// 返回总长度，输入畸形或容量不足返回 -1。
int build_echo1_response(const uint8_t* request, size_t len, const Echo1& echo,
                         uint8_t* out, size_t cap);

// 若 `request` 是携带 9 字节块的、格式良好的 Echo1 audio-SDP 请求则为真。
// 带其它 TLV 的 svc5/cmd1 帧刻意不当作 Echo1（真实抓包出现过这种帧）。
//
bool is_echo1_request(const uint8_t* data, size_t len);

// 给定对方的应答，若带 Echo1 块就解出来。接受 FreeClip 2 上见过的
// 三种线上形式：裸 9 字节块、12 字节的 [09][09 00] TLV，
// 以及耳机实际应答用的 25 字节四 TLV 形式（type 1=mode、3=profiles、
// 4=product、5=version）。成功返回 0。`data` 是整帧（头部 + payload + crc）。
//
int decode_peer_echo1(const uint8_t* data, size_t len, Echo1* out);

// 把一串 [type][len:u16le][value] TLV 解析成 Echo1 块。
// 这是耳机的应答形状，四个字段都必须有。
int decode_echo1_tlvs(const uint8_t* value, size_t len, Echo1* out);

// 通用 Hiecho 帧：[3F][svc][cmd][payload][crc16le]。华为手机在 A2DP START
// 完成的瞬间就发一个（msgid 2 = svc 0x02 / cmd 0x01，单字节 payload，
// 约 70 ms 内应答）；随后耳机开始解码。
int build_frame(uint8_t svc, uint8_t cmd, const uint8_t* payload, size_t len,
                uint8_t* out, size_t cap);

// 应答帧：形状相同，但 magic 为 F3，svc/cmd 照抄请求。
int build_response(const uint8_t* request, const uint8_t* payload, size_t len,
                   uint8_t* out, size_t cap);

// msgid 45（svc 0x08 / cmd 0x0a）：耳机发四个 TLV 描述其音频能力，
// 华为手机用扁平化的 13 字节值应答。布局：type1=value(u32)、type2=absVolume(1)、
// type3=join(u16)、type4=music/HWA/other(u16 x3)。成功返回 0，字段缺失或畸形
// 返回 -1（调用方随后回退到抓包得到的默认值）。
//
int audio_cap_flatten(const uint8_t* tlv, size_t len, uint8_t out[13]);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_PROTOCOL_H
