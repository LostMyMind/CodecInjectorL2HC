// Bluetooth stack adapter: resolves the stack by symbol name when libbluetooth_jni.so loads, adds
// the registered vendor codecs to A2DP codec initialization and vendor dispatch, and restarts the
// audio HAL software session when a codec's PCM rate changes.

#include "port_api.h"

#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "elf_symbols.h"
#include "registration.h"
#include "vendor_dispatch.h"

namespace port {
namespace {
using Hook = int (*)(void*, void*, void**);
using Unhook = int (*)(void*);
using Init = bool (*)(void*);
using Supports = bool (*)(int32_t);
using Construct = void (*)(void*, int32_t, bool);
using BaseConstruct = void (*)(void*, int32_t, uint64_t, const void*, int32_t);
using BaseDestroy = void (*)(void*);
using SizedDelete = void (*)(void*, size_t);
using IsSupported = bool (*)(void*, int32_t);
using CodecInfo = bool (*)(int32_t, void*, uint8_t*, void*);
// A2dpCodecConfigExt::setCodecConfig(const uint8_t* peer, bool is_cap, uint8_t* result)
using SetCodecConfig = bool (*)(void*, const uint8_t*, bool, uint8_t*);
constexpr char kImage[] = "/apex/com.android.bt/lib64/libbluetooth_jni.so";
Hook hook;
Unhook unhook;
void* init_backup;
void* supports_backup;
void* construct_backup;
void* vendor_index_backup;
void* vendor_valid_backup;
void* vendor_init_backup;
void* vendor_encoder_backup;
void* generic_encoder_backup;
void* codec_info_hidl_backup;
void* codec_info_aidl_backup;
void* set_codec_config_backup;
void* start_req_backup;
void* scb_by_hdl_backup;
void* write_req_backup;
void* header_backup;
void* timestamp_backup;
BaseConstruct base_construct;
BaseDestroy base_destroy;
SizedDelete sized_delete;
IsSupported is_supported;
unsigned int supports_logs;
unsigned int factory_answer_logs;
unsigned int vendor_logs;
unsigned int start_fix_logs;
unsigned int write_req_logs;
unsigned long write_req_calls;   // total AVDT_WriteReqOpt invocations
unsigned long write_req_ok;      // invocations returning 0
unsigned long write_req_bad;     // invocations returning non-zero
bool l2hc_encoder_active;
DolbyHalStage stage;

bool logs_left(unsigned int* counter) {
    return __atomic_fetch_add(counter, 1U, __ATOMIC_RELAXED) < 32U;
}

bool original_init(void* codecs) { return reinterpret_cast<Init>(init_backup)(codecs); }
bool original_supports(int32_t index) {
    bool result = reinterpret_cast<Supports>(supports_backup)(index);
    if (codec_for_index(index) && logs_left(&supports_logs)) info("provider_supports", result, index);
    return result;
}
void original_construct(void* object, int32_t index, bool source) {
    reinterpret_cast<Construct>(construct_backup)(object, index, source);
}
void construct_base(void* object, const CodecPlugin& codec) {
    // libc++ short string holding the codec name.
    struct ShortString { uint8_t bytes[24]; } name{};
    const size_t length = strnlen(codec.name, sizeof(name.bytes) - 2);
    name.bytes[0] = static_cast<uint8_t>(length * 2);
    memcpy(name.bytes + 1, codec.name, length);
    memset(object, 0, kCodecObjectSize);
    base_construct(object, codec.index, codec.codec_id, &name, codec.priority);
    info("codec_constructed", codec.index, 0);
}
void destroy_base(void* object) { base_destroy(object); }
void free_object(void* object, size_t size) { sized_delete(object, size); }

// Audio HAL software session restart on a PCM rate change. When the stack reconfigures the active
// stream it does not end the HAL session: setup_codec only sends the new PCM config as an update,
// which this audio HAL drops for A2DP software sessions ("ReportAudioConfigChanged invalid
// non-a2dpConfig type"), so the reopened output keeps the old rate (96 kHz PCM into a 48 kHz encoder
// sounds an octave low, the reverse plays fast). A session started afresh carries the right config,
// so after setup_codec the session is ended and started again when the rate changed.
using SessionCall = void (*)();
using SetupCodec = bool (*)(const void*);
void* setup_codec_backup;
void* start_session_backup;
void* end_session_backup;
uint32_t encoder_rate;       // rate reported by the last codec encoder init
bool encoder_rate_pending;   // that init precedes the next setup_codec
uint32_t configured_rate;    // rate of the last setup_codec, 0 when not a registered codec
uint32_t session_rate;       // rate the running HAL session was started with, 0 when unknown
bool session_started;

void observe_start_session() {
    reinterpret_cast<SessionCall>(start_session_backup)();
    session_started = true;
    session_rate = configured_rate;
}
void observe_end_session() {
    reinterpret_cast<SessionCall>(end_session_backup)();
    session_started = false;
    session_rate = 0;
}
bool observe_setup_codec(const void* config) {
    bool result = reinterpret_cast<SetupCodec>(setup_codec_backup)(config);
    const bool new_registered_codec = encoder_rate_pending;
    configured_rate = encoder_rate_pending ? encoder_rate : 0;
    encoder_rate_pending = false;
    // Rebuild the HAL session when a registered (software) codec becomes the
    // active config. Two cases matter:
    //   (1) PCM rate changed (legacy: 96k <-> 48k into a fixed-rate encoder);
    //   (2) codec identity changed at the SAME rate — e.g. AAC 48k/16 -> L2HC
    //       48k/24. The stack's btif reconfig path logs "Ignore calling
    //       startSession(), just update codec to audio HAL", so the HAL keeps
    //       the old offload stream and its parser rejects the new vendor
    //       config. A fresh software session is what lets SSC start clean on a
    //       fresh connection; forcing the same end/start here closes that gap.
    // Gate on `new_registered_codec` (encoder init precedes setup_codec only
    // for our codecs) so AAC/LDAC sessions are never touched.
    if (session_started && configured_rate &&
        (new_registered_codec || session_rate != configured_rate)) {
        info("session_restart", static_cast<int>(session_rate), static_cast<int>(configured_rate));
        observe_end_session();
        observe_start_session();
    }
    return result;
}

int32_t system_index(const uint8_t* codec) {
    return reinterpret_cast<int32_t (*)(const uint8_t*)>(vendor_index_backup)(codec);
}
bool system_valid(const uint8_t* codec) {
    return reinterpret_cast<bool (*)(const uint8_t*)>(vendor_valid_backup)(codec);
}
bool system_init_capability(int32_t index, void* capability) {
    return reinterpret_cast<bool (*)(int32_t, void*)>(vendor_init_backup)(index, capability);
}
const EncoderInterface* system_encoder(const uint8_t* codec) {
    return reinterpret_cast<const EncoderInterface* (*)(const uint8_t*)>(vendor_encoder_backup)(codec);
}
bool system_header(const uint8_t* codec, BtHdr* packet, uint16_t frames) {
    return reinterpret_cast<bool (*)(const uint8_t*, BtHdr*, uint16_t)>(header_backup)(codec, packet, frames);
}
bool system_timestamp(const uint8_t* codec, const uint8_t* data, uint32_t* timestamp) {
    return reinterpret_cast<bool (*)(const uint8_t*, const uint8_t*, uint32_t*)>(timestamp_backup)(codec, data, timestamp);
}
VendorDispatch dispatch({system_index, system_valid, system_init_capability,
                         system_encoder, system_header, system_timestamp});
int32_t route_index(const uint8_t* codec) {
    int32_t result = dispatch.source_index(codec);
    if (codec_for_info(codec) && logs_left(&vendor_logs)) info("vendor_source_index", result, 0);
    return result;
}
bool route_valid(const uint8_t* codec) {
    bool result = dispatch.source_valid(codec);
    if (codec_for_info(codec) && logs_left(&vendor_logs)) info("vendor_valid", result, codec[9]);
    return result;
}
bool route_init_capability(int32_t index, void* capability) {
    bool result = dispatch.init_capability(index, capability);
    if (codec_for_index(index) && logs_left(&vendor_logs)) info("vendor_sep_capability", result, index);
    return result;
}
const EncoderInterface* route_encoder(const uint8_t* codec) {
    const EncoderInterface* result = dispatch.encoder(codec);
    if (codec_for_info(codec) && logs_left(&vendor_logs)) info("vendor_encoder_interface", result != nullptr, 0);
    return result;
}
// btif_a2dp_source_setup_codec() asks the GENERIC dispatcher for the software
// encoder. The vendor-dispatch hook above only serves the stack-side provider;
// without this route our codec has no software session and the audio HAL refuses
// the A2DP output device. For every other codec we call the original dispatcher.
const EncoderInterface* route_generic_encoder(const uint8_t* codec) {
    const CodecPlugin* plugin = codec_for_info(codec);
    __atomic_store_n(&l2hc_encoder_active, plugin != nullptr, __ATOMIC_RELAXED);
    if (plugin) {
        const EncoderInterface* result = plugin->encoder();
        if (logs_left(&vendor_logs)) info("generic_encoder", result != nullptr, plugin->index);
        return result;
    }
    using GenericEncoder = const EncoderInterface* (*)(const uint8_t*);
    return reinterpret_cast<GenericEncoder>(generic_encoder_backup)(codec);
}
// A freshly registered codec has no SCB handle cached in bta_av's control block,
// so bta_av_do_start() calls AVDT_StartReq(handle=0) and gets ERR_BAD_STATE (3).
// Retry with a live streaming SCB, but only while an L2HC software session is
// active: AAC/LDAC and the other codecs keep their original start behaviour.
using StartReq = unsigned int (*)(uint8_t*, uint8_t);
using ScbByHdl = void* (*)(uint16_t);
unsigned int route_start_req(uint8_t* handles, uint8_t count) {
    auto original = reinterpret_cast<StartReq>(start_req_backup);
    unsigned int result = original(handles, count);
    if (result == 0 || !scb_by_hdl_backup ||
        !__atomic_load_n(&l2hc_encoder_active, __ATOMIC_RELAXED)) {
        return result;
    }
    if (logs_left(&start_fix_logs)) {
        info("start_req_fail", static_cast<int>(result),
             handles && count ? static_cast<int>(handles[0]) : -1);
    }
    auto scb = reinterpret_cast<ScbByHdl>(scb_by_hdl_backup);
    for (unsigned int h = 1; h <= 96; ++h) {
        void* p = scb(static_cast<uint16_t>(h));
        if (!p) continue;
        uint8_t state = *reinterpret_cast<const uint8_t*>(
            static_cast<const uint8_t*>(p) + 0x1fe);
        if (state == 0) continue;
        uint8_t retry = static_cast<uint8_t>(h);
        unsigned int again = original(&retry, 1);
        if (logs_left(&start_fix_logs)) info("start_retry", static_cast<int>(h), static_cast<int>(again));
        if (again == 0) {
            // bta_av_do_start() passes &p_scb->field_8e4 as 'handles' to
            // AVDT_StartReq(), and bta_av_data_path() reads that SAME field
            // (ldrb w0,[x27,#0x8e4]) for every AVDT_WriteReqOpt() call. The fresh
            // registration path leaves it at 0, so START had to be retried and
            // every later WRITE used handle=0 -> BAD_STATE(3), filling the TX
            // queue. Writing the working handle back repairs both places at once.
            if (handles && count) {
                handles[0] = retry;
                if (logs_left(&start_fix_logs))
                    info("handle_writeback", static_cast<int>(retry), static_cast<int>(count));
            }
            return again;
        }
    }
    return result;
}
bool route_header(const uint8_t* codec, BtHdr* packet, uint16_t frames) {
    return dispatch.build_header(codec, packet, frames);
}
bool route_timestamp(const uint8_t* codec, const uint8_t* data, uint32_t* timestamp) {
    return dispatch.packet_timestamp(codec, data, timestamp);
}

bool observe_init(void* codecs) {
    info("codec_init_begin", 0, 0);
    bool result = initialize_registration(codecs);
    info("codec_init_end", result, 0);
    if (result) {
        for (size_t i = 0; i < codec_count(); ++i) {
            info("codec_enabled", is_supported(codecs, codec_at(i)->index), codec_at(i)->index);
        }
    }
    return result;
}
bool observe_supports(int32_t index) {
    bool result = registration_supports(index);
    if (codec_for_index(index) && logs_left(&factory_answer_logs)) info("factory_answer", result, index);
    return result;
}
void observe_construct(void* object, int32_t index, bool source) {
    registration_construct(object, index, source);
}

struct Image {
    bool found;
    uintptr_t base;
};
int find_image(dl_phdr_info* entry, size_t, void* context) {
    if (!entry->dlpi_name || strcmp(entry->dlpi_name, kImage) != 0) return 0;
    auto* image = static_cast<Image*>(context);
    image->found = true;
    image->base = entry->dlpi_addr;
    return 1;
}
bool target_process() {
    char cmdline[64]{};
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t count = read(fd, cmdline, sizeof(cmdline) - 1);
    close(fd);
    return count > 0 && strcmp(cmdline, "com.android.bluetooth") == 0;
}

// Optional: without these symbols the codecs still work, only a rate change needs a reconnect.
void install_session_restart(uintptr_t base) {
    void* setup_target = nullptr;
    void* start_target = nullptr;
    void* end_target = nullptr;
    // Modern Xiaomi/QTI ROMs run the AIDL A2DP audio transport, whose session
    // lives in bluetooth::audio::aidl::a2dp — *not* the generic
    // bluetooth::audio::a2dp layer. Hooking only the generic trio left the
    // restart hook installed but never invoked (no `session_restart` trigger
    // in the field logs, while the reconfig "Ignore calling startSession"
    // path tore the A2DP port down). Prefer the AIDL trio, fall back to the
    // generic one so older transports keep working. Signatures are identical
    // (setup_codec(const ahal_codec_configuration&), start/end_session()).
    struct Trio {
        const char* setup;
        const char* start;
        const char* end;
        int id;
    };
    const Trio trios[] = {
        {"_ZN9bluetooth5audio4aidl4a2dp11setup_codecERKNS0_4a2dp24ahal_codec_configurationE",
         "_ZN9bluetooth5audio4aidl4a2dp13start_sessionEv",
         "_ZN9bluetooth5audio4aidl4a2dp11end_sessionEv", 2},
        {"_ZN9bluetooth5audio4a2dp11setup_codecERKNS1_24ahal_codec_configurationE",
         "_ZN9bluetooth5audio4a2dp13start_sessionEv",
         "_ZN9bluetooth5audio4a2dp11end_sessionEv", 1},
    };
    bool resolved = false;
    int layer = 0;
    for (const Trio& trio : trios) {
        void* s = nullptr;
        void* st = nullptr;
        void* e = nullptr;
        SymbolQuery qs[] = {{trio.setup, &s}, {trio.start, &st}, {trio.end, &e}};
        if (resolve_symbols(kImage, base, qs, 3) == 3) {
            setup_target = s;
            start_target = st;
            end_target = e;
            layer = trio.id;
            resolved = true;
            break;
        }
    }
    if (!resolved) {
        info("session_restart_unavailable", 0, 0);
        return;
    }
    void* targets[] = {start_target, end_target, setup_target};
    void* replacements[] = {reinterpret_cast<void*>(&observe_start_session),
                            reinterpret_cast<void*>(&observe_end_session),
                            reinterpret_cast<void*>(&observe_setup_codec)};
    void** backups[] = {&start_session_backup, &end_session_backup, &setup_codec_backup};
    constexpr size_t count = 3;
    for (size_t i = 0; i < count; ++i) {
        if (hook(targets[i], replacements[i], backups[i]) != 0 || !*backups[i]) {
            for (size_t j = 0; j < i; ++j) unhook(targets[j]);
            info("session_restart_hook_failed", static_cast<int>(i), 0);
            return;
        }
    }
    info("session_restart_installed", 3, layer);
}

// provider::codec_info(index, CodecId*, uint8_t* caps, btav_a2dp_codec_config_t* cfg)
// is how the stack asks a codec slot for its on-wire identity. CodecInjector
// registers its codecs through the A2dpCodecConfig base class instead of the
// provider-backed Ext class, so the stock Ext constructor never fills these
// three answers for our slot. The legacy port's h_codec_info() proved that
// leaving cfg empty makes setup_codec() see sample_rate/bits/channel = NONE and
// refuse to open a software session; and that the caps block the stack later
// reuses for SET_CONFIGURATION must carry a *valid chosen config* (rate 0x14 /
// bitrate 0x0F70), not the capability placeholder. Fill both here.
bool route_codec_info(int32_t index, void* codec_id, uint8_t* caps, void* cfg,
                      void* backup) {
    const auto original = reinterpret_cast<CodecInfo>(backup);
    const bool stock = original ? original(index, codec_id, caps, cfg) : false;
    const CodecPlugin* plugin = codec_for_index(index);
    if (!plugin) return stock;

    if (codec_id) {
        const uint64_t id = plugin->codec_id;
        memcpy(codec_id, &id, sizeof(id));
    }
    // The capability buffer is 45 bytes on the caller's stack. init_capability
    // writes the full [0C][00][12-byte CIE] block, and we zero the rest.
    if (caps) {
        memset(caps, 0, kCodecInfoSize);
        plugin->init_capability(caps);
    }
    if (cfg) {
        // btav_a2dp_codec_config_t: 4-byte enums at +8 / +12 / +16.
        // 0x08 = 96 kHz, 0x02 = 24 bit, 0x02 = stereo (L2HC / SSC are 24-bit).
        uint8_t* c = static_cast<uint8_t*>(cfg);
        const uint32_t rate = 0x08, bits = 0x02, channels = 0x02;
        memcpy(c + 8, &rate, sizeof(rate));
        memcpy(c + 12, &bits, sizeof(bits));
        memcpy(c + 16, &channels, sizeof(channels));
    }
    if (logs_left(&vendor_logs)) {
        info("codec_info_route", index, (caps ? 1 : 0) | (cfg ? 2 : 0) | (codec_id ? 4 : 0));
    }
    return true;
}
bool route_codec_info_hidl(int32_t index, void* codec_id, uint8_t* caps, void* cfg) {
    return route_codec_info(index, codec_id, caps, cfg, codec_info_hidl_backup);
}
bool route_codec_info_aidl(int32_t index, void* codec_id, uint8_t* caps, void* cfg) {
    return route_codec_info(index, codec_id, caps, cfg, codec_info_aidl_backup);
}

// A2dpCodecConfigExt::setCodecConfig() negotiates the chosen config and writes
// it into `result`; that buffer is what bta_av sends as SET_CONFIGURATION's
// Media Codec IE. The generic Ext implementation does not understand a vendor
// codec registered through the base class, so it leaves our CIE empty (an 8-byte
// MEDIA_CODEC with no vendor block) and the sink ABORTs ~32 frames in. Our SEP
// capability is fine -- this is a *different* buffer. For the peer block of one
// of our codecs, run the original negotiation first (keeps stack state), then
// overwrite result with the real chosen config built from that peer.
bool route_set_codec_config(void* self, const uint8_t* peer, bool is_cap, uint8_t* result) {
    const auto original = reinterpret_cast<SetCodecConfig>(set_codec_config_backup);
    const bool accepted = original ? original(self, peer, is_cap, result) : false;
    const CodecPlugin* plugin = peer ? codec_for_info(peer) : nullptr;
    if (!plugin || !plugin->make_config || !result) return accepted;
    // make_config writes exactly 12 bytes (the vendor codec info element).
    // Zero those 12 and leave the rest of the 45-byte area untouched.
    uint8_t config[12] = {0};
    if (!plugin->make_config(self, peer, config)) return accepted;
    memcpy(result, config, sizeof(config));
    if (logs_left(&vendor_logs)) {
        info("set_config_result", static_cast<int>(is_cap), plugin->index);
        info("set_config_bytes", config[7], config[8]);
    }
    return true;
}

// The Ext class is present on this ROM even though our codecs register through
// the base class: bta_av still routes SET_CONFIGURATION negotiation through
// A2dpCodecConfigExt::setCodecConfig for every provider-backed slot. Install
// only when the symbol resolves.
void install_set_config(uintptr_t base) {
    static const char kSymbol[] =
        "_ZN18A2dpCodecConfigExt14setCodecConfigEPKhbPh";
    void* target = nullptr;
    SymbolQuery query[] = {{kSymbol, &target}};
    resolve_symbols(kImage, base, query, 1);
    if (!target) {
        info("set_config_symbol_missing", 0, 0);
        return;
    }
    if (hook(target, reinterpret_cast<void*>(&route_set_codec_config),
             &set_codec_config_backup) == 0 &&
        set_codec_config_backup) {
        info("set_config_installed", 1, 0);
    } else {
        info("set_config_hook_failed", 0, 0);
    }
}

// Both provider layers exist on this ROM; hook whichever resolve. Each has its
// own trampoline so a single call always reaches its matching original.
void install_codec_info(uintptr_t base) {
    struct Layer {
        const char* symbol;
        CodecInfo replacement;
        void** backup;
        int id;
    };
    const Layer layers[] = {
        {"_ZN9bluetooth5audio4aidl4a2dp8provider10codec_infoE23btav_a2dp_codec_index_tPNS_4a2dp7CodecIdEPhP24btav_a2dp_codec_config_t",
         &route_codec_info_aidl, &codec_info_aidl_backup, 2},
        {"_ZN9bluetooth5audio4a2dp8provider10codec_infoE23btav_a2dp_codec_index_tPNS_4a2dp7CodecIdEPhP24btav_a2dp_codec_config_t",
         &route_codec_info_hidl, &codec_info_hidl_backup, 1},
    };
    int installed = 0;
    for (const Layer& layer : layers) {
        void* target = nullptr;
        SymbolQuery query[] = {{layer.symbol, &target}};
        if (resolve_symbols(kImage, base, query, 1) != 1 || !target) continue;
        if (hook(target, reinterpret_cast<void*>(layer.replacement), layer.backup) == 0 &&
            *layer.backup) {
            ++installed;
            info("codec_info_layer", layer.id, 0);
        } else {
            if (*layer.backup) unhook(target);
        }
    }
    info("codec_info_installed", installed, 0);
}

// The software-encoder gate used by btif_a2dp_source_setup_codec(). Optional:
// when the symbol is absent the codecs still negotiate, but no software TX
// session opens and the audio policy manager rejects the A2DP device.
void install_generic_encoder(uintptr_t base) {
    void* target = nullptr;
    SymbolQuery query[] = {
        {"_Z24A2DP_GetEncoderInterfacePKh", &target},
    };
    if (resolve_symbols(kImage, base, query, 1) != 1) {
        info("generic_encoder_unavailable", 0, 0);
        return;
    }
    if (hook(target, reinterpret_cast<void*>(&route_generic_encoder),
             &generic_encoder_backup) != 0 ||
        !generic_encoder_backup) {
        if (generic_encoder_backup) unhook(target);
        info("generic_encoder_hook_failed", 0, 0);
        return;
    }
    info("generic_encoder_installed", 1, 0);
}

// Repair the AVDTP START handle with symbols resolved by mangled name, so no
// hardcoded address or version-specific offset is involved.
void install_start_req(uintptr_t base) {
    void* target = nullptr;
    void* scb = nullptr;
    SymbolQuery queries[] = {
        {"_Z13AVDT_StartReqPhh", &target},
        {"_Z15avdt_scb_by_hdlh", &scb},
    };
    if (resolve_symbols(kImage, base, queries, 2) != 2) {
        info("start_req_unavailable", 0, 0);
        return;
    }
    scb_by_hdl_backup = scb;
    if (hook(target, reinterpret_cast<void*>(&route_start_req), &start_req_backup) != 0 ||
        !start_req_backup) {
        if (start_req_backup) unhook(target);
        info("start_req_hook_failed", 0, 0);
        return;
    }
    info("start_req_installed", 1, 0);
}

// Observational probe on the framework's only packet-send entry point. It does
// not alter behaviour: it forwards the call unchanged and only records handle
// and return code. This distinguishes "bta_av_data_path never reaches the send
// point (empty ROM queue)" from "reaches it but AVDT rejects the handle".
//
// Signature: bt_status_t AVDT_WriteReqOpt(uint8_t handle, BT_HDR* p_buf,
//                                          uint32_t ts, uint8_t num, uint8_t opt)
// Return: 0 = OK, 3 = BAD_STATE (invalid handle / SCB).
using WriteReqOpt = unsigned int (*)(uint8_t, void*, uint32_t, uint8_t, uint8_t);
unsigned int route_write_req(uint8_t handle, void* packet, uint32_t timestamp,
                             uint8_t num, uint8_t opt) {
    auto original = reinterpret_cast<WriteReqOpt>(write_req_backup);
    unsigned int result = original(handle, packet, timestamp, num, opt);
    if (result == 0) __atomic_fetch_add(&write_req_ok, 1UL, __ATOMIC_RELAXED);
    else __atomic_fetch_add(&write_req_bad, 1UL, __ATOMIC_RELAXED);
    unsigned long total = __atomic_fetch_add(&write_req_calls, 1UL, __ATOMIC_RELAXED) + 1;
    // Log the first few calls, any failure, and a periodic snapshot every 200 packets
    // (enough to see whether the send point is being reached at all).
    if (logs_left(&write_req_logs) || result != 0 || total % 200 == 0) {
        info("write_req", static_cast<int>(handle), static_cast<int>(result));
    }
    return result;
}

void install_write_req(uintptr_t base) {
    void* target = nullptr;
    SymbolQuery queries[] = {
        {"_Z16AVDT_WriteReqOpthP6BT_HDRjhh", &target},
    };
    if (resolve_symbols(kImage, base, queries, 1) != 1) {
        info("write_req_unavailable", 0, 0);
        return;
    }
    if (hook(target, reinterpret_cast<void*>(&route_write_req), &write_req_backup) != 0 ||
        !write_req_backup) {
        if (write_req_backup) unhook(target);
        info("write_req_hook_failed", 0, 0);
        return;
    }
    info("write_req_installed", 1, 0);
}

// Keeps the codecs whose encoder could be loaded.
size_t bind_codecs(const StackApi& stack) {
    const CodecPlugin* const* list = nullptr;
    size_t count = 0;
    port_codecs(&list, &count);
    const CodecPlugin* usable[kMaxCodecs];
    size_t kept = 0;
    for (size_t i = 0; i < count && kept < kMaxCodecs; ++i) {
        const bool bound = list[i]->bind(stack);
        info("codec_bound", bound, list[i]->index);
        if (bound) usable[kept++] = list[i];
    }
    set_codecs(usable, kept);
    return kept;
}

// Resolves and hooks the Bluetooth JNI image once; runs synchronously when the image is loaded, so
// the hooks are in place before JNI_OnLoad and the stack's codec initialization.
void install() {
    static bool attempted;
    if (attempted) return;
    Image image{};
    dl_iterate_phdr(find_image, &image);
    if (!image.found) return;
    attempted = true;
    void* init_target = nullptr;
    void* supports_target = nullptr;
    void* construct_target = nullptr;
    void* vendor_index_target = nullptr;
    void* vendor_valid_target = nullptr;
    void* vendor_init_target = nullptr;
    void* vendor_encoder_target = nullptr;
    void* header_target = nullptr;
    void* timestamp_target = nullptr;
    void* base_construct_target = nullptr;
    void* base_destroy_target = nullptr;
    void* sized_delete_target = nullptr;
    void* is_supported_target = nullptr;
    void* allocate_target = nullptr;
    SymbolQuery queries[] = {
        {"_ZN10A2dpCodecs4initEv", &init_target},
        {"_ZN9bluetooth5audio4a2dp8provider14supports_codecE23btav_a2dp_codec_index_t",
         &supports_target},
        {"_ZN18A2dpCodecConfigExtC1E23btav_a2dp_codec_index_tb", &construct_target},
        {"_Z27A2DP_VendorSourceCodecIndexPKh", &vendor_index_target},
        {"_Z29A2DP_IsVendorSourceCodecValidPKh", &vendor_valid_target},
        {"_Z26A2DP_VendorInitCodecConfig23btav_a2dp_codec_index_tP14AvdtpSepConfig",
         &vendor_init_target},
        {"_Z30A2DP_VendorGetEncoderInterfacePKh", &vendor_encoder_target},
        {"_Z21A2DP_BuildCodecHeaderPKhP6BT_HDRt", &header_target},
        {"_Z23A2DP_GetPacketTimestampPKhS0_Pj", &timestamp_target},
        {"_ZN15A2dpCodecConfigC2E23btav_a2dp_codec_index_tN9bluetooth4a2dp7CodecIdERKNSt3__1"
         "12basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE26btav_a2dp_codec_priority_t",
         &base_construct_target},
        {"_ZN15A2dpCodecConfigD2Ev", &base_destroy_target},
        {"_ZdlPvm", &sized_delete_target},
        {"_ZN10A2dpCodecs16isSupportedCodecE23btav_a2dp_codec_index_t", &is_supported_target},
        {"_Z10osi_mallocm", &allocate_target},
    };
    constexpr size_t kQueries = sizeof(queries) / sizeof(queries[0]);
    size_t resolved = resolve_symbols(kImage, image.base, queries, kQueries);
    for (size_t i = 0; i < kQueries; ++i)
        if (!*queries[i].address) info("symbol_missing", static_cast<int>(i), 0);
    if (resolved != kQueries) return;
    if (bind_codecs({reinterpret_cast<Allocate>(allocate_target), kImage, image.base}) == 0) {
        info("no_codecs", 0, 0);
        return;
    }
    base_construct = reinterpret_cast<BaseConstruct>(base_construct_target);
    base_destroy = reinterpret_cast<BaseDestroy>(base_destroy_target);
    sized_delete = reinterpret_cast<SizedDelete>(sized_delete_target);
    is_supported = reinterpret_cast<IsSupported>(is_supported_target);
    bind_registration({{original_init, original_supports, original_construct, construct_base},
                       destroy_base, free_object});
    void* targets[] = {supports_target,      construct_target,      vendor_index_target,
                       vendor_valid_target,  vendor_init_target,    vendor_encoder_target,
                       header_target,        timestamp_target,      init_target};
    void* replacements[] = {reinterpret_cast<void*>(&observe_supports),
                            reinterpret_cast<void*>(&observe_construct),
                            reinterpret_cast<void*>(&route_index),
                            reinterpret_cast<void*>(&route_valid),
                            reinterpret_cast<void*>(&route_init_capability),
                            reinterpret_cast<void*>(&route_encoder),
                            reinterpret_cast<void*>(&route_header),
                            reinterpret_cast<void*>(&route_timestamp),
                            reinterpret_cast<void*>(&observe_init)};
    void** backups[] = {&supports_backup, &construct_backup, &vendor_index_backup,
                        &vendor_valid_backup, &vendor_init_backup, &vendor_encoder_backup,
                        &header_backup, &timestamp_backup, &init_backup};
    for (int i = 0; i < 9; ++i) {
        int result = hook(targets[i], replacements[i], backups[i]);
        if (result != 0 || !*backups[i]) {
            if (result == 0) unhook(targets[i]);
            for (int j = i - 1; j >= 0; --j) unhook(targets[j]);
            info("hook_failed", i, 0);
            return;
        }
    }
    info("installed", 9, static_cast<int>(codec_count()));
    install_set_config(image.base);
    install_codec_info(image.base);
    install_session_restart(image.base);
    install_generic_encoder(image.base);
    install_start_req(image.base);
    install_write_req(image.base);
}
void library_loaded(const char* name, void*) {
    if (!name) return;
    size_t length = strlen(name), suffix = sizeof("libbluetooth_jni.so") - 1;
    if (length >= suffix && strcmp(name + length - suffix, "libbluetooth_jni.so") == 0) install();
}
}  // namespace

void info(const char* event, int a, int b) {
    __android_log_print(ANDROID_LOG_WARN, "CodecInjector", "stage=module event=%s pid=%d a=%d b=%d",
                        event, getpid(), a, b);
}

int add_hook(void* target, void* replacement, void** backup) {
    return hook ? hook(target, replacement, backup) : -1;
}

int remove_hook(void* target) {
    return unhook ? unhook(target) : -1;
}

DolbyHalStage& spatial() { return stage; }

void note_encoder_rate(uint32_t rate) {
    encoder_rate = rate;
    encoder_rate_pending = true;
}

}  // namespace port

using NativeOnModuleLoaded = void (*)(const char*, void*);
struct NativeAPIEntries {
    uint32_t version;
    port::Hook hook_func;
    port::Unhook unhook_func;
};
extern "C" __attribute__((visibility("default"), used))
NativeOnModuleLoaded native_init(const NativeAPIEntries* api) {
    if (!port::target_process() || !api) return nullptr;
    port::hook = api->hook_func;
    port::unhook = api->unhook_func;
    port::install();  // the image may already be loaded; otherwise library_loaded() installs it
    return port::library_loaded;
}
