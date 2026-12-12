// 作者：LostMyMind
#pragma once

// 序列化后的 L2HC 源会话：把栈给的 packed 24-bit PCM 累积成编码块，
// 驱动华为的 libl2hcV2 编码器，并通过 L2HC packetizer 把每帧交给栈的
// enqueue 回调。全插件共用一个会话，和 SSC、AAC-ELD 一样
// （栈同一时刻只跑一个源编码器）。

#include "a2dp_types.h"
#include "codec_plugin.h"

namespace l2hc {

// 绑定 vendor 编码器，返回栈使用的八槽接口。
// 当 libl2hcV2.so 或其入口点不可用时返回 nullptr。
const port::EncoderInterface* bind(const port::StackApi& stack);

// 来自开发者选项的码率档位：0 自适应（从 960 kbps 起，遇 ACL 拥塞沿
// 960/640/320/192 阶梯降档），1/2/3/4 固定 960/640/320/192 kbps。
// 对正在播放的流立即生效，下次编码器初始化也生效。
void set_quality_mode(uint32_t mode);
// 当前码率（bps），由 codec table 上报。
int32_t current_bitrate_bps();

// 协商出的码率阶梯快照（kbps，从高到低），供开发者选项显示真实档位值。
// 返回写入的元素个数，最多写 capacity 个。
size_t bitrate_ladder_snapshot(uint16_t* out, size_t capacity);
// 当前自适应实际码率（kbps）。
uint32_t active_bitrate_kbps();

}  // namespace l2hc
