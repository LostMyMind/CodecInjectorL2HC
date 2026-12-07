// L2HC source encoder interface, in the shape of SSC's: a bind() that wraps
// the vendor encoder and returns an EncoderInterface; init/cleanup/send_frames
// accumulate PCM and enqueue packets. No stack internals are hooked here -- the
// handshake lives in its own self-contained module, installed at plugin bind.

#include "l2hc_interface.h"

#include <string.h>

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

// Bit rates in kbps. L2HC V2 on this chipset offers 320/192/144; the reference
// capture from a Huawei phone carries 0x0160 (352) as its placeholder. The
// developer modes follow the other codecs' 0=adaptive / 1=high / 2=mid / 3=low.
constexpr uint32_t kDefaultBitrate = 320;
constexpr uint32_t kBitrateHigh = 320;
constexpr uint32_t kBitrateMedium = 192;
constexpr uint32_t kBitrateLow = 144;

uint32_t bitrate_for_mode(uint32_t mode) {
    switch (mode) {
        case 1: return kBitrateHigh;
        case 2: return kBitrateMedium;
        case 3: return kBitrateLow;
        default: return kDefaultBitrate;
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
bool faulted;
uint32_t quality_mode = 0;  // atomic: written from the control thread

void reset() {
    pcm_fill = 0;
    previous_tick = 0;
    faulted = false;
    packets.reset();
}

void cleanup() {
    vendor_close();
    read_pcm = nullptr;
    enqueue = nullptr;
    sample_rate = 0;
    reset();
}

uint32_t codec_rate(void* codec) {
    // The selected configuration lives in the codec object's OTA block; byte 8
    // is the one-hot rate mask (Huawei: 0x04=48k, 0x10=96k). Mirror the stack's
    // rate so the encoder and the PCM session agree.
    if (!codec) return 48000;
    const uint8_t mask = port::codec_object::field(codec, port::codec_object::kOta)[8];
    // Only a 96k bit selects the 96k encoder. 48k is the default when the peer
    // negotiates 48k only; treating any usable bit as 96k underflows the PCM read.
    return (mask & (kRate96kMask | kRate96kLegacyMask)) ? 96000 : 48000;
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
    reset();
    info("l2hc_encoder_init", static_cast<int>(sample_rate), static_cast<int>(frame_samples));
}

uint64_t interval_ms() { return kIntervalMs; }
int effective_frame_size() { return static_cast<int>(packets.capacity()); }

void send_frames(uint64_t timestamp_us) {
    if (!vendor_ready() || !read_pcm || !enqueue || faulted) return;
    if (block_bytes == 0 || block_bytes > sizeof(pcm)) return;
    // The stack feeds at ~100 Hz; hold our own 10 ms deadline so we do not
    // produce more audio time than wall clock.
    if (previous_tick && timestamp_us + 1 < previous_tick + kIntervalMs * 1000) return;
    previous_tick = timestamp_us;

    if (pcm_fill < block_bytes) {
        const uint32_t want = block_bytes - pcm_fill;
        const uint32_t got = read_pcm(pcm + pcm_fill, want);
        if (got > want) {  // never trust a foreign callback's count
            faulted = true;
            return;
        }
        pcm_fill += got;
        if (pcm_fill < block_bytes) return;  // short read: keep the partial block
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
    }
}

void set_transmit_queue_length(size_t) {}

const port::EncoderInterface kInterface{
    init, cleanup, reset, reset, interval_ms, effective_frame_size,
    send_frames, set_transmit_queue_length,
};

}  // namespace

void set_quality_mode(uint32_t mode) {
    __atomic_store_n(&quality_mode, mode <= 3 ? mode : 0U, __ATOMIC_RELAXED);
}

int32_t current_bitrate_bps() {
    return static_cast<int32_t>(bitrate_for_mode(__atomic_load_n(&quality_mode, __ATOMIC_RELAXED)) *
                                1000);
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
