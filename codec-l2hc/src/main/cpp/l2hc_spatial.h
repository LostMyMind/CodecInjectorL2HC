// 作者：WorkBuddy
#pragma once

// 华为「原版空间音效」接入层。
//
// 华为空间音频分两种：高清空间音频在华为手机端渲染（闭源引擎，本项目不可移植），
// 独立空间音频在耳机端渲染（任意手机可用，由华为智慧音频 App 下发开关命令）。
// 这里接入的是后者：
//   1. mode>=1 时强制关闭本模块的 Dolby 阶段，保证耳机端渲染不被二次处理；
//   2. mode>=2 时把用户抓包得到的 Hiecho 命令帧沿已建立的链路重发。
//
// 命令字节绝不硬编码：由 persist.codecinjector.l2hc.spatial.frame 提供，默认不动作。
#include <stdint.h>

namespace l2hc {
namespace spatial {

// 进程启动时调用一次（在 codec bind、Hiecho hook 安装之后）。
void install();

// 每次 L2HC 会话成功 init() 后调用：应用透传模式并重发已配置的命令帧。
void on_stream_start();

// 当前模式（0/1/2），供诊断。
int mode();

// 运行时切换模式（界面开关调用）：先更新内存立即生效，再写回 persist 属性
// 供下次启动恢复。mode>=2 时顺带重读命令帧属性。返回实际生效的模式。
int set_mode(int mode);

}  // namespace spatial
}  // namespace l2hc
