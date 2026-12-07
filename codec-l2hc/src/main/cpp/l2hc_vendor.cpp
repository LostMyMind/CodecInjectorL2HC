#include "l2hc_vendor.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#include "port_api.h"

namespace l2hc {
namespace {

using port::info;

using GetSize = int (*)(uint32_t*);
using Init = int (*)(void**, void*, int);
using ParamFn = int (*)(void*, void*);
using Apply = int (*)(void*, void*);

void* lib = nullptr;
void* state = nullptr;
ParamFn get_param = nullptr;
ParamFn set_param = nullptr;
Apply apply = nullptr;
VendorParams current{};

// The module has no root boot script (unlike the standalone port). Ship the
// so in the APK's jniLibs and find it from the loaded module's own directory,
// then fall back to the system paths Huawei uses / the standalone port used.
const char* const kFallbackPaths[] = {
    "/system/lib64/libl2hcV2.so",
    "/data/misc/bluetooth/libl2hcV2.so",
    "/data/adb/modules/l2hc17/system/lib64/libl2hcV2.so",
    "/data/adb/modules/l2hc/system/lib64/libl2hcV2.so",
    "/data/local/tmp/libl2hcV2.so",
};

// dladdr on a function in this .so gives the exact path the loader used;
// replace the trailing "libcodecinjector.so" with "libl2hcV2.so".
bool sibling_path(char* out, size_t capacity) {
    Dl_info info_entry{};
    if (!dladdr(reinterpret_cast<void*>(&vendor_open), &info_entry) || !info_entry.dli_fname)
        return false;
    const char* slash = strrchr(info_entry.dli_fname, '/');
    if (!slash) return false;
    const size_t dir = static_cast<size_t>(slash - info_entry.dli_fname) + 1;
    static const char kName[] = "libl2hcV2.so";
    if (dir + sizeof(kName) > capacity) return false;
    memcpy(out, info_entry.dli_fname, dir);
    memcpy(out + dir, kName, sizeof(kName));
    return true;
}

void* try_open(const char* path) {
    void* handle = dlopen(path, RTLD_NOW);
    if (!handle) {
        const char* error = dlerror();
        info("l2hc_vendor_dlopen", 0, error && error[0] ? 1 : 0);
        return nullptr;
    }
    auto gs = reinterpret_cast<GetSize>(dlsym(handle, "AudioL2hcEncGetSize"));
    auto vi = reinterpret_cast<Init>(dlsym(handle, "AudioL2hcEncInit"));
    auto gp = reinterpret_cast<ParamFn>(dlsym(handle, "AudioL2hcEncGetParam"));
    auto sp = reinterpret_cast<ParamFn>(dlsym(handle, "AudioL2hcEncSetParam"));
    auto ap = reinterpret_cast<Apply>(dlsym(handle, "AudioL2hcEncApply"));
    if (!gs || !vi || !gp || !sp || !ap) {
        info("l2hc_vendor_symbols", 0, 0);
        dlclose(handle);
        return nullptr;
    }
    uint32_t size = 0;
    if (gs(&size) != 0 || size < 1024 || size > (32u << 20)) {
        info("l2hc_vendor_size", static_cast<int>(size), 0);
        dlclose(handle);
        return nullptr;
    }
    void* block = nullptr;
    if (posix_memalign(&block, 64, (static_cast<size_t>(size) + 63) & ~(size_t)63) != 0) {
        dlclose(handle);
        return nullptr;
    }
    memset(block, 0, size);
    void* handle_out = nullptr;
    if (vi(&handle_out, block, static_cast<int>(size)) != 0) {
        info("l2hc_vendor_init", 0, 0);
        free(block);
        dlclose(handle);
        return nullptr;
    }
    state = block;
    get_param = gp;
    set_param = sp;
    apply = ap;
    if (gp(state, &current) != 0) memset(&current, 0, sizeof(current));
    info("l2hc_vendor_open", static_cast<int>(size), 0);
    return handle;
}

}  // namespace

bool vendor_open() {
    if (lib && state && apply) return true;
    char sibling[512];
    if (sibling_path(sibling, sizeof(sibling))) {
        lib = try_open(sibling);
    }
    for (size_t i = 0; !lib && i < sizeof(kFallbackPaths) / sizeof(kFallbackPaths[0]); ++i) {
        lib = try_open(kFallbackPaths[i]);
    }
    if (!lib) info("l2hc_vendor_unavailable", 0, 0);
    return lib != nullptr;
}

void vendor_close() {
    if (state) free(state);
    if (lib) dlclose(lib);
    lib = nullptr;
    state = nullptr;
    get_param = nullptr;
    set_param = nullptr;
    apply = nullptr;
    memset(&current, 0, sizeof(current));
}

bool vendor_configure(uint32_t rate, int bits, int channels, int frame, int bitrate) {
    if (!state || !apply) return false;
    VendorParams params;
    if (!get_param || get_param(state, &params) != 0) params = current;
    params.rate = static_cast<int32_t>(rate);
    params.bits = static_cast<int16_t>(bits);
    params.channels = static_cast<int16_t>(channels);
    params.frame = static_cast<int16_t>(frame);
    params.bitrate = static_cast<int16_t>(bitrate);
    if (!set_param || set_param(state, &params) != 0) {
        info("l2hc_vendor_reject", bitrate, frame);
        return false;
    }
    current = params;
    info("l2hc_vendor_config", static_cast<int>(rate), bitrate);
    return true;
}

int vendor_encode(const uint8_t* pcm, uint32_t bytes, uint8_t* out, uint32_t capacity) {
    if (!apply || !state) return -1;
    if ((reinterpret_cast<uintptr_t>(pcm) & 7) != 0 ||
        (reinterpret_cast<uintptr_t>(out) & 7) != 0)
        return -31;
    VendorIo io{};
    io.in = const_cast<uint8_t*>(pcm);
    io.in_bytes = static_cast<int>(bytes);
    io.out = out;
    const int rc = apply(state, &io);
    if (rc != 0) return rc;
    if (io.out_bytes <= 0 || static_cast<uint32_t>(io.out_bytes) > capacity) return -1;
    return io.out_bytes;
}

bool vendor_ready() { return state && apply; }

}  // namespace l2hc
