// 作者：LostMyMind
#include "l2c_sdp_forge.h"

#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "port_api.h"

namespace l2hc {
namespace echo {
namespace {

// SDP_CreateRecord() -> uint32_t
using SdpCreate = uint32_t (*)(void);
// SDP_AddServiceClassIdList(uint32_t handle, uint16_t count, const uint16_t* classes)
using SdpAddClass = uint8_t (*)(uint32_t, uint16_t, const uint16_t*);
// SDP_AddAttribute(uint32_t handle, uint16_t attr, uint8_t type, uint32_t len,
//                   const uint8_t* value)
using SdpAddAttr = uint8_t (*)(uint32_t, uint16_t, uint8_t, uint32_t, const uint8_t*);

constexpr char kSymCreate[] = "_Z16SDP_CreateRecordv";
constexpr char kSymAddClass[] = "_Z25SDP_AddServiceClassIdListjtPt";
constexpr char kSymAddAttr[] = "_Z16SDP_AddAttributejthjPh";

// SDP 数据元素类型码，出自 SDP 规范。
constexpr uint8_t kSdpTUint = 1;
constexpr uint8_t kSdpTUuid = 3;
constexpr uint8_t kSdpTText = 4;

// 属性 id。
constexpr uint16_t kAttrBrowseList = 0x0005;
constexpr uint16_t kAttrServiceName = 0x0100;
constexpr uint16_t kAttrHwVendor = 0xFFFF;   // 耳机点名要的就是这个属性

// 服务类：耳机要找的那一个。
constexpr uint16_t kUuidHwTws = 0xFE35;
constexpr uint16_t kUuidPublicBrowse = 0x1002;

SdpCreate s_create = nullptr;
SdpAddClass s_add_class = nullptr;
SdpAddAttr s_add_attr = nullptr;
bool s_ready = false;
bool s_done = false;

// 触发是并发可达的：后台重试线程与 AVDTP/L2CAP 回调都会调。
// 没有锁时会插入两条同名记录，耳机的查询会拿到两条。
pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

// 后台重试参数。SDP 数据库在蓝牙进程启动初期还没建好，
// 那之前调 SDP_CreateRecord() 会失败。
constexpr int kRetryIntervalUs = 200 * 1000;
constexpr int kRetryAttempts = 60;   // 约 12 秒

// 16 位 UUID 的线上形式（大端），SDP 里 UUID 类型的属性值就是这个字节序。
void put_uuid16(uint8_t out[2], uint16_t v) {
    out[0] = static_cast<uint8_t>(v >> 8);
    out[1] = static_cast<uint8_t>(v);
}

}  // namespace

int sdp_forge_install(const port::StackApi& stack) {
    void* create = nullptr;
    void* add_class = nullptr;
    void* add_attr = nullptr;
    port::SymbolQuery queries[] = {
        {kSymCreate, &create},
        {kSymAddClass, &add_class},
        {kSymAddAttr, &add_attr},
    };
    const size_t found = port::resolve_symbols(stack.image, stack.base, queries, 3);
    port::info("sdp_symbols", static_cast<int>(found), 3);
    if (found != 3) return static_cast<int>(found);
    s_create = reinterpret_cast<SdpCreate>(create);
    s_add_class = reinterpret_cast<SdpAddClass>(add_class);
    s_add_attr = reinterpret_cast<SdpAddAttr>(add_attr);
    s_ready = true;
    return 3;
}

// 后台重试线程：进程一启动就开始伪造，直到成功。
//
// 为什么必须提前：耳机在打开 AVDTP 之前会查手机的 SDP 数据库，找那条
// 0xFE35 记录来决定要不要通告 L2HC。原来只在耳机的第一帧 Hiecho 到来时
// 伪造 —— 那时它的查询已经做完了，于是第一次协商只能落到 AAC；之后再切
// L2HC 就是在已建立的 AVDTP 会话上重协商，对端能力块与握手状态不同步，
// 症状就是「连上了、切了 L2HC、声音异常」。
//
// 启动即伪造 + 重试，才能保证第一次协商就是 L2HC。
//
namespace {
void* forge_retry_thread(void* /*arg*/) {
    for (int attempt = 0; attempt < kRetryAttempts; ++attempt) {
        if (sdp_forge_trigger()) return nullptr;
        usleep(kRetryIntervalUs);
    }
    port::info("sdp_forge_gave_up", kRetryAttempts, 0);
    return nullptr;
}
}  // namespace

bool sdp_forge_trigger() {
    // 一个进程只加一条：SDP 数据库是进程级常驻的，加第二次会多出一条同名记录，
    // 耳机的查询会拿到两条，反而不好。蓝牙进程重启后模块重新加载，自然重来。
    //
    // s_done 只在真正插入成功后才置位：SDP 服务在蓝牙进程启动初期还没就绪，
    // 那时 CreateRecord 会失败。若失败就把 s_done 一起置上，后面就永远补不上了。
    pthread_mutex_lock(&s_lock);
    if (!s_ready || s_done) {
        pthread_mutex_unlock(&s_lock);
        return false;
    }

    uint16_t classes[1] = {kUuidHwTws};
    const uint32_t handle = s_create();
    if (!handle) {
        port::info("sdp_create_failed", 0, 0);
        pthread_mutex_unlock(&s_lock);
        return false;
    }
    s_done = true;
    if (!s_add_class(handle, 1, classes))
        port::info("sdp_class_failed", kUuidHwTws, 0);

    uint8_t browse[2];
    put_uuid16(browse, kUuidPublicBrowse);
    s_add_attr(handle, kAttrBrowseList, kSdpTUuid, 2, browse);

    static const char kName[] = "Huawei TWS";
    s_add_attr(handle, kAttrServiceName, kSdpTText,
               static_cast<uint32_t>(sizeof(kName) - 1),
               reinterpret_cast<const uint8_t*>(kName));

    // 耳机问的那个属性。它的含义没人公开；放一个非零的单字节是最不奇怪的选择。
    uint8_t vendor = 1;
    s_add_attr(handle, kAttrHwVendor, kSdpTUint, 1, &vendor);

    port::info("sdp_forged", static_cast<int>(handle), kUuidHwTws);
    pthread_mutex_unlock(&s_lock);
    return true;
}

bool sdp_forge_start_early() {
    // 立刻试一次：SDP 数据库若已经建好，这一步就完成，后面不再有等待。
    if (sdp_forge_trigger()) return true;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, forge_retry_thread, nullptr) != 0) {
        port::info("sdp_forge_thread_failed", 0, 0);
        return false;
    }
    pthread_detach(thread);
    port::info("sdp_forge_retry_started", kRetryAttempts, 0);
    return true;
}

}  // namespace echo
}  // namespace l2hc
