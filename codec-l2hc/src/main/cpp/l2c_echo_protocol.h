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

// Hiecho 的 (svc, cmd) 空间。svc 是服务号，cmd 是该服务里的命令号；
// 两者一起决定一个 msgid。下面的常量来自 lib_hiecho.so 的服务表，
// 线上抓包逐条核对过。
//
constexpr uint8_t kSvcServiceCap = 0x01;   // 服务能力列表
constexpr uint8_t kCmdServiceCap = 0x01;
constexpr uint8_t kMsgServiceCap = 0x01;    // msgid 1
constexpr uint8_t kSvcDts = 0x04;           // DTS，含 AT 隧道
constexpr uint8_t kSvcAudio = 0x08;         // 音频通路
constexpr uint8_t kCmdAudioCap = 0x0a;
constexpr uint8_t kMsgAudioCap = 0x2d;      // msgid 45
constexpr uint8_t kSvcDevice = 0x09;        // 设备服务，msgid 35..38
constexpr uint8_t kCmdDeviceDesc = 0x01;
constexpr uint8_t kMsgDeviceDesc = 0x23;    // msgid 35
constexpr uint8_t kCmdSevAdv = 0x0b;
constexpr uint8_t kMsgSevAdv = 0x11;        // msgid 17
constexpr uint8_t kCmdAcctHash = 0x0d;
constexpr uint8_t kMsgAcctHash = 0x2c;      // msgid 44
constexpr uint8_t kMsgResult = 0x7f;        // 单字节状态字段的结果 TLV

// 音频能力交换的扁平值长度：值(u32) + 绝对音量(1) + join(u16) +
// music/HWA/other(u16 x3)。
constexpr size_t kAudioCapLen = 13;

// FreeClip 2 向华为手机上报的值：value 19、absVolume 1、join 385 ms，
// music / HWA / other 各 280 ms。华为真机发的那一帧就是这组数。
constexpr uint8_t kAudioCapDefault[kAudioCapLen] = {
    0x13, 0x00, 0x00, 0x00, 0x01, 0x81, 0x01,
    0x18, 0x01, 0x18, 0x01, 0x18, 0x01};

// 我们通告的服务能力列表：十个 SID 的字面列表。
constexpr uint8_t kServiceCap[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};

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

// ---- 以下是配对期主动发出的帧，移植自老项目 hiecho.c ----
//
// (svc, cmd) -> msgid 的映射表。不知道这一对时返回 -1，调用方退回用请求自己的
// 首字节（华为的默认分支就是这么做的）。
int msgid_of(uint8_t svc, uint8_t cmd);

// 一个 TLV：[type:u8][len:u16le][value]。type 为 0 或整段值全是 0xFF 时拒绝
// —— 对端的组合器（HiechoCommonResultComb 一类）就是这么筛的。
// 成功返回写入长度，容量不足或被拒返回 -1。
int tlv_put(uint8_t* out, size_t cap, uint8_t type, size_t len, const uint8_t* val);

// 主动的 msgid 1（服务能力列表）请求：问对端实现了哪些 SID。
// [3F][01][01][01][0A 00][01 02 .. 0A][crc16le]，共 18 字节。
// 抓包里华为真机和老项目发出的这一帧逐字节相同（crc 0x6512）。
int build_cap_request(uint8_t* out, size_t cap);

// 主动的 msgid 35（设备描述）：融合配对的触发开关。
// [3F][09][01][23][01 00][mode][crc16le]，共 9 字节。
// 老项目用 TLV type 0x23（= msgid 35），华为真机用 0x01，两者都拿到同样的
// 56 字节设备档案应答；这里跟老项目。
int build_desc_request(uint8_t* out, size_t cap, uint8_t mode);

// 主动的 [3F][svc][cmd][msgid][len:u16le][value][crc16le]。
// msgid 17（服务宣告，39 字节）和 msgid 44（账号哈希，33 字节）都走这个形状。
int build_msgid_frame(uint8_t svc, uint8_t cmd, uint8_t msgid,
                      const uint8_t* value, size_t value_len,
                      uint8_t* out, size_t cap);

// 主动的 msgid 45（音频能力）：四个 TLV 共 25 字节，**没有** [msgType][len]
// 前缀 —— 这是原生发起的形状。
// [3F][08][0A][TLV...][crc16le]，共 30 字节。
int build_audio_cap_request(uint8_t* out, size_t cap, const uint8_t caps[13]);

// 从 svc1/cmd1 的载荷里取出对端的 SID 列表。载荷形如 [01][0A 00][10 个 SID]。
// 成功返回 SID 个数，畸形返回 -1。
int decode_sid_list(const uint8_t* payload, size_t len, uint8_t* out, size_t cap);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_PROTOCOL_H
