// 作者：LostMyMind
// L2HC 源编码器接口，形状仿照 SSC：一个 bind() 包装 vendor 编码器并返回
// EncoderInterface；init/cleanup/send_frames 累积 PCM 并把包 enqueue。
// 这里不挂钩任何栈内部逻辑 —— 握手在它自己的独立模块里，bind 时安装。
//

#include "l2hc_interface.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include "codec_object.h"
#include "l2hc_codec_info.h"
#include "l2hc_packet.h"
#include "l2hc_vendor.h"
#include "port_api.h"

namespace l2hc {
namespace {

using port::info;
using port::Read;
using port::Enqueue;
using port::Allocate;

constexpr uint32_t kChannels = 2;
constexpr uint32_t kBits = 24;
constexpr uint32_t kBytesPerSample = kBits / 8;
constexpr uint32_t kIntervalMs = 10;

// 码率（kbps）。阶梯从高到低。线上的 0x0160 CIE 是*能力*声明，并不锁定
// 实际码率，所以编码器速率可以在阶梯内变动而无需重协商 AVDTP。
// 960 kbps 的准确值来自老项目从华为 P60 libbluetooth.so 的
// L2hcV2A2dpVendorCodecBitrateString 逆向出的 8 档阶梯（960/640/528/320/256/192/144/96），
// 并在这副 0x4C37 耳机上实测稳定；1500/UHD 是耳机侧不可达，960 是稳定上限。
//
// 开发者档位：0 = 自适应（从最高档起步，遇 ACL 拥塞沿阶梯降档，长时间干净后恢复），
// 1/2/3/4 = 固定 960/640/320/192 kbps。
//
constexpr uint32_t kBitrateTop = 960;
constexpr uint32_t kBitrateHigh = 640;
constexpr uint32_t kBitrateMedium = 320;
constexpr uint32_t kBitrateLow = 192;
constexpr uint32_t kLadder[] = {kBitrateTop, kBitrateHigh, kBitrateMedium, kBitrateLow};
constexpr uint32_t kLadderSize = sizeof(kLadder) / sizeof(kLadder[0]);

// 自适应（档位 0）调参。源每 slot 写 10 ms 帧；一次 AVDT_WriteReq 失败
// 意味着 ACL 写路径拥塞。持续失败就快速降档，长时间无失败才升一档。
//
constexpr uint32_t kAbrEvalMs = 1000;      // 每秒评估一次失败差值
constexpr uint32_t kAbrDownFails = 3;      // 窗口内 >=3 次失败 => 降档
constexpr uint32_t kAbrUpTicks = 30;       // 30 秒零失败才允许升档
constexpr uint64_t kAbrCooldownUs = 60ULL * 1000 * 1000;  // 降档后 60 秒冷却

uint32_t bitrate_for_mode(uint32_t mode) {
    switch (mode) {
        case 1: return kBitrateTop;      // 960 kbps
        case 2: return kBitrateHigh;     // 640 kbps
        case 3: return kBitrateMedium;   // 320 kbps
        case 4: return kBitrateLow;      // 192 kbps
        case 0:
        default: return kLadder[0];  // 自适应从最高档（960）起步
    }
}

// 一个 10 ms 的 PCM 块，packed 24-bit 立体声。96 kHz 下是 960*2*3 = 5760
// 字节。kMaxFrameBytes 限制的是*压缩后*的帧，不是原始 PCM，
// 所以暂存缓冲单独按余量分配。
constexpr uint32_t kMaxPcmBytes = 960 * 2 * 3;
alignas(8) uint8_t pcm[kMaxPcmBytes + 64];
uint32_t pcm_fill;

Read read_pcm;
Enqueue enqueue;
Allocate allocate = nullptr;
Packetizer packets;
uint32_t sample_rate;
uint32_t frame_samples;
uint32_t block_bytes;
uint64_t previous_tick;
uint64_t pacing_clock;      // 单调发送时钟，不受栈 tick 抖动影响
uint32_t catchup_frames;    // 诊断：在补帧 tick 里发出的帧数
bool faulted;
uint32_t quality_mode = 0;  // 原子：由控制线程写
// 自适应码率状态（仅档位 0）。active_bitrate 是编码器实际运行的速率，
// 也是 current_bitrate_bps() 上报的值。
uint32_t active_bitrate = kBitrateTop;  // 原子
uint32_t ladder_index = 0;              // kLadder 的索引
uint32_t abr_last_fail;                 // 上次评估时的 enqueue_fail() 快照
uint64_t abr_last_eval;                 // 上次评估的单调时间
uint32_t abr_clean_ticks;               // 连续无写失败的 1 秒窗口数
uint64_t abr_last_down;                 // 上次降档的时间

uint64_t now_us() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000ULL;
}

// --- 诊断：注入已知的非零 PCM 音调来定位无声 ---
// 这个诊断已完成使命：现场日志确认软件会话、编码器、packetizer 和 AVDT
// 写路径都在跑（raw_fmq_read got==want==2880、write_req a=1 b=0）。
// 随后耳机在约 32 帧合成音调后把码流 ABORT（avdt ErrorCode:1）。
// 把真实的 FMQ PCM 放回线上，让对方收到音乐而不是 1 kHz 测试音。
//
constexpr bool kInjectTone = false;
constexpr int32_t kToneAmplitude = 6000000;  // 24-bit 有符号峰值约 8388607
uint64_t tone_phase;                          // 累计采样数，保持相位连续
uint32_t inject_logs;
uint32_t raw_read_logs;

void fill_tone(uint8_t* dst, uint32_t frames, uint32_t rate) {
    const double step = 2.0 * 3.141592653589793 * 1000.0 / static_cast<double>(rate);
    for (uint32_t i = 0; i < frames; ++i) {
        const int32_t value = static_cast<int32_t>(
            kToneAmplitude * sin(static_cast<double>(tone_phase + i) * step));
        uint8_t* s = dst + i * kChannels * kBytesPerSample;
        for (uint32_t c = 0; c < kChannels; ++c) {
            uint8_t* p = s + c * kBytesPerSample;
            p[0] = static_cast<uint8_t>(value & 0xff);
            p[1] = static_cast<uint8_t>((value >> 8) & 0xff);
            p[2] = static_cast<uint8_t>((value >> 16) & 0xff);
        }
    }
    tone_phase += frames;
}
// --- 诊断结束 ---

void reset() {
    pcm_fill = 0;
    previous_tick = 0;
    pacing_clock = 0;
    catchup_frames = 0;
    faulted = false;
    abr_last_eval = 0;
    abr_last_fail = 0;
    abr_clean_ticks = 0;
    abr_last_down = 0;
    packets.reset();
}

// 把一个码率应用到活编码器。由 init()、ABR tick 和 set_quality_mode() 调用。
// 在任何帧边界都安全：只有压缩帧长度变化，PCM 块大小和 MTU 不变。
//
void apply_bitrate(uint32_t kbps) {
    // 当 set_quality_mode() 在蓝牙打开 vendor 编码器之前运行时，
    // 接受这个值作为期望速率，供 init() 稍后配置。
    bool ok = vendor_ready()
            ? vendor_configure(sample_rate, kBits, kChannels, frame_samples,
                               static_cast<int>(kbps))
            : true;
    if (ok) __atomic_store_n(&active_bitrate, kbps, __ATOMIC_RELAXED);
    info("l2hc_bitrate", static_cast<int>(kbps), static_cast<int>(ladder_index));
}

// 自适应模式（0）：ACL 写路径拥塞时沿阶梯降档，长时间干净才升一档。
// 固定档位不受影响。
void abr_evaluate(uint64_t now) {
    const uint32_t mode = __atomic_load_n(&quality_mode, __ATOMIC_RELAXED);
    if (mode != 0) return;
    if (abr_last_eval == 0) {
        abr_last_eval = now;
        abr_last_fail = packets.enqueue_fail();
        return;
    }
    if (now - abr_last_eval < kAbrEvalMs * 1000) return;
    const uint32_t fails = packets.enqueue_fail();
    const uint32_t delta = fails >= abr_last_fail ? fails - abr_last_fail : 0;
    abr_last_eval = now;
    abr_last_fail = fails;
    if (delta >= kAbrDownFails) {
        abr_clean_ticks = 0;
        if (ladder_index + 1 < kLadderSize) {
            ++ladder_index;
            abr_last_down = now;
            apply_bitrate(kLadder[ladder_index]);
        }
    } else if (delta == 0) {
        if (++abr_clean_ticks >= kAbrUpTicks &&
            (now - abr_last_down) >= kAbrCooldownUs && ladder_index > 0) {
            --ladder_index;
            abr_clean_ticks = 0;
            apply_bitrate(kLadder[ladder_index]);
        }
    } else {
        abr_clean_ticks = 0;  // 少量失败：保持，既不升也不降
    }
}

void cleanup() {
    vendor_close();
    read_pcm = nullptr;
    enqueue = nullptr;
    sample_rate = 0;
    reset();
}

uint32_t codec_rate(void* codec) {
    // 从解析出的 CIE 读单热 rate 掩码，而不是固定偏移。
    // select_codec() 现在把带框的配置（[0x0c][0x00][12字节CIE]）存进
    // kOta，让栈发出合法的 SET_CONFIGURATION；这会让 CIE 偏移 2 字节，
    // 于是字面的 kOta[8] 落在 codec-id 低字节（0x4c）上，
    // 它的 0x08 位被误读为 legacy 96k 掩码 —— 结果是编码器按 96 kHz 配置，
    // 而线上配置写的是 48 kHz。对方随后在约 4.5 秒时关闭码流。
    // parse() 会扫描 0xFF 标记，对带框和裸 12 字节布局都适用。
    //
    if (!codec) return 48000;
    Info parsed;
    if (!parse(port::codec_object::field(codec, port::codec_object::kOta), &parsed))
        return 48000;
    // 只有真正的 96k 位才选 96k 编码器；48k 是默认。
    return (parsed.rate_mask & (kRate96kMask | kRate96kLegacyMask)) ? 96000 : 48000;
}

void init(const port::PeerParams* peer, void* codec, Read read, Enqueue write) {
    cleanup();
    if (!vendor_open()) return;
    sample_rate = codec_rate(codec);
    frame_samples = sample_rate >= 88200 ? 960 : 480;
    block_bytes = frame_samples * kChannels * kBytesPerSample;
    const uint16_t mtu = peer && peer->mtu >= 128 ? peer->mtu : 672;
    const uint32_t bitrate = bitrate_for_mode(__atomic_load_n(&quality_mode, __ATOMIC_RELAXED));
    if (!vendor_configure(sample_rate, static_cast<int>(kBits), static_cast<int>(kChannels),
                          static_cast<int>(frame_samples), static_cast<int>(bitrate))) {
        cleanup();
        return;
    }
    read_pcm = read;
    enqueue = write;
    packets = Packetizer(mtu, allocate, write);
    port::note_encoder_rate(sample_rate);
    // 每个会话从档位的基准速率起步；自适应沿最高档向下走，固定档原地不动。
    //
    ladder_index = 0;
    __atomic_store_n(&active_bitrate, bitrate, __ATOMIC_RELAXED);
    reset();
    info("l2hc_encoder_init", static_cast<int>(sample_rate), static_cast<int>(frame_samples));
}

uint64_t interval_ms() { return kIntervalMs; }
int effective_frame_size() { return static_cast<int>(packets.capacity()); }

void send_frames(uint64_t /*timestamp_us*/) {
    // 现在按单调墙钟做 pacing；故意忽略栈的 timestamp 参数，
    // 因为它 19 ms 的抖动会造成欠载。
    if (!vendor_ready() || !read_pcm || !enqueue || faulted) return;
    if (block_bytes == 0 || block_bytes > sizeof(pcm)) return;

    // Android 17 的 A2DP enqueue tick 并不是稳定的 10 ms：实测约 92 次/秒，
    // 每约 13 个 tick 有一个 19 ms 的空档（logcat 与 btsnoop 一致）。
    // 因此每次回调发一帧只会得到约 92 帧/秒，而 RTP 每帧推进 480 采样 ->
    // 约 44.7k 采样/秒，低于对方的 48 kHz 时钟。
    // 这 7% 的缺口每隔几秒就把耳机 jitter buffer 抽空
    // （就是听到的「每 4 秒断一下」）。
    //
    // 改成按单调墙钟 pacing：每次回调按实际经过的 10 ms slot 数发帧。
    // 栈在漏掉的 tick 上没读，FMQ 里多缓冲的 PCM 正好拿来补上。
    // 由于 AudioTrack 是实时写入，这会精确收敛到 100 帧/秒 = 48 kHz，
    // 而且绝不会给没发出的音频推进 RTP。
    //
    const uint64_t now = now_us();
    if (pacing_clock == 0) pacing_clock = now;
    uint64_t elapsed = now > pacing_clock ? now - pacing_clock : 0;
    const uint64_t slot = static_cast<uint64_t>(kIntervalMs) * 1000;
    uint32_t due = static_cast<uint32_t>(elapsed / slot);
    // 长时间停顿（AVRCP 暂停 / codec 重启）不能一口气倒出一堆陈旧帧。
    // 重新锚定到当前时刻，只发一帧新鲜帧。
    if (elapsed > 100 * 1000) {
        pacing_clock = now;
        due = 1;
    }
    if (due == 0) return;
    if (due > 4) due = 4;  // 限制单次回调的补帧量

    uint32_t emitted = 0;
    for (uint32_t i = 0; i < due; ++i) {
        if (!kInjectTone && pcm_fill < block_bytes) {
            const uint32_t want = block_bytes - pcm_fill;
            const uint32_t got = read_pcm(pcm + pcm_fill, want);
            if (got > want) {  // 绝不信任外部回调返回的计数
                faulted = true;
                return;
            }
            // 诊断：偶尔记录一次原始 FMQ 读取，证明它仍为零。
            if (raw_read_logs++ < 4)
                info("raw_fmq_read", static_cast<int>(got), static_cast<int>(want));
            pcm_fill += got;
            if (pcm_fill < block_bytes) break;  // 真的短读：保留部分数据，不推进时钟
        }

        if (kInjectTone) {
            // 用已知的 1 kHz 音调覆盖整个块，忽略空 FMQ 送来的内容。
            // 每声道 frame_samples 个采样，24-bit 立体声。
            fill_tone(pcm, frame_samples, sample_rate);
            pcm_fill = 0;
            if (inject_logs++ < 4)
                info("inject_tone", static_cast<int>(frame_samples), static_cast<int>(sample_rate));
        }

        alignas(8) uint8_t out[kMaxFrameBytes];
        const int size = vendor_encode(pcm, block_bytes, out, sizeof(out));
        pcm_fill = 0;
        if (size <= 0) {
            faulted = true;
            info("l2hc_encode_error", size, 0);
            return;
        }
        if (!packets.emit(out, static_cast<size_t>(size), block_bytes, frame_samples)) {
            faulted = true;
            info("l2hc_emit_error", size, 0);
            return;
        }
        ++emitted;
    }

    // 按实际上线的帧数推进。如果 PCM 短读让我们提前停下，
    // pacing_clock 会滞后，下次回调补上 —— RTP 时间绝不会记到未发出的音频上。
    //
    if (emitted) {
        pacing_clock += static_cast<uint64_t>(emitted) * slot;
        catchup_frames += (emitted - 1);
        // 周期性 pacing 遥测：健康流收敛后 catchup 应接近零；
        // 数值很大说明栈仍在跳 tick，补帧正在起作用。
        //
        if ((raw_read_logs & 0x3ff) == 0)
            info("pacing", static_cast<int>(emitted), static_cast<int>(catchup_frames));
        // 自适应码率只在音频真正流动时起作用。
        abr_evaluate(now);
    }
}

void set_transmit_queue_length(size_t) {}

const port::EncoderInterface kInterface{
    init, cleanup, reset, reset, interval_ms, effective_frame_size,
    send_frames, set_transmit_queue_length,
};

}  // namespace

void set_quality_mode(uint32_t mode) {
    const uint32_t safe = mode <= 4 ? mode : 0U;
    __atomic_store_n(&quality_mode, safe, __ATOMIC_RELAXED);
    // 当流正在播放时，开发者选项的改动应当无需重连就能听到。
    // 重置自适应状态并立即应用新的基准速率；下次会话 init() 也会重新应用。
    //
    ladder_index = 0;
    abr_clean_ticks = 0;
    abr_last_down = 0;
    abr_last_eval = 0;
    if (vendor_ready()) apply_bitrate(bitrate_for_mode(safe));
}

int32_t current_bitrate_bps() {
    return static_cast<int32_t>(__atomic_load_n(&active_bitrate, __ATOMIC_RELAXED)) * 1000;
}

const port::EncoderInterface* bind(const port::StackApi& stack) {
    if (!stack.allocate || !vendor_open()) {
        info("l2hc_vendor_unavailable", 0, 0);
        return nullptr;
    }
    allocate = stack.allocate;
    return &kInterface;
}

}  // namespace l2hc
