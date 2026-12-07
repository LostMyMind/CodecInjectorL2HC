#pragma once

// Huawei's proprietary L2HC encoder, loaded from libl2hcV2.so at runtime.
//
// The C ABI and both structure layouts below were recovered from the P60 Pro
// firmware and verified on device against the standalone L2HC port: the
// bitstream this library emits is byte-identical to what a Huawei phone sends.
// It is a system library on Huawei images; on this module it is shipped inside
// the APK and dlopen'd from the module's own native-library directory.

#include <stddef.h>
#include <stdint.h>

namespace l2hc {

// AudioL2hcEncGetParam / AudioL2hcEncSetParam argument.
struct VendorParams {
    int32_t rate;      // +0x00
    int16_t bits;      // +0x04
    int16_t channels;  // +0x06
    int16_t frame;     // +0x08 samples per frame (480 or 960; SetParam rejects 441/882)
    int16_t bitrate;   // +0x0a kbps
    int16_t reserved[2];
};
static_assert(sizeof(VendorParams) == 16, "vendor params ABI");

// AudioL2hcEncApply argument. Both pointers must be 8-byte aligned: the
// encoder returns -31 when (in & 7) != 0.
struct VendorIo {
    void* in;          // +0x00 packed 24-bit interleaved PCM
    int in_bytes;      // +0x08 must equal frame * channels * (bits / 8)
    int pad0;          // +0x0c
    void* out;         // +0x10 bitstream buffer (8-byte aligned)
    int out_bytes;     // +0x18 written back by the encoder
    uint8_t tail[56];  // +0x1c, struct pads to 8-byte alignment (88 total)
};
static_assert(offsetof(VendorIo, in) == 0x00, "vendor io ABI");
static_assert(offsetof(VendorIo, in_bytes) == 0x08, "vendor io ABI");
static_assert(offsetof(VendorIo, out) == 0x10, "vendor io ABI");
static_assert(offsetof(VendorIo, out_bytes) == 0x18, "vendor io ABI");
static_assert(sizeof(VendorIo) == 88, "vendor io ABI");

// Resolves the library and its five entry points, allocates a 64-byte aligned
// state block and reads the default parameters. Safe to call repeatedly.
// Returns true when ready to encode.
bool vendor_open();
// Releases the encoder state and the dlopen reference.
void vendor_close();
// Applies rate/bits/channels/frame/bitrate while preserving every other
// default. Returns false when the library rejected the parameters.
bool vendor_configure(uint32_t rate, int bits, int channels, int frame, int bitrate);
// Encodes one PCM block. Both buffers must be 8-byte aligned. Returns the
// encoded byte count (>0), or a negative library error / capacity overflow.
int vendor_encode(const uint8_t* pcm, uint32_t bytes, uint8_t* out, uint32_t capacity);
bool vendor_ready();

}  // namespace l2hc
