// 作者：WorkBuddy
#include "l2hc_spatial.h"

#include <sys/system_properties.h>

#include <stdio.h>
#include <string.h>

#include "l2c_echo_hook.h"
#include "port_api.h"

namespace l2hc {
namespace spatial {
namespace {

constexpr char kPropMode[] = "persist.codecinjector.l2hc.spatial.mode";
constexpr char kPropFrame[] = "persist.codecinjector.l2hc.spatial.frame";

// 单帧上限：Hiecho 帧实际不过百字节，256 足够，且能挡住误填的长串。
constexpr size_t kMaxFrameBytes = 256;

int g_mode = 0;
uint8_t g_frame[kMaxFrameBytes];
size_t g_frame_len = 0;

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 解析用户填入的十六进制帧。要求：偶数长度、非空、完整 2 字节一组。
// 首字节必须是 Hiecho 请求 0x3F（0xF3 是应答，发给耳机会被忽略）。
// CRC 由抓包原样提供，这里不重算：用户抓到的就是已被耳机接受的帧。
bool parse_frame(const char* hex, uint8_t* out, size_t* len) {
    if (!hex || !out || !len) return false;
    const size_t text = strnlen(hex, kMaxFrameBytes * 2 + 2);
    if (text == 0 || (text & 1) != 0 || text / 2 > kMaxFrameBytes) return false;
    const size_t bytes = text / 2;
    if (bytes < 5) return false;
    for (size_t i = 0; i < bytes; ++i) {
        const int hi = hex_nibble(hex[i * 2]);
        const int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    if (out[0] != 0x3F) return false;
    *len = bytes;
    return true;
}

}  // namespace

void install() {
    char value[PROP_VALUE_MAX] = {0};
    const int n = __system_property_get(kPropMode, value);
    g_mode = (n > 0) ? (value[0] - '0') : 0;
    if (g_mode < 0 || g_mode > 2) g_mode = 0;
    g_frame_len = 0;

    if (g_mode >= 2) {
        char hex[PROP_VALUE_MAX] = {0};
        if (__system_property_get(kPropFrame, hex) <= 0 ||
            !parse_frame(hex, g_frame, &g_frame_len)) {
            g_frame_len = 0;
            port::info("l2hc_spatial_bad_frame", 0, 0);
        }
    }
    port::info("l2hc_spatial_mode", g_mode, static_cast<int>(g_frame_len));
}

void on_stream_start() {
    if (g_mode < 1) return;
    // 耳机端渲染时，模块自己的 Dolby 阶段必须让路，否则同样的内容被处理两次。
    // L2HC 目前本来就不调用 port::spatial().process()，这里是显式固化，
    // 防止以后接入时悄悄叠加。
    port::spatial().set_enabled(false);
    if (g_mode >= 2 && g_frame_len > 0) {
        const bool sent = echo::send_raw_frame(g_frame, g_frame_len);
        port::info("l2hc_spatial_frame", sent ? 1 : 0, static_cast<int>(g_frame_len));
    }
}

int mode() { return g_mode; }

int set_mode(int mode) {
    if (mode < 0 || mode > 2) mode = 0;
    g_mode = mode;
    // 持久化，供下次蓝牙进程启动 install() 恢复。写属性失败不影响本次生效。
    char value[8] = {0};
    snprintf(value, sizeof(value), "%d", mode);
    __system_property_set(kPropMode, value);
    if (mode >= 2) {
        char hex[PROP_VALUE_MAX] = {0};
        g_frame_len = 0;
        if (__system_property_get(kPropFrame, hex) > 0 &&
            parse_frame(hex, g_frame, &g_frame_len)) {
            // parsed
        } else {
            port::info("l2hc_spatial_bad_frame", 0, 0);
        }
    }
    port::info("l2hc_spatial_set_mode", mode, static_cast<int>(g_frame_len));
    return g_mode;
}

}  // namespace spatial
}  // namespace l2hc
