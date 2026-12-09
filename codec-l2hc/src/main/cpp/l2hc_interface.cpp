// L2HC source encoder interface, in the shape of SSC's: a bind() that wraps
// the vendor encoder and returns an EncoderInterface; init/cleanup/send_frames
// accumulate PCM and enqueue packets. No stack internals are hooked here -- the
// handshake lives in its own self-contained module, installed at plugin bind.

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

// Bit rates in kbps. Ladder high -> low, mirroring the vendor reference port
// that ran THIS earbud (0x4C37, peer bitrate mask 0x058) at 640 kbps stable for
// ~12 min with zero tx failures. The old "640 ABORTs after 32 frames" note was
// from before the framing/96k fixes; the 0x0160 on-wire CIE is a *capability*
// declaration, not a lock on the actual rate, so the encoder rate can move
// inside the ladder without renegotiating AVDTP.
// Developer modes: 0 = adaptive (walk the ladder down on ACL congestion,
// recover after a long clean window), 1/2/3 = fixed high/medium/low.
constexpr uint32_t kBitrateHigh = 640;
constexpr uint32_t kBitrateMedium = 320;
constexpr uint32_t kBitrateLow = 192;
constexpr uint32_t kLadder[] = {kBitrateHigh, kBitrateMedium, kBitrateLow};
constexpr uint32_t kLadderSize = sizeof(kLadder) / sizeof(kLadder[0]);

// Adaptive (mode 0) tuning. The source writes one 10 ms frame per slot; a
// failed AVDT_WriteReq means the ACL write path is congested. Step down quickly
// on sustained failures, recover one rung only after a long clean stretch.
constexpr uint32_t kAbrEvalMs = 1000;      // evaluate the failure delta once a second
constexpr uint32_t kAbrDownFails = 3;      // >=3 failed writes in a window => step down
constexpr uint32_t kAbrUpTicks = 30;       // 30 s with zero failures before a step up
constexpr uint64_t kAbrCooldownUs = 60ULL * 1000 * 1000;  // 60 s after a down step

uint32_t bitrate_for_mode(uint32_t mode) {
    switch (mode) {
        case 1: return kBitrateHigh;
        case 2: return kBitrateMedium;
        case 3: return kBitrateLow;
        case 0:
        default: return kLadder[0];  // adaptive starts at the top rung
    }
}

// One 10 ms PCM block, packed 24-bit stereo. At 96 kHz that is 960*2*3 = 5760
// bytes. kMaxFrameBytes bounds the *compressed* frame, not the raw PCM, so the
// staging buffer is sized separately with headroom.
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
uint64_t pacing_clock;      // monotonic send clock, independent of stack tick jitter
uint32_t catchup_frames;    // diagnostic: frames emitted in catch-up ticks
bool faulted;
uint32_t quality_mode = 0;  // atomic: written from the control thread
// Adaptive bitrate state (mode 0 only). active_bitrate is what the encoder is
// actually running at and what current_bitrate_bps() reports.
uint32_t active_bitrate = kBitrateHigh;  // atomic
uint32_t ladder_index = 0;              // index into kLadder
uint32_t abr_last_fail;                 // enqueue_fail() snapshot at last evaluation
uint64_t abr_last_eval;                 // monotonic time of last evaluation
uint32_t abr_clean_ticks;               // consecutive 1 s windows with no write failure
uint64_t abr_last_down;                 // time of the last downward step

uint64_t now_us() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000ULL;
}

// --- DIAGNOSTIC: inject a known nonzero PCM tone to localize the silence ---
// The diagnostic served its purpose: field logs confirm the software session,
// encoder, packetizer and AVDT write path all run (raw_fmq_read got==want==2880,
// write_req a=1 b=0). The earbud then ABORTs the stream (avdt ErrorCode:1) after
// ~32 frames of synthetic tone. Put the REAL FMQ PCM back on the wire so the
// sink receives music instead of a 1 kHz test signal.
constexpr bool kInjectTone = false;
constexpr int32_t kToneAmplitude = 6000000;  // 24-bit signed peak ~8388607
uint64_t tone_phase;                          // cumulative samples, keeps phase continuous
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
// --- end diagnostic ---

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

// Applies a bitrate to the live encoder. Called from init(), from the ABR
// tick, and from set_quality_mode(). Safe at any frame boundary: only the
// compressed frame length changes; PCM block size and MTU stay fixed.
void apply_bitrate(uint32_t kbps) {
    // When set_quality_mode() runs before Bluetooth opens the vendor encoder,
    // accept the value as the desired rate so init() can configure it later.
    bool ok = vendor_ready()
            ? vendor_configure(sample_rate, kBits, kChannels, frame_samples,
                               static_cast<int>(kbps))
            : true;
    if (ok) __atomic_store_n(&active_bitrate, kbps, __ATOMIC_RELAXED);
    info("l2hc_bitrate", static_cast<int>(kbps), static_cast<int>(ladder_index));
}

