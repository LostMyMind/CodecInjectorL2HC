// 作者：LostMyMind
#include "l2hc_vendor.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>

#include "port_api.h"

namespace l2hc {
namespace {

using port::info;

#define CI_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "CodecInjector", __VA_ARGS__)

// 2026-12-15：外置优先、内置兜底。OSS so 换一次不用重新打包装机，
// 只需 root 后 cp 覆盖 /data/misc/bluetooth/ 下的 so，触发一次重连即可生效。
// 该目录是唯一经 LSP 探测模块在蓝牙进程内实测可 dlopen 的外部目录
// （目录标签 bluetooth_data_file，蓝牙域可 search；so 文件标签无关）。
// false = 回到纯内置（R1.2 行为），一键回退。
constexpr bool kExternalSoFirst = true;
// 与内置同名：push 外置 so 后 ABI 一致（同样的 5 个 AudioL2hcEnc* 符号）。
const char* const kExternalPath = "/data/misc/bluetooth/libl2hcV2.so";

using GetSize = int (*)(uint32_t*);
using Init = int (*)(void**, void*, int);
using ParamFn = int (*)(void*, void*);
using Apply = int (*)(void*, void*);

// 2026-12-15: ABI 校验开关。洁净室 so 仍在迭代，符号/尺寸可能未定，
// 默认关闭以免校验成为测试里的额外变量。true = 恢复严格校验
// （缺符号 / 尺寸异常 / Init 非 0 即 dlclose 回退）。
constexpr bool kVendorValidationOn = false;

// 2026-12-18：配置写后读回。宽松符号模式下缺符号用桩、SetParam 失败可能被吞，
// 96k + 640/960 这种组合一旦被库拒绝，编码器其实还跑在旧参数上。
// 2026-12-19 真机修正：读回校验不能"拒绝"配置——华为 so 的 GetParam 回报的
// bitrate 是内部量化后的值（如请求 960 读到 720/640），并不等于 SetParam 写入值，
// 但编码器确实已按新码率工作。旧的"读回不一致即返回 false"会让 apply_bitrate()
// 不更新 active_bitrate，界面永远停在初值 320，表现为「选任何档都锁死 320」。
// 现在改为：读回仅用于诊断（记录到 last_readback_bitrate 并打日志），
// set_param 成功即认为配置生效。若 SetParam 真的拒绝（非 0）仍返回 false。
constexpr bool kVendorConfigReadback = false;

// 最近一次 GetParam 读回的 bitrate（诊断用，0=从未读回）。
int last_readback_bitrate = 0;

// 宽松模式下缺符号时的安全桩：避免空指针调用打挂蓝牙栈。
// 桩不产出音频数据，等价于该能力静默降级（不会崩，但也不会编码出声）。
static int stub_get_size(uint32_t* out) { if (out) *out = 64u << 10; return 0; }
static int stub_init(void**, void*, int) { return 0; }
static int stub_param(void*, void*) { return 0; }
static int stub_apply(void*, void*) { return 0; }

void* lib = nullptr;
void* state = nullptr;
ParamFn get_param = nullptr;
ParamFn set_param = nullptr;
Apply apply = nullptr;
VendorParams current{};

// 本模块没有 root boot 脚本（与独立 port 不同）。把
// so 打进 APK 的 jniLibs，从已加载模块自身的目录找它，
// 再回退到华为系统路径 / 独立 port 用过的路径。
const char* const kFallbackPaths[] = {
    "/system/lib64/libl2hcV2.so",
    "/data/misc/bluetooth/libl2hcV2.so",
    "/data/adb/modules/l2hc17/system/lib64/libl2hcV2.so",
    "/data/adb/modules/l2hc/system/lib64/libl2hcV2.so",
    "/data/local/tmp/libl2hcV2.so",
};

// 对本 .so 里某个函数做 dladdr 能拿到加载器用的确切路径；
// 把末尾的 "libcodecinjector.so" 换成 "libl2hcV2.so"。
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

// source: 0 = 内置（app 自身 native lib 目录），1 = 外置（/data/misc/bluetooth），
//         2 = 旧 fallback（仅回退分支）。a 参数记 source，便于 logcat 区分来源。
// 每次尝试都打一条带完整路径的日志，明确写出 builtin / external / fallback。
static const char* source_name(int source) {
    return source == 1 ? "external" : (source == 0 ? "builtin" : "fallback");
}
void* try_open(const char* path, int source) {
    void* handle = dlopen(path, RTLD_NOW);
    if (!handle) {
        const char* error = dlerror();
        info("l2hc_vendor_dlopen", source, error && error[0] ? 1 : 0);
        CI_LOGI("l2hc vendor dlopen FAIL source=%s path=%s err=%s",
                source_name(source), path, error ? error : "?");
        return nullptr;
    }
    info("l2hc_vendor_loaded", source, 0);
    CI_LOGI("l2hc vendor dlopen OK source=%s path=%s", source_name(source), path);
    auto gs = reinterpret_cast<GetSize>(dlsym(handle, "AudioL2hcEncGetSize"));
    auto vi = reinterpret_cast<Init>(dlsym(handle, "AudioL2hcEncInit"));
    auto gp = reinterpret_cast<ParamFn>(dlsym(handle, "AudioL2hcEncGetParam"));
    auto sp = reinterpret_cast<ParamFn>(dlsym(handle, "AudioL2hcEncSetParam"));
    auto ap = reinterpret_cast<Apply>(dlsym(handle, "AudioL2hcEncApply"));
    const int missing = (gs ? 0 : 1) + (vi ? 0 : 1) + (gp ? 0 : 1) + (sp ? 0 : 1) + (ap ? 0 : 1);
    if (missing) {
        // a=缺失个数, b=校验开关(0=宽松/1=严格)。宽松模式只告警，用桩兜底继续加载。
        info("l2hc_vendor_symbols", missing, kVendorValidationOn ? 1 : 0);
        CI_LOGI("l2hc vendor symbols missing=%d strict=%d", missing, kVendorValidationOn ? 1 : 0);
        if (kVendorValidationOn) {
            dlclose(handle);
            return nullptr;
        }
        if (!gs) gs = &stub_get_size;
        if (!vi) vi = &stub_init;
        if (!gp) gp = &stub_param;
        if (!sp) sp = &stub_param;
        if (!ap) ap = &stub_apply;
    }
    uint32_t size = 0;
    if (gs(&size) != 0 || size < 1024 || size > (32u << 20)) {
        info("l2hc_vendor_size", static_cast<int>(size), kVendorValidationOn ? 1 : 0);
        CI_LOGI("l2hc vendor size bad size=%d strict=%d", static_cast<int>(size),
                kVendorValidationOn ? 1 : 0);
        if (kVendorValidationOn) {
            dlclose(handle);
            return nullptr;
        }
        size = 64u << 10;  // 宽松：给个合理默认 state 大小，继续加载
    }
    void* block = nullptr;
    if (posix_memalign(&block, 64, (static_cast<size_t>(size) + 63) & ~(size_t)63) != 0) {
        dlclose(handle);
        return nullptr;
    }
    memset(block, 0, size);
    void* handle_out = nullptr;
    if (vi(&handle_out, block, static_cast<int>(size)) != 0) {
        info("l2hc_vendor_init", kVendorValidationOn ? 1 : 0, 0);
        CI_LOGI("l2hc vendor init failed strict=%d", kVendorValidationOn ? 1 : 0);
        if (kVendorValidationOn) {
            free(block);
            dlclose(handle);
            return nullptr;
        }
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
    // 幂等：进程内只加载一次，避免 bind()/init() 两处调用重复 dlopen。
    // 换 so 走 vendor_close()（cleanup / 重连触发）后再 open 才会重新读取。
    if (lib && state && apply) return true;

    // 1) 外置优先：/data/misc/bluetooth/libl2hcV2.so
    if (kExternalSoFirst) {
        lib = try_open(kExternalPath, 1);
    }
    // 2) 内置兜底：app 自身 native lib 目录（base.apk!/lib/arm64-v8a）。
    if (!lib) {
        char sibling[512];
        if (sibling_path(sibling, sizeof(sibling))) {
            lib = try_open(sibling, 0);
        }
    }
    // 3) 仅开关关闭（回退基线）时才翻旧公共目录 / 他人模块目录；默认不进此分支。
    if (!kExternalSoFirst) {
        for (size_t i = 0; !lib && i < sizeof(kFallbackPaths) / sizeof(kFallbackPaths[0]); ++i) {
            lib = try_open(kFallbackPaths[i], 2);
        }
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
    last_readback_bitrate = 0;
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
    // 写后读回：仅用于诊断，绝不阻断配置。华为 so 的 GetParam 回报的是内部
    // 量化后的码率，与 SetParam 写入值常常不等，但编码器已按新参数工作。
    // 若读回不一致只记录实测值 + 打日志，让上层能显示「请求 vs so 内部值」。
    if (get_param) {
        VendorParams verify{};
        if (get_param(state, &verify) == 0) {
            last_readback_bitrate = static_cast<int>(verify.bitrate);
            if (kVendorConfigReadback &&
                (verify.rate != params.rate || verify.bits != params.bits ||
                 verify.channels != params.channels || verify.frame != params.frame ||
                 verify.bitrate != params.bitrate)) {
                info("l2hc_vendor_mismatch", bitrate, static_cast<int>(verify.bitrate));
                // 严格模式（默认关闭）才拒绝；基线行为是信任 set_param。
                return false;
            }
        }
    } else {
        last_readback_bitrate = 0;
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

int vendor_readback_bitrate() { return last_readback_bitrate; }

}  // namespace l2hc
