// 作者：LostMyMind
#include "l2c_sdp_forge.h"

#include <string.h>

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

bool sdp_forge_trigger() {
    // 一个进程只加一条：SDP 数据库是进程级常驻的，加第二次会多出一条同名记录，
    // 耳机的查询会拿到两条，反而不好。蓝牙进程重启后模块重新加载，自然重来。
    if (!s_ready || s_done) return false;
    s_done = true;

    uint16_t classes[1] = {kUuidHwTws};
    const uint32_t handle = s_create();
    if (!handle) {
        port::info("sdp_create_failed", 0, 0);
        return false;
    }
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
    return true;
}

}  // namespace echo
}  // namespace l2hc
