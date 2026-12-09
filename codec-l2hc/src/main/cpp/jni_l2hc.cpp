// 作者：LostMyMind
#include <jni.h>

#include "l2c_echo_hook.h"
#include "l2hc_codec_state.h"
#include "l2hc_interface.h"
#include "port_api.h"

extern "C" __attribute__((visibility("default"), used)) JNIEXPORT void JNICALL
Java_io_github_wxxsfxyzm_codecinjector_l2hc_L2hcNative_nativeSetQualityMode(JNIEnv*, jclass,
                                                                            jint mode) {
    l2hc::set_quality_mode(static_cast<uint32_t>(mode));
    port::info("l2hc_quality_mode", mode, 0);
}

extern "C" __attribute__((visibility("default"), used)) JNIEXPORT void JNICALL
Java_io_github_wxxsfxyzm_codecinjector_l2hc_L2hcNative_nativeSetEchoEnabled(JNIEnv*, jclass,
                                                                            jboolean enabled) {
    l2hc::echo::set_enabled(enabled == JNI_TRUE);
    port::info("l2hc_echo_enabled", enabled == JNI_TRUE, 0);
}

extern "C" __attribute__((visibility("default"), used)) JNIEXPORT void JNICALL
Java_io_github_wxxsfxyzm_codecinjector_l2hc_L2hcNative_nativeSetRate96k(JNIEnv*, jclass,
                                                                        jboolean enabled) {
    l2hc::set_rate_preference(enabled == JNI_TRUE);
    port::info("l2hc_rate_96k_pref", enabled == JNI_TRUE, 0);
}

// 最近一次协商读到的栈显式速率请求（kUser+8 原值）：
// 0=无请求、2=显式48k、8=显式96k、10=48|96 掩码。
extern "C" __attribute__((visibility("default"), used)) JNIEXPORT jint JNICALL
Java_io_github_wxxsfxyzm_codecinjector_l2hc_L2hcNative_nativeLastRateRequest(JNIEnv*, jclass) {
    return static_cast<jint>(l2hc::last_rate_request_value());
}
