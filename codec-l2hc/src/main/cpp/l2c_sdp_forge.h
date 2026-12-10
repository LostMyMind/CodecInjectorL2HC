// 作者：LostMyMind
// 往手机的 SDP 数据库里塞一条华为 TWS 服务记录（UUID 0xFE35）。
//
// 为什么非要有它。耳机在打开 AVDTP 之前会连问三次
//     ServiceSearchAttributeRequest(search = UUID 0xFE35, attr = 0xFFFF, max = 300)
// 真实抓包里小米的回答是 len=5，也就是零条记录：耳机由此判定「对面不是华为
// 手机」，于是只通告 SBC/AAC。把整段 Hiecho 对话做对还不够，这条记录是另一半。
//
// 记录里放什么，是从华为真机的回答反推的：真机答 len=137，老项目注入后答
// len=302。0xFE35 的语义没人公开，P50/P60 的包里也找不到这个名字，所以这条
// 记录是按通用 SDP 骨架加上耳机点名要的那个 0xFFFF 属性拼出来的 —— 抓包就是
// 检验：耳机从两个 SEP 变成四个，就是形状够用；不够就改 0xFFFF 的值。
//
// 时机。蓝牙进程一启动就伪造，并每 200 ms 重试到成功为止（SDP 数据库要等
// 蓝牙进程起来一阵子才建好，那之前调 SDP_CreateRecord() 会解引用空数据库）。
// 必须在耳机做 SDP 查询之前写进去：耳机会查手机的 SDP 数据库找那条 0xFE35
// 记录来决定要不要通告 L2HC。晚一步，第一次协商就只能落到 AAC。
#ifndef L2HC_L2C_SDP_FORGE_H
#define L2HC_L2C_SDP_FORGE_H

#include "codec_plugin.h"
#include "elf_symbols.h"

namespace l2hc {
namespace echo {

// 解析栈里的 SDP 数据库 API。返回解析到的符号个数（0..3）。
int sdp_forge_install(const port::StackApi& stack);

// 进程启动即调用：先试一次，失败则起后台线程重试。返回是否已安排好。
bool sdp_forge_start_early();

// 在第一帧 Hiecho 到来时调用。返回 true 表示记录已经写进数据库。
bool sdp_forge_trigger();

}  // namespace echo
}  // namespace l2hc

#endif  // L2HC_L2C_SDP_FORGE_H
