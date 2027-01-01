// 作者：WorkBuddy
#include "l2hc_spatial.h"

#include <sys/system_properties.h>

#include <atomic>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "l2c_echo_hook.h"
#include "port_api.h"

namespace l2hc {
namespace spatial {
namespace {

constexpr char kPropMode[] = "persist.codecinjector.l2hc.spatial.mode";
constexpr char kPropFrame[] = "persist.codecinjector.l2hc.spatial.frame";

// 单帧上限：Hiecho 帧实际不过百字节，256 足够，且能挡住误填的长串。
constexpr size_t kMaxFrameBytes = 256;

std::atomic<int> g_mode{0};
// 串行化 Dolby 阶段 start/stop（编码线程 init/cleanup 与界面开关线程 set_mode）。
std::mutex g_lifecycle;
bool g_stream_active = false;
uint32_t g_stream_rate = 0;
size_t g_stream_frames = 0;

// ---------------------------------------------------------------------------
// 场景音效：手机端混响氛围（2027-01-01）。
// 耳机 0x18/0x03 场景只对 AAC 链路的耳机端渲染有意义；L2HC 下改由本模块在
// Dolby 渲染后叠加 Freeverb 拓扑的立体声混响，用「衰减时长 + 湿度 + 声场宽度」
// 三个维度的差异做出可闻的剧场/影院/音乐厅区别。scene=0 直通零开销。
constexpr char kPropScene[] = "persist.codecinjector.l2hc.spatial.scene";
std::atomic<int> g_scene{0};

constexpr int kCombCount = 8;
constexpr int kAllpassCount = 4;
// comb 延迟（ms），Freeverb 经典值；R 通道再加 spread 偏移展宽声场。
constexpr float kCombMs[kCombCount] = {29.7f, 37.1f, 41.1f, 43.7f, 47.3f, 51.1f, 53.3f, 59.7f};
constexpr float kAllpassMs[kAllpassCount] = {12.6f, 10.0f, 7.7f, 5.1f};
constexpr float kSpreadMaxMs = 1.9f;   // spread=1 时 R 通道最大额外延迟
constexpr float kInputGain = 0.015f;   // Freeverb 输入定标，防梳状过载
// 湿声总定标：comb 稳态输出≈输入0.015/(1-反馈)，湿声需乘 1 量级才与 Freeverb
// 原版同级（约比干声低 20~25dB）。v1.0.14 误用输入定标 0.015 当输出定标，
// 湿声被压到约 -70dB，三个场景全部不可闻——本次修正的根因。
constexpr float kWetScale = 1.2f;
constexpr float kAllpassFeedback = 0.5f;
constexpr float kFeedbackMax = 0.90f;  // 最长尾音上限

// room→comb 反馈（0.10+0.98*room，上限 kFeedbackMax），damp→反馈环路低通系数，
// wet→湿度，spread∈[0,1]→立体声宽度。comb 平均延迟≈45ms，按 RT60=3d/log10(1/fb)
// 精确标定三场景尾音：剧场≈0.7s（fb 0.639）、影院≈1.5s（fb 0.806）、音乐厅≈2.3s
// （fb 0.874）；damp 依次变亮（0.62/0.45/0.25），湿度依次变大。
struct ScenePreset { float room; float damp; float wet; float spread; };
constexpr ScenePreset kPresets[4] = {
    {0.00f, 0.00f, 0.00f, 0.00f},   // 0 默认空间：直通
    {0.55f, 0.62f, 0.35f, 0.25f},   // 1 有声剧场：小而近，短尾音，偏暗
    {0.72f, 0.45f, 0.45f, 0.60f},   // 2 电影院：大而散，中尾音
    {0.79f, 0.25f, 0.60f, 1.00f},   // 3 音乐厅：最长尾音，最亮最宽
};

struct Comb {
    std::vector<float> buf;
    size_t idx = 0;
    float store = 0.0f;
    size_t delay = 1;   // 本条 comb 的延迟（样本数）
};
struct Allpass {
    std::vector<float> buf;
    size_t idx = 0;
    size_t delay = 1;
};
struct SceneEngine {
    uint32_t rate = 0;
    int built_scene = -1;
    float feedback = 0;
    float damp = 0;
    float wet = 0;
    size_t spread = 0;  // R 通道偏移样本数
    Comb comb_l[kCombCount];
    Comb comb_r[kCombCount];
    Allpass ap_l[kAllpassCount];
    Allpass ap_r[kAllpassCount];
};
SceneEngine g_eng;
std::mutex g_scene_mutex;   // 重配在编码线程 process_scene 内完成；set_scene 只写原子

// 分配/重置延迟线并应用当前场景参数。缓冲按最大延迟分配，切场景无需重配。
void scene_rebuild_locked(uint32_t rate, int scene) {
    const ScenePreset& p = kPresets[scene];
    g_eng.rate = rate;
    g_eng.built_scene = scene;
    // 重建仅在切场景/采样率变化时发生一次，打点便于真机验证混响确实在跑。
    port::info("l2hc_scene_engine", scene, static_cast<int>(rate));
    g_eng.feedback = 0.10f + 0.98f * p.room;
    if (g_eng.feedback > kFeedbackMax) g_eng.feedback = kFeedbackMax;
    g_eng.damp = p.damp;
    g_eng.wet = p.wet * kWetScale;
    g_eng.spread = static_cast<size_t>(kSpreadMaxMs * 0.001f * rate * p.spread);
    const size_t comb_max =
            static_cast<size_t>((kCombMs[kCombCount - 1] + kSpreadMaxMs) * 0.001f * rate) + 2;
    const size_t ap_max =
            static_cast<size_t>((kAllpassMs[0] + kSpreadMaxMs) * 0.001f * rate) + 2;
    for (int c = 0; c < kCombCount; ++c) {
        const size_t base = static_cast<size_t>(kCombMs[c] * 0.001f * rate);
        const size_t dl = base < 1 ? 1 : base;
        const size_t dr = dl + g_eng.spread;
        g_eng.comb_l[c].buf.assign(comb_max, 0.0f);
        g_eng.comb_l[c].idx = 0;
        g_eng.comb_l[c].store = 0.0f;
        g_eng.comb_l[c].delay = dl;
        g_eng.comb_r[c].buf.assign(comb_max, 0.0f);
        g_eng.comb_r[c].idx = 0;
        g_eng.comb_r[c].store = 0.0f;
        g_eng.comb_r[c].delay = dr;
    }
    for (int a = 0; a < kAllpassCount; ++a) {
        const size_t base = static_cast<size_t>(kAllpassMs[a] * 0.001f * rate);
        const size_t dl = base < 1 ? 1 : base;
        const size_t dr = dl + g_eng.spread;
        g_eng.ap_l[a].buf.assign(ap_max, 0.0f);
        g_eng.ap_l[a].idx = 0;
        g_eng.ap_l[a].delay = dl;
        g_eng.ap_r[a].buf.assign(ap_max, 0.0f);
        g_eng.ap_r[a].idx = 0;
        g_eng.ap_r[a].delay = dr;
    }
}

float scene_comb(Comb& c, float in, size_t delay) {
    const float y = c.buf[c.idx];
    c.store = y * (1.0f - g_eng.damp) + c.store * g_eng.damp;
    c.buf[c.idx] = in + c.store * g_eng.feedback;
    if (++c.idx >= delay) c.idx = 0;
    return y;
}

float scene_allpass(Allpass& a, float in, size_t delay) {
    const float y = a.buf[a.idx];
    const float out = -in + y;
    a.buf[a.idx] = in + y * kAllpassFeedback;
    if (++a.idx >= delay) a.idx = 0;
    return out;
}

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

// 调用方须持有 g_lifecycle。
void ensure_stage_locked(bool on) {
    if (on) {
        if (port::spatial().running()) return;
        if (!g_stream_active || g_stream_rate == 0 || g_stream_frames == 0) return;
        const bool ok = port::spatial().start(g_stream_rate, g_stream_frames);
        port::info("l2hc_spatial_stage", ok ? 1 : 0,
                   static_cast<int>(g_stream_rate));
    } else {
        port::spatial().stop();
    }
}

}  // namespace

void install() {
    char value[PROP_VALUE_MAX] = {0};
    const int n = __system_property_get(kPropMode, value);
    int mode = (n > 0) ? (value[0] - '0') : 0;
    if (mode < 0 || mode > 2) mode = 0;
    g_mode.store(mode, std::memory_order_relaxed);
    g_frame_len = 0;

    char scene_value[PROP_VALUE_MAX] = {0};
    const int sn = __system_property_get(kPropScene, scene_value);
    int scene = (sn > 0) ? (scene_value[0] - '0') : 0;
    if (scene < 0 || scene > 3) scene = 0;
    g_scene.store(scene, std::memory_order_relaxed);

    if (mode >= 2) {
        char hex[PROP_VALUE_MAX] = {0};
        if (__system_property_get(kPropFrame, hex) <= 0 ||
            !parse_frame(hex, g_frame, &g_frame_len)) {
            g_frame_len = 0;
            port::info("l2hc_spatial_bad_frame", 0, 0);
        }
    }
    port::info("l2hc_spatial_mode", mode, static_cast<int>(g_frame_len));
}

void on_stream_start(uint32_t sample_rate, size_t frame_samples) {
    std::lock_guard<std::mutex> lock(g_lifecycle);
    g_stream_active = true;
    g_stream_rate = sample_rate;
    g_stream_frames = frame_samples;
    const int mode = g_mode.load(std::memory_order_relaxed);
    // 手机端 Dolby 空间渲染：mode>=1 时为本会话启动效果阶段；mode=0 不做任何事，
    // 保证 640/960 高码率下没有额外开销。
    ensure_stage_locked(mode >= 1);
    port::info("l2hc_spatial_stream", mode, static_cast<int>(sample_rate));
    if (mode >= 2 && g_frame_len > 0) {
        const bool sent = echo::send_raw_frame(g_frame, g_frame_len);
        port::info("l2hc_spatial_frame", sent ? 1 : 0, static_cast<int>(g_frame_len));
    }
}

void on_stream_stop() {
    std::lock_guard<std::mutex> lock(g_lifecycle);
    g_stream_active = false;
    g_stream_rate = 0;
    g_stream_frames = 0;
    port::spatial().stop();
}

int mode() { return g_mode.load(std::memory_order_relaxed); }

int set_mode(int mode) {
    if (mode < 0 || mode > 2) mode = 0;
    g_mode.store(mode, std::memory_order_relaxed);
    // 持久化，供下次蓝牙进程启动 install() 恢复。写属性失败不影响本次生效。
    char value[8] = {0};
    snprintf(value, sizeof(value), "%d", mode);
    __system_property_set(kPropMode, value);
    if (mode >= 2) {
        char hex[PROP_VALUE_MAX] = {0};
        if (__system_property_get(kPropFrame, hex) > 0 &&
            parse_frame(hex, g_frame, &g_frame_len)) {
            // parsed
        } else {
            g_frame_len = 0;
            port::info("l2hc_spatial_bad_frame", 0, 0);
        }
    } else {
        g_frame_len = 0;
    }
    bool active;
    {
        std::lock_guard<std::mutex> lock(g_lifecycle);
        // 播放中切换：立即启动/停止 Dolby 阶段，无需重启 L2HC 编码会话。
        ensure_stage_locked(mode >= 1);
        active = g_stream_active;
    }
    port::info("l2hc_spatial_set_mode", mode, active ? 1 : 0);
    return mode;
}

int scene() { return g_scene.load(std::memory_order_relaxed); }

int set_scene(int scene) {
    if (scene < 0 || scene > 3) scene = 0;
    g_scene.store(scene, std::memory_order_relaxed);
    char value[8] = {0};
    snprintf(value, sizeof(value), "%d", scene);
    __system_property_set(kPropScene, value);
    port::info("l2hc_spatial_scene", scene, 0);
    return scene;
}

void process_scene(int32_t* pcm, uint32_t frames, uint32_t sample_rate) {
    const int scene = g_scene.load(std::memory_order_relaxed);
    if (scene <= 0 || scene > 3 || frames == 0 || sample_rate == 0) return;
    if (sample_rate < 32000 || sample_rate > 192000) return;

    std::lock_guard<std::mutex> lock(g_scene_mutex);
    if (g_eng.rate != sample_rate || g_eng.built_scene != scene) {
        scene_rebuild_locked(sample_rate, scene);
    }
    constexpr float kQ = 1.0f / 8388608.0f;   // Q8.23 → float
    constexpr float kQInv = 8388608.0f;

    for (uint32_t f = 0; f < frames; ++f) {
        int32_t* ch = pcm + f * 2;
        const float dry_l = ch[0] * kQ;
        const float dry_r = ch[1] * kQ;
        const float in_l = dry_l * kInputGain;
        const float in_r = dry_r * kInputGain;
        float wet_l = 0.0f;
        float wet_r = 0.0f;
        for (int c = 0; c < kCombCount; ++c) {
            wet_l += scene_comb(g_eng.comb_l[c], in_l, g_eng.comb_l[c].delay);
            wet_r += scene_comb(g_eng.comb_r[c], in_r, g_eng.comb_r[c].delay);
        }
        for (int a = 0; a < kAllpassCount; ++a) {
            wet_l = scene_allpass(g_eng.ap_l[a], wet_l, g_eng.ap_l[a].delay);
            wet_r = scene_allpass(g_eng.ap_r[a], wet_r, g_eng.ap_r[a].delay);
        }
        ch[0] = static_cast<int32_t>((dry_l + wet_l * g_eng.wet) * kQInv);
        ch[1] = static_cast<int32_t>((dry_r + wet_r * g_eng.wet) * kQInv);
        ch[0] = ch[0] < -8388608 ? -8388608 : (ch[0] > 8388607 ? 8388607 : ch[0]);
        ch[1] = ch[1] < -8388608 ? -8388608 : (ch[1] > 8388607 ? 8388607 : ch[1]);
    }
    // 抑制静音期 denormal 冻结。
    for (int c = 0; c < kCombCount; ++c) {
        if (fabsf(g_eng.comb_l[c].store) < 1e-15f) g_eng.comb_l[c].store = 0.0f;
        if (fabsf(g_eng.comb_r[c].store) < 1e-15f) g_eng.comb_r[c].store = 0.0f;
    }
}

}  // namespace spatial
}  // namespace l2hc
