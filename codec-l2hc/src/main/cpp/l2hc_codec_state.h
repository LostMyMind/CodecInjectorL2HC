// 作者：LostMyMind
#pragma once

// 对已构造好的 Android 17 A2dpCodecConfig 对象（华为 L2HC）的操作。
// 构造、同步与注册属于核心层（stack.cpp），与 SSC、AAC-ELD 完全一样。
//

#include <stdint.h>

namespace l2hc {

// 源 codec 槽位。16 在这版栈上是空闲的 UNKNOWN 源索引
// （17=AAC-ELD、18=SSC 是我们的；21..29 是 sink 槽）。
// 保持单一常量，便于在别的 ROM 上适配时只改一处。
constexpr int32_t kIndex = 16;

bool init_codec(void* object);
bool set_peer_capability(void* object, const uint8_t* peer);
uint8_t select_codec(void* object, const uint8_t* peer, bool is_capability,
                     uint8_t* selected);
// 框架没有显式请求速率的连接所用的采样率偏好（Hz）。
// 0=未设置（Java 首次连接按耳机声明最高档初始化）；
// 44100/48000/88200/96000=用户设定，跨重连一直沿用。
// 显式的每连接 kUser 请求仍优先于这个。
void set_rate_preference(uint32_t hz);
// 当前持久化的偏好 Hz（0=未设置），供 JNI 回读。
uint32_t preferred_rate();
// 对活 codec 对象计算出的期望采样率（Hz）：框架显式的 kUser+8
// 速率请求（开发者选项采样率下拉，AOSP SAMPLE_RATE 位）优先，
// 只认编码器支持的 44100/48000/88200/96000；192k 等忽略。
// 没有显式请求时以 set_rate_preference() 持久化的偏好兜底。
// select_codec() 和 setCodecConfig 适配器都用它，保证选中的 CIE 与线上
// SET_CONFIGURATION 永不分歧。返回 0 表示无请求（调用方用默认 48k）。
uint32_t requested_rate_for(const void* object);
// 最近一次协商读到的栈显式速率请求（kUser+8 原值）：
// 0=无请求、2=kRate48k(48k)、8=kRate96k(96k)、10=48|96 掩码。
// Java 只在值为显式 2/8 时才把观察到的采样率写回持久化偏好，
// 避免非用户发起的 48k 协商瞬态污染偏好。
uint32_t last_rate_request_value();

}  // namespace l2hc
