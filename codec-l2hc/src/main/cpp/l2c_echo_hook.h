// 作者：LostMyMind
// 把 Hiecho 握手挂钩装进蓝牙栈。
//
// 挂钩点（全部在运行时按符号名解析，不用偏移、不用 map 文件）：
//   l2c_echo_data_cb        - 入站回声帧，第一个参数是 RawAddress
//   l2cu_send_peer_echo_req - 发送我们自己的请求（递增 L2CAP echo id）
//   l2c_echo_response       - 应答对方的请求
//   l2cu_find_lcb_by_bd_addr- RawAddress -> lcb，这样就不必去读 lcb+0x38
//
// L2HC codec 在 bind 时调用 install()（此时栈镜像已加载）。
// 符号解析或挂钩失败只会禁用握手，绝不会让 codec bind 失败。
#ifndef L2HC_L2C_ECHO_HOOK_H
#define L2HC_L2C_ECHO_HOOK_H

#include <stdint.h>

#include "codec_plugin.h"

namespace l2hc {
namespace echo {

// 返回挂钩是否安装成功。每个进程调用一次是安全的。
bool install(const port::StackApi& stack);

// 来自 Java feature 的运行时开关（默认开）。原子变量。
void set_enabled(bool enabled);
bool is_enabled();

// 沿最近一次完成 audio-SDP 的链路发送一帧原始 Hiecho 帧（含 0x3F 请求头）。
// 供「华为原版空间音效」的命令注入使用：调用方负责帧内容与 CRC，
// 本函数只做地址解析和底层发送。未安装/无 LCB 时返回 false，不影响正常出声。
// 该调用可能来自非 L2CAP 线程；缓冲区由调用方持有到返回。
bool send_raw_frame(const uint8_t* frame, size_t len);

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_ECHO_HOOK_H