// Adaptive mode (0): walk down the ladder when the ACL write path congests,
// recover one rung only after a long clean stretch. Fixed modes are untouched.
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
        abr_clean_ticks = 0;  // a few failures: hold, neither up nor down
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
    // Read the one-hot rate mask from the parsed CIE, not from a fixed offset.
    // select_codec() now stores the framed config ([0x0c][0x00][12-byte CIE]) in
    // kOta so the stack emits a valid SET_CONFIGURATION; that shifts the CIE by
    // two bytes, so a literal kOta[8] lands on the codec-id low byte (0x4c),
    // whose 0x08 bit was misread as the legacy 96k mask -- configuring the
    // encoder at 96 kHz while the on-wire config says 48 kHz. The sink then
    // closes the stream ~4.5 s in. parse() scans for the 0xFF marker and works
    // for both the framed and the bare 12-byte layout.
    if (!codec) return 48000;
    Info parsed;
    if (!parse(port::codec_object::field(codec, port::codec_object::kOta), &parsed))
        return 48000;
    // Only a real 96k bit selects the 96k encoder; 48k is the default.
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
    // Start each session at the mode's base rate; adaptive walks down from the
    // top rung, fixed modes stay put.
    ladder_index = 0;
    __atomic_store_n(&active_bitrate, bitrate, __ATOMIC_RELAXED);
    reset();
    info("l2hc_encoder_init", static_cast<int>(sample_rate), static_cast<int>(frame_samples));
}

uint64_t interval_ms() { return kIntervalMs; }
int effective_frame_size() { return static_cast<int>(packets.capacity()); }

void send_frames(uint64_t /*timestamp_us*/) {
    // Pacing now uses a monotonic wall clock; the stack's timestamp argument
    // is intentionally ignored because its 19 ms jitter caused the underruns.
    if (!vendor_ready() || !read_pcm || !enqueue || faulted) return;
    if (block_bytes == 0 || block_bytes > sizeof(pcm)) return;

    // The Android 17 A2DP enqueue tick is NOT a stable 10 ms: measured on-device
    // it runs at ~92/s with one 19 ms gap every ~13 ticks (logcat and btsnoop
    // agree). Driving one frame per callback therefore produced ~92 frames/s,
    // while RTP advanced 480 samples per frame -> ~44.7k samples/s against the
    // sink's 48 kHz clock. That 7% deficit drains the earbud jitter buffer
    // every few seconds (the audible "cut out every 4 s").
    //
    // Pace off a monotonic wall clock instead: on each callback emit as many
    // frames as actually elapsed 10 ms slots. The stack skipped a read on the
    // missed tick, so the FMQ has the extra PCM buffered -- read it and catch
    // up. Since AudioTrack writes in real time, this converges to exactly
    // 100 frames/s = 48 kHz without ever advancing RTP on un-emitted frames.
    const uint64_t now = now_us();
    if (pacing_clock == 0) pacing_clock = now;
    uint64_t elapsed = now > pacing_clock ? now - pacing_clock : 0;
    const uint64_t slot = static_cast<uint64_t>(kIntervalMs) * 1000;
    uint32_t due = static_cast<uint32_t>(elapsed / slot);
    // A long stall (AVRCP pause / codec restart) must not dump a burst of
    // stale frames. Re-anchor to now and emit a single fresh frame instead.
    if (elapsed > 100 * 1000) {
        pacing_clock = now;
        due = 1;
    }
    if (due == 0) return;
    if (due > 4) due = 4;  // bound catch-up work in one callback

    uint32_t emitted = 0;
    for (uint32_t i = 0; i < due; ++i) {
        if (!kInjectTone && pcm_fill < block_bytes) {
            const uint32_t want = block_bytes - pcm_fill;
            const uint32_t got = read_pcm(pcm + pcm_fill, want);
            if (got > want) {  // never trust a foreign callback's count
                faulted = true;
                return;
            }
            // DIAGNOSTIC: log the raw FMQ read once in a while to prove it is still zero.
            if (raw_read_logs++ < 4)
                info("raw_fmq_read", static_cast<int>(got), static_cast<int>(want));
            pcm_fill += got;
            if (pcm_fill < block_bytes) break;  // genuinely short: keep partial, no clock advance
        }

        if (kInjectTone) {
            // Override the whole block with a known 1 kHz tone, ignoring whatever
            // the empty FMQ delivered. frame_samples per channel, 24-bit stereo.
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

    // Advance by what we actually put on the wire. If a PCM short read stopped
    // us early, pacing_clock lags and the next callback catches up -- RTP time
    // is never credited for audio that was not emitted.
    if (emitted) {
        pacing_clock += static_cast<uint64_t>(emitted) * slot;
        catchup_frames += (emitted - 1);
        // Periodic pacing telemetry: a healthy stream keeps catchup near zero
        // after it has converged; a big number means the stack is still
        // skipping ticks and catch-up is doing its job.
        if ((raw_read_logs & 0x3ff) == 0)
            info("pacing", static_cast<int>(emitted), static_cast<int>(catchup_frames));
        // Adaptive bitrate only reacts while audio is actually flowing.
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
    const uint32_t safe = mode <= 3 ? mode : 0U;
    __atomic_store_n(&quality_mode, safe, __ATOMIC_RELAXED);
    // A developer-options change should be audible without a reconnect when a
    // stream is already live. Reset the adaptive state and apply the new base
    // rate immediately; init() re-applies it on the next session as well.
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
