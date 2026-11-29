// CodecInjector spatializer: a Zygisk Next module for /vendor/bin/hw/audiohalservice.qti (Xiaomi
// HyperOS 4) that lets the system Spatializer render to software A2DP, where CodecInjector's codecs
// (SSC, AAC-ELD) run, as it already does for offloaded Bluetooth:
//
// 1. Spatializer output. The Bluetooth software module's topology is built in code by
//    internal::getConfiguration(Module::Type) (libaudioserviceexampleimpl.so). Once the module
//    library is loaded, its import is PLT-hooked: "a2dp output" is copied as a mix port with the
//    SPATIALIZER flag and added to the routes to the A2DP device ports.
// 2. One Bluetooth proxy per stream, started like the first (see FetchAndCheckProxyHook).
// 3. Two outputs, one Bluetooth stream: mixing and shared start/suspend (see WriteDataHook).
// 4. Head tracking: the head pose CodecInjector sends to its own Dolby Spatializer instance is
//    forwarded to the system Spatializer (see DolbySetSpecificHook).
//
// Every target is resolved by symbol; a missing one leaves that part of the HAL unchanged.
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <string.h>

#include <memory>
#include <string>
#include <vector>

#include <aidl/android/media/audio/common/AudioIoFlags.h>
#include <aidl/android/media/audio/common/AudioOutputFlags.h>
#include <aidl/android/media/audio/common/AudioPort.h>
#include <aidl/android/hardware/audio/effect/Parameter.h>
#include <aidl/android/hardware/audio/effect/Spatializer.h>
#include <aidl/android/media/audio/common/AudioDeviceAddress.h>
#include <aidl/android/media/audio/common/AudioPortDeviceExt.h>
#include <aidl/android/media/audio/common/AudioPortExt.h>

#include "zygisk_next_api.h"

namespace {

using aidl::android::media::audio::common::AudioIoFlags;
using aidl::android::media::audio::common::AudioOutputFlags;
using aidl::android::media::audio::common::AudioPort;
using aidl::android::media::audio::common::AudioPortExt;

constexpr char kTag[] = "CodecInjectorZn";
constexpr char kServicePath[] = "/vendor/bin/hw/audiohalservice.qti";
constexpr char kModuleLibrary[] = "android.hardware.bluetooth.audio_sw.so";
constexpr char kGetConfiguration[] =
        "_ZN4aidl7android8hardware5audio4core8internal16getConfigurationENS3_6Module4TypeE";
constexpr char kSourcePort[] = "a2dp output";
constexpr char kSpatialPort[] = "a2dp spatial output";

#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, kTag, __VA_ARGS__)

// aidl::android::hardware::audio::core::AudioRoute (V3): fields in declaration order.
struct AudioRoute {
    std::vector<int32_t> sourcePortIds;
    int32_t sinkPortId = 0;
    bool isExclusive = false;
};
// A container this module never touches (std::vector, or libc++'s std::map): three pointers.
struct Untouched {
    void* a;
    void* b;
    void* c;
};
// aidl::android::hardware::audio::core::Module::Configuration (AOSP default HAL), 0x98 bytes as
// allocated by internal::getBluetoothConfiguration().
struct Configuration {
    std::vector<AudioPort> ports;
    Untouched portConfigs;
    Untouched initialConfigs;
    Untouched connectedProfiles;
    std::vector<AudioRoute> routes;
    Untouched patches;
    int32_t nextPortId;
    int32_t nextPatchId;
};
static_assert(sizeof(Configuration) == 0x98, "Module::Configuration layout");

enum class ModuleType : int32_t { PRIMARY, R_SUBMIX, STUB, USB, BLUETOOTH };

ZygiskNextAPI g_api{};
void* g_self = nullptr;
std::unique_ptr<Configuration> (*g_get_configuration)(ModuleType) = nullptr;
void* (*g_dlopen)(const char*, int) = nullptr;
// bionic's dlopen() is __loader_dlopen(path, flags, __builtin_return_address(0)): the linker picks
// the namespace from the caller. The hook must pass the original caller (the vendor service), or
// vendor libraries are looked up in this module's namespace and fail to load.
void* (*g_loader_dlopen)(const char*, int, const void*) = nullptr;
constexpr char kLinker[] = "/apex/com.android.runtime/bin/linker64";
bool g_module_hooked = false;

void AddSpatialPort(Configuration& config) {
    const AudioPort* source = nullptr;
    for (const auto& port : config.ports) {
        if (port.name == kSourcePort && port.ext.getTag() == AudioPortExt::mix &&
                port.flags.getTag() == AudioIoFlags::output) {
            source = &port;
        }
        if (port.name == kSpatialPort) return;  // already added
    }
    if (!source) {
        LOGW("event=no_source_port ports=%zu", config.ports.size());
        return;
    }
    AudioPort spatial = *source;
    const int32_t source_id = source->id;
    spatial.id = config.nextPortId++;
    spatial.name = kSpatialPort;
    spatial.flags = AudioIoFlags::make<AudioIoFlags::output>(
            source->flags.get<AudioIoFlags::output>() |
            (1 << static_cast<int32_t>(AudioOutputFlags::SPATIALIZER)));
    int routes = 0;
    for (auto& route : config.routes) {
        for (int32_t id : route.sourcePortIds) {
            if (id == source_id) {
                route.sourcePortIds.push_back(spatial.id);
                routes++;
                break;
            }
        }
    }
    LOGW("event=spatial_port_added id=%d source=%d flags=0x%x routes=%d", spatial.id, source_id,
         spatial.flags.get<AudioIoFlags::output>(), routes);
    config.ports.push_back(std::move(spatial));
}

// ---- One Bluetooth proxy per stream -------------------------------------------------------
// ModuleBluetooth caches one BluetoothAudioPortAidl proxy per device port (mProxies) and *moves*
// it into the first stream created for that device (fetchAndCheckProxy). A second output to the
// same device (the spatializer output next to "a2dp output") gets no proxy, and a proxy-less
// StreamOutBluetooth only sleeps: no audio reaches the Bluetooth stack. Before the original runs,
// make sure the device has a cached proxy, creating one with the module's own findOrCreateProxy.
// Layouts, from android.hardware.bluetooth.audio_sw.so (AOSP ModuleBluetooth):
//   ModuleBluetooth +0x110 std::map<int32_t, CachedProxy> mProxies   (key at node+0x20)
//   ModuleBluetooth +0x128 std::map<int32_t, int32_t> mConnections   (key node+0x1c, value +0x20)
//   StreamContext   +0x50  int32_t mix port handle
struct ScopedStatus {  // ndk::ScopedAStatus: returned indirectly (x8), like the original
    void* status = nullptr;
    ScopedStatus() = default;
    ScopedStatus(ScopedStatus&& other) : status(other.status) { other.status = nullptr; }
    ScopedStatus(const ScopedStatus&) = delete;
    ~ScopedStatus();
};
void (*g_status_delete)(void*) = nullptr;  // AStatus_delete
ScopedStatus::~ScopedStatus() {
    if (status && g_status_delete) g_status_delete(status);
}
struct CachedProxy {
    std::shared_ptr<void> ptr;  // std::shared_ptr<BluetoothAudioPortAidl>
    uint8_t pcm_config[16] = {};
};
constexpr size_t kProxiesRoot = 0x118;      // &mProxies.__end_node_.__left_
constexpr size_t kConnectionsRoot = 0x130;  // &mConnections.__end_node_.__left_
constexpr size_t kMixHandle = 0x50;

ScopedStatus (*g_fetch_and_check)(void*, const void*, void*) = nullptr;
ScopedStatus (*g_find_or_create)(void*, const AudioPort&, CachedProxy&) = nullptr;
ScopedStatus (*g_get_audio_port)(void*, int32_t, AudioPort*) = nullptr;
ScopedStatus (*g_get_audio_ports)(void*, std::vector<AudioPort>*) = nullptr;
// BluetoothAudioPortAidl state: AOSP BluetoothStreamState (uint8_t) DISABLED 0, STANDBY 1, ...
void (*g_port_set_state)(void*, uint8_t) = nullptr;
uint8_t (*g_port_get_state)(const void*) = nullptr;

// The connected A2DP device port (connection "bt-a2dp" with a MAC address), if any.
bool FindConnectedA2dpPort(void* module, AudioPort* out) {
    using aidl::android::media::audio::common::AudioDeviceAddress;
    using aidl::android::media::audio::common::AudioPortDeviceExt;
    std::vector<AudioPort> ports;
    ScopedStatus status = g_get_audio_ports(module, &ports);
    for (auto& port : ports) {
        if (port.ext.getTag() != AudioPortExt::device) continue;
        const auto& device = port.ext.get<AudioPortExt::device>().device;
        if (device.type.connection == "bt-a2dp" &&
                device.address.getTag() == AudioDeviceAddress::mac &&
                !device.address.get<AudioDeviceAddress::mac>().empty()) {
            *out = port;
            return true;
        }
    }
    return false;
}

// Binary search tree lookup in a libc++ std::map<int32_t, ...> node chain.
const uint8_t* FindNode(const void* module, size_t root_offset, size_t key_offset, int32_t key) {
    const uint8_t* node = *reinterpret_cast<uint8_t* const*>(
            static_cast<const uint8_t*>(module) + root_offset);
    while (node) {
        const int32_t k = *reinterpret_cast<const int32_t*>(node + key_offset);
        if (key == k) return node;
        node = *reinterpret_cast<uint8_t* const*>(node + (k < key ? 8 : 0));
    }
    return nullptr;
}

ScopedStatus FetchAndCheckProxyHook(void* module, const void* context, void* proxy) {
    const int32_t mix = *reinterpret_cast<const int32_t*>(
            static_cast<const uint8_t*>(context) + kMixHandle);
    if (const uint8_t* connection = FindNode(module, kConnectionsRoot, 0x1c, mix)) {
        const int32_t device = *reinterpret_cast<const int32_t*>(connection + 0x20);
        if (!FindNode(module, kProxiesRoot, 0x20, device)) {
            AudioPort port;
            ScopedStatus got = g_get_audio_port(module, device, &port);
            CachedProxy created;
            ScopedStatus made = g_find_or_create(module, port, created);
            LOGW("event=proxy_created mix=%d device=%d ok=%d", mix, device, created.ptr != nullptr);
        }
    }
    ScopedStatus status = g_fetch_and_check(module, context, proxy);
    bool has_proxy = *static_cast<void**>(proxy) != nullptr;
    // Streams opened before the module recorded their connection (outputs reopened on a device
    // or configuration change) still get none: give them a proxy for the connected A2DP device.
    AudioPort device;
    if (!has_proxy && g_get_audio_ports && FindConnectedA2dpPort(module, &device)) {
        ScopedStatus made = g_find_or_create(module, device, *static_cast<CachedProxy*>(proxy));
        has_proxy = *static_cast<void**>(proxy) != nullptr;
        LOGW("event=proxy_for_stream mix=%d device=%d ok=%d", mix, device.id, has_proxy);
    }
    // A proxy registered after the Bluetooth session started never gets the session's "ready"
    // event and stays DISABLED, so its stream's start() fails. Put it where that event would.
    if (has_proxy && g_port_get_state && g_port_set_state) {
        void* port = *static_cast<void**>(proxy);
        if (g_port_get_state(port) == 0) {
            g_port_set_state(port, 1);
            LOGW("event=proxy_standby mix=%d", mix);
        }
    }
    LOGW("event=stream_proxy mix=%d proxy=%d", mix, has_proxy);
    return status;
}

// ---- Two outputs, one Bluetooth stream --------------------------------------------------------
// With the spatializer output, two streams (and two BluetoothAudioPortAidl proxies) feed the same
// Bluetooth session: the spatializer output carries spatialized media, the "a2dp output" the rest
// (notifications, system sounds), and both are briefly active whenever the system moves tracks
// between them (Spatializer or sound effect switched on/off). Uncoordinated, their writeData()
// blocks interleave in the one data queue and one proxy's suspend()/stop() suspends the stream
// the other is still playing: crackles.
// - writeData: while two proxies write, the first one (primary) writes to the session; the other's
//   PCM goes to a ring and is mixed into the primary's blocks, and its writes are paced by sleeping.
// - suspend/stop: while another proxy is started and writing, only this proxy's state changes.
// - start: while another proxy is started, this one joins without a new start request.
constexpr int64_t kActiveNs = 60'000'000;  // a proxy that wrote within 60 ms is active
constexpr size_t kRingBytes = 96000 * 6 / 4;  // 250 ms at 96 kHz, 24-bit stereo
constexpr size_t kStateOffset = 10;       // BluetoothAudioPortAidl::mState (uint8_t)
constexpr uint8_t kStandby = 1, kStarted = 3;

struct PortSlot {
    const void* port = nullptr;
    int64_t last_write = 0;
};
pthread_mutex_t g_mix_lock = PTHREAD_MUTEX_INITIALIZER;
PortSlot g_ports[4];
const void* g_primary = nullptr;
uint8_t g_ring[kRingBytes];
size_t g_ring_read = 0, g_ring_size = 0;
uint32_t g_byte_rate = 48000 * 6;  // updated from the session's PCM configuration
unsigned g_mixed_blocks = 0;

size_t (*g_write_data)(const void*, const void*, size_t) = nullptr;
bool (*g_port_start)(void*) = nullptr;
bool (*g_port_suspend)(void*) = nullptr;
void (*g_port_stop)(void*) = nullptr;
bool (*g_load_config)(void*, void*) = nullptr;  // BluetoothAudioPortAidlOut::loadAudioConfig

int64_t NowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

uint8_t PortState(const void* port) {
    return *(static_cast<const uint8_t*>(port) + kStateOffset);
}

PortSlot* Slot(const void* port, bool create) {  // under g_mix_lock
    PortSlot* empty = nullptr;
    for (auto& slot : g_ports) {
        if (slot.port == port) return &slot;
        if (!slot.port && !empty) empty = &slot;
    }
    if (create && empty) {
        empty->port = port;
        empty->last_write = 0;
        return empty;
    }
    return nullptr;
}

// Another proxy that is started and wrote recently.
bool OtherActive(const void* port, int64_t now) {  // under g_mix_lock
    for (const auto& slot : g_ports) {
        if (slot.port && slot.port != port && now - slot.last_write < kActiveNs &&
                PortState(slot.port) == kStarted)
            return true;
    }
    return false;
}

int32_t Read24(const uint8_t* p) {
    int32_t v = p[0] | (p[1] << 8) | (p[2] << 16);
    return (v & 0x800000) ? v - 0x1000000 : v;
}
void Write24(uint8_t* p, int32_t v) {
    if (v > 0x7fffff) v = 0x7fffff;
    if (v < -0x800000) v = -0x800000;
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
}

pthread_cond_t g_mix_cv = PTHREAD_COND_INITIALIZER;
const void* g_ring_owner = nullptr;  // the port whose PCM is queued in the ring

void RingPush(const uint8_t* in, size_t bytes) {  // under g_mix_lock
    for (size_t i = 0; i < bytes; i++) {
        if (g_ring_size == kRingBytes) {  // full: drop the oldest
            g_ring_read = (g_ring_read + 1) % kRingBytes;
            g_ring_size--;
        }
        g_ring[(g_ring_read + g_ring_size) % kRingBytes] = in[i];
        g_ring_size++;
    }
}

size_t RingPop(uint8_t* out, size_t bytes) {  // under g_mix_lock
    const size_t n = std::min(bytes, g_ring_size);
    for (size_t i = 0; i < n; i++) out[i] = g_ring[(g_ring_read + i) % kRingBytes];
    g_ring_read = (g_ring_read + n) % kRingBytes;
    g_ring_size -= n;
    return n;
}

size_t WriteDataHook(const void* port, const void* buffer, size_t bytes) {
    const int64_t now = NowNs();
    pthread_mutex_lock(&g_mix_lock);
    PortSlot* self = Slot(port, true);
    if (self) self->last_write = now;
    const bool other = OtherActive(port, now);
    PortSlot* primary = g_primary ? Slot(g_primary, false) : nullptr;
    if (!other || !primary || now - primary->last_write >= kActiveNs) g_primary = port;

    if (g_primary != port) {
        // Secondary: queue the PCM for the primary and wait until it has taken it. The primary is
        // paced by the Bluetooth data queue, so this paces the secondary without drift.
        g_ring_owner = port;
        RingPush(static_cast<const uint8_t*>(buffer), bytes);
        const uint32_t rate = g_byte_rate ? g_byte_rate : 288000;
        const int64_t block_ns = static_cast<int64_t>(bytes) * 1'000'000'000LL / rate;
        timespec deadline;
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        const int64_t until = deadline.tv_sec * 1'000'000'000LL + deadline.tv_nsec + 2 * block_ns;
        deadline.tv_sec = until / 1'000'000'000LL;
        deadline.tv_nsec = until % 1'000'000'000LL;
        while (g_ring_owner == port && g_ring_size > bytes && g_primary != port) {
            if (pthread_cond_timedwait_monotonic_np(&g_mix_cv, &g_mix_lock, &deadline) != 0) break;
        }
        pthread_mutex_unlock(&g_mix_lock);
        return bytes;
    }

    // Primary. Audio this port queued while it was secondary goes out first (handover).
    static thread_local std::vector<uint8_t> out;
    if (g_ring_owner == port && g_ring_size) {
        out.resize(g_ring_size);
        const size_t n = RingPop(out.data(), out.size());
        g_ring_owner = nullptr;
        pthread_cond_broadcast(&g_mix_cv);
        pthread_mutex_unlock(&g_mix_lock);
        LOGW("event=handover_flush bytes=%zu", n);
        for (size_t done = 0; done < n;) {
            const size_t w = g_write_data(port, out.data() + done, n - done);
            if (!w) break;
            done += w;
        }
        pthread_mutex_lock(&g_mix_lock);
    }
    if (!other || g_ring_owner == port || !g_ring_owner) {
        if (!other && g_ring_owner && g_ring_owner != port) {  // the other port is gone
            g_ring_size = 0;
            g_ring_owner = nullptr;
        }
        pthread_mutex_unlock(&g_mix_lock);
        return g_write_data(port, buffer, bytes);
    }
    // Mix in the secondary's queued PCM (24-bit packed samples).
    out.assign(static_cast<const uint8_t*>(buffer), static_cast<const uint8_t*>(buffer) + bytes);
    const size_t n = std::min(bytes, g_ring_size) / 3 * 3;
    uint8_t sample[3];
    for (size_t i = 0; i < n; i += 3) {
        RingPop(sample, 3);
        Write24(&out[i], Read24(&out[i]) + Read24(sample));
    }
    pthread_cond_broadcast(&g_mix_cv);
    if (n && (g_mixed_blocks++ % 200) == 0) LOGW("event=mixing blocks=%u", g_mixed_blocks);
    pthread_mutex_unlock(&g_mix_lock);
    return g_write_data(port, out.data(), bytes);
}

bool PortStartHook(void* port) {
    if (PortState(port) == kStarted) return true;  // already running
    pthread_mutex_lock(&g_mix_lock);
    Slot(port, true);
    bool joined = false;
    for (const auto& slot : g_ports) {
        if (slot.port && slot.port != port && PortState(slot.port) == kStarted) joined = true;
    }
    if (g_load_config) {  // the session's PCM configuration, for pacing
        uint8_t config[32] = {};
        if (g_load_config(port, config)) {
            int32_t rate;
            memcpy(&rate, config, 4);
            const uint8_t bits = config[5];
            if (rate > 0 && bits) g_byte_rate = static_cast<uint32_t>(rate) * (bits / 8) * 2;
        }
    }
    pthread_mutex_unlock(&g_mix_lock);
    if (joined && g_port_set_state) {
        g_port_set_state(port, kStarted);  // the stream is already running
        LOGW("event=port_joined port=%p", port);
        return true;
    }
    return g_port_start(port);
}

bool PortSuspendHook(void* port) {
    pthread_mutex_lock(&g_mix_lock);
    const bool other = OtherActive(port, NowNs());
    pthread_mutex_unlock(&g_mix_lock);
    if (other && g_port_set_state) {
        g_port_set_state(port, kStandby);  // the other stream keeps playing
        LOGW("event=port_suspend_kept_stream port=%p", port);
        return true;
    }
    return g_port_suspend(port);
}

void PortStopHook(void* port) {
    pthread_mutex_lock(&g_mix_lock);
    const bool other = OtherActive(port, NowNs());
    if (PortSlot* slot = Slot(port, false)) slot->port = nullptr;
    if (g_primary == port) g_primary = nullptr;
    pthread_mutex_unlock(&g_mix_lock);
    if (other && g_port_set_state) {
        g_port_set_state(port, kStandby);
        LOGW("event=port_stop_kept_stream port=%p", port);
        return;
    }
    g_port_stop(port);
}

// ---- Head tracking for the system Spatializer -----------------------------------------------
// The system Spatializer (miSpatializer, created by audioserver) gets no head pose: there is no
// head tracker sensor. CodecInjector's Bluetooth process sends the Galaxy Buds pose to its own
// Dolby Spatializer instance (SpatializerEffectImpl) in this process; forward the head tracking
// parameters it receives (mode, connection mode, sensor data) to the live miSpatializer instances.
using aidl::android::hardware::audio::effect::Parameter;
using aidl::android::hardware::audio::effect::Spatializer;

constexpr int kMaxInstances = 8;
pthread_mutex_t g_instances_lock = PTHREAD_MUTEX_INITIALIZER;
void* g_mi_instances[kMaxInstances] = {};
ScopedStatus (*g_mi_set_specific)(void*, const Parameter::Specific&) = nullptr;
ScopedStatus (*g_mi_close)(void*) = nullptr;
ScopedStatus (*g_dolby_set_specific)(void*, const Parameter::Specific&) = nullptr;
unsigned g_forwarded = 0;
// The source's latest head tracking mode and connection mode: replayed to instances created
// later, and used in place of the DISABLED mode audioserver sets (it has no head tracker sensor).
Parameter::Specific* g_mode = nullptr;
Parameter::Specific* g_connection = nullptr;

Spatializer::Tag SpatializerTag(const Parameter::Specific& specific) {
    return specific.get<Parameter::Specific::spatializer>().getTag();
}

bool IsHeadTracking(const Parameter::Specific& specific) {
    if (specific.getTag() != Parameter::Specific::spatializer) return false;
    const auto tag = specific.get<Parameter::Specific::spatializer>().getTag();
    return tag == Spatializer::headTrackingMode || tag == Spatializer::headTrackingConnectionMode ||
           tag == Spatializer::headTrackingSensorData;
}

void RememberInstance(void* instance) {
    pthread_mutex_lock(&g_instances_lock);
    int free_slot = -1;
    bool known = false;
    for (int i = 0; i < kMaxInstances; i++) {
        if (g_mi_instances[i] == instance) known = true;
        if (!g_mi_instances[i] && free_slot < 0) free_slot = i;
    }
    const bool added = !known && free_slot >= 0;
    if (added) {
        g_mi_instances[free_slot] = instance;
        LOGW("event=spatializer_instance add=%p", instance);
    }
    Parameter::Specific* mode = added ? g_mode : nullptr;
    Parameter::Specific* connection = added ? g_connection : nullptr;
    pthread_mutex_unlock(&g_instances_lock);
    if (mode) ScopedStatus ignored = g_mi_set_specific(instance, *mode);
    if (connection) ScopedStatus ignored = g_mi_set_specific(instance, *connection);
}

ScopedStatus MiSetSpecificHook(void* self, const Parameter::Specific& specific) {
    RememberInstance(self);
    if (IsHeadTracking(specific) && SpatializerTag(specific) == Spatializer::headTrackingMode) {
        pthread_mutex_lock(&g_instances_lock);
        Parameter::Specific* mode = g_mode;
        pthread_mutex_unlock(&g_instances_lock);
        if (mode) return g_mi_set_specific(self, *mode);  // keep head tracking on
    }
    return g_mi_set_specific(self, specific);
}

ScopedStatus MiCloseHook(void* self) {
    pthread_mutex_lock(&g_instances_lock);
    for (auto& instance : g_mi_instances) {
        if (instance == self) {
            instance = nullptr;
            LOGW("event=spatializer_instance remove=%p", self);
        }
    }
    pthread_mutex_unlock(&g_instances_lock);
    return g_mi_close(self);
}

ScopedStatus DolbySetSpecificHook(void* self, const Parameter::Specific& specific) {
    if (IsHeadTracking(specific) && g_mi_set_specific) {
        // Under the lock, so an instance cannot be closed while a parameter is being forwarded.
        pthread_mutex_lock(&g_instances_lock);
        const auto kind = SpatializerTag(specific);
        if (kind == Spatializer::headTrackingMode || kind == Spatializer::headTrackingConnectionMode) {
            Parameter::Specific*& slot = kind == Spatializer::headTrackingMode ? g_mode : g_connection;
            delete slot;
            slot = new Parameter::Specific(specific);
        }
        int targets = 0;
        for (void* instance : g_mi_instances) {
            if (!instance) continue;
            ScopedStatus ignored = g_mi_set_specific(instance, specific);
            targets++;
        }
        pthread_mutex_unlock(&g_instances_lock);
        const auto tag = specific.get<Parameter::Specific::spatializer>().getTag();
        if (tag != Spatializer::headTrackingSensorData || (g_forwarded++ % 500) == 0)
            LOGW("event=head_tracking_forwarded tag=%d targets=%d count=%u", static_cast<int>(tag),
                 targets, g_forwarded);
    }
    return g_dolby_set_specific(self, specific);
}

void HookEffectLibrary(const char* path) {
    ZnSymbolResolver* lib = g_api.newSymbolResolver(path, nullptr);
    if (!lib) return;
    if (strstr(path, "libspatializer_aosp_aidl_sve.so")) {
        void* set = g_api.symbolLookup(lib,
                "_ZN4aidl7android8hardware5audio6effect13miSpatializer20setParameterSpecificERKNS3_9Parameter8SpecificE",
                false, nullptr);
        void* close = g_api.symbolLookup(lib, "_ZN4aidl7android8hardware5audio6effect10EffectImpl5closeEv",
                                         false, nullptr);
        if (set && close) {
            const int a = g_api.inlineHook(set, reinterpret_cast<void*>(MiSetSpecificHook),
                                           reinterpret_cast<void**>(&g_mi_set_specific));
            const int b = g_api.inlineHook(close, reinterpret_cast<void*>(MiCloseHook),
                                           reinterpret_cast<void**>(&g_mi_close));
            LOGW("event=mispatializer_hooked set=%d close=%d", a, b);
        }
    } else if (strstr(path, "libswspatializeraidl.so")) {
        void* set = g_api.symbolLookup(lib,
                "_ZN4aidl7android8hardware5audio6effect21SpatializerEffectImpl20setParameterSpecificERKNS3_9Parameter8SpecificE",
                false, nullptr);
        if (set) {
            const int a = g_api.inlineHook(set, reinterpret_cast<void*>(DolbySetSpecificHook),
                                           reinterpret_cast<void**>(&g_dolby_set_specific));
            LOGW("event=dolby_spatializer_hooked set=%d", a);
        }
    }
    g_api.freeSymbolResolver(lib);
}

void* (*g_effect_dlopen)(const char*, int) = nullptr;

std::unique_ptr<Configuration> GetConfigurationHook(ModuleType type) {
    std::unique_ptr<Configuration> config = g_get_configuration(type);
    if (type == ModuleType::BLUETOOTH && config) AddSpatialPort(*config);
    return config;
}

void* BaseOf(const char* path) {
    ZnSymbolResolver* resolver = g_api.newSymbolResolver(path, nullptr);
    if (!resolver) return nullptr;
    void* base = g_api.getBaseAddress(resolver);
    g_api.freeSymbolResolver(resolver);
    return base;
}

void* Lookup(const char* path, const char* symbol) {
    ZnSymbolResolver* resolver = g_api.newSymbolResolver(path, nullptr);
    if (!resolver) return nullptr;
    void* address = g_api.symbolLookup(resolver, symbol, false, nullptr);
    g_api.freeSymbolResolver(resolver);
    return address;
}

void HookModuleLibrary(const char* path) {
    if (g_module_hooked) return;
    void* base = BaseOf(path);
    if (!base) {
        LOGW("event=module_base_missing path=%s", path);
        return;
    }
    const int result = g_api.pltHook(base, kGetConfiguration,
                                     reinterpret_cast<void*>(GetConfigurationHook),
                                     reinterpret_cast<void**>(&g_get_configuration));
    g_module_hooked = result == ZN_SUCCESS && g_get_configuration;
    LOGW("event=module_hooked result=%d ok=%d", result, g_module_hooked);
    if (!g_module_hooked) return;
    // Proxy per stream (see FetchAndCheckProxyHook). Without any of these, leave the module as is.
    ZnSymbolResolver* lib = g_api.newSymbolResolver(path, nullptr);
    if (!lib) return;
    void* fetch = g_api.symbolLookup(lib,
            "_ZN4aidl7android8hardware5audio4core15ModuleBluetooth18fetchAndCheckProxyERKNS3_13StreamContextERNS4_11CachedProxyE",
            false, nullptr);
    g_find_or_create = reinterpret_cast<decltype(g_find_or_create)>(g_api.symbolLookup(lib,
            "_ZN4aidl7android8hardware5audio4core15ModuleBluetooth17findOrCreateProxyERKNS0_5media5audio6common9AudioPortERNS4_11CachedProxyE",
            false, nullptr));
    g_port_set_state = reinterpret_cast<decltype(g_port_set_state)>(g_api.symbolLookup(lib,
            "_ZN7android9bluetooth5audio4aidl22BluetoothAudioPortAidl8setStateENS2_20BluetoothStreamStateE",
            false, nullptr));
    g_port_get_state = reinterpret_cast<decltype(g_port_get_state)>(g_api.symbolLookup(lib,
            "_ZNK7android9bluetooth5audio4aidl22BluetoothAudioPortAidl8getStateEv", false, nullptr));
    g_api.freeSymbolResolver(lib);
    // Resolve by path: dlsym(RTLD_DEFAULT) would search this module's linker namespace.
    g_get_audio_port = reinterpret_cast<decltype(g_get_audio_port)>(Lookup(
            "/vendor/lib64/libaudioserviceexampleimpl.so",
            "_ZN4aidl7android8hardware5audio4core6Module12getAudioPortEiPNS0_5media5audio6common9AudioPortE"));
    g_status_delete = reinterpret_cast<void (*)(void*)>(
            Lookup("/system/lib64/libbinder_ndk.so", "AStatus_delete"));
    g_get_audio_ports = reinterpret_cast<decltype(g_get_audio_ports)>(Lookup(
            "/vendor/lib64/libaudioserviceexampleimpl.so",
            "_ZN4aidl7android8hardware5audio4core6Module13getAudioPortsEPNSt3__16vectorINS0_5media5audio6common9AudioPortENS5_9allocatorISA_EEEE"));
    if (!fetch || !g_find_or_create || !g_get_audio_port || !g_status_delete) {
        LOGW("event=proxy_hook_skipped fetch=%p find=%p port=%p del=%p", fetch, g_find_or_create,
             g_get_audio_port, g_status_delete);
        return;
    }
    const int inline_result = g_api.inlineHook(fetch, reinterpret_cast<void*>(FetchAndCheckProxyHook),
                                               reinterpret_cast<void**>(&g_fetch_and_check));
    LOGW("event=proxy_hook result=%d", inline_result);
    if (inline_result != ZN_SUCCESS || !g_port_set_state) return;
    // Two outputs, one Bluetooth stream (see WriteDataHook).
    ZnSymbolResolver* bt = g_api.newSymbolResolver(path, nullptr);
    if (!bt) return;
    void* write = g_api.symbolLookup(bt, "_ZNK7android9bluetooth5audio4aidl25BluetoothAudioPortAidlOut9writeDataEPKvm", false, nullptr);
    void* start = g_api.symbolLookup(bt, "_ZN7android9bluetooth5audio4aidl22BluetoothAudioPortAidl5startEv", false, nullptr);
    void* suspend = g_api.symbolLookup(bt, "_ZN7android9bluetooth5audio4aidl22BluetoothAudioPortAidl7suspendEv", false, nullptr);
    void* stop = g_api.symbolLookup(bt, "_ZN7android9bluetooth5audio4aidl22BluetoothAudioPortAidl4stopEv", false, nullptr);
    g_load_config = reinterpret_cast<decltype(g_load_config)>(g_api.symbolLookup(bt,
            "_ZN7android9bluetooth5audio4aidl25BluetoothAudioPortAidlOut15loadAudioConfigERN4aidl7android8hardware9bluetooth5audio16PcmConfigurationE",
            false, nullptr));
    g_api.freeSymbolResolver(bt);
    if (!write || !start || !suspend || !stop) {
        LOGW("event=mix_hooks_skipped");
        return;
    }
    const int w = g_api.inlineHook(write, reinterpret_cast<void*>(WriteDataHook), reinterpret_cast<void**>(&g_write_data));
    const int a = g_api.inlineHook(start, reinterpret_cast<void*>(PortStartHook), reinterpret_cast<void**>(&g_port_start));
    const int b = g_api.inlineHook(suspend, reinterpret_cast<void*>(PortSuspendHook), reinterpret_cast<void**>(&g_port_suspend));
    const int c = g_api.inlineHook(stop, reinterpret_cast<void*>(PortStopHook), reinterpret_cast<void**>(&g_port_stop));
    LOGW("event=mix_hooks write=%d start=%d suspend=%d stop=%d config=%d", w, a, b, c, g_load_config != nullptr);
}

__attribute__((noinline)) void* DlopenHook(const char* path, int flags) {
    const void* caller = __builtin_return_address(0);
    void* handle = g_loader_dlopen(path, flags, caller);
    if (handle && path) {
        if (strstr(path, kModuleLibrary)) HookModuleLibrary(path);
        if (strstr(path, "libspatializer_aosp_aidl_sve.so") || strstr(path, "libswspatializeraidl.so"))
            HookEffectLibrary(path);
        if (strstr(path, "libaudioeffecthal.qti.so") && !g_effect_dlopen) {
            // The effect HAL loads the effect libraries itself: hook its dlopen too.
            void* base = BaseOf(path);
            const int r = base ? g_api.pltHook(base, "dlopen", reinterpret_cast<void*>(DlopenHook),
                                               reinterpret_cast<void**>(&g_effect_dlopen))
                               : ZN_FAILED;
            LOGW("event=effect_hal_dlopen_hook result=%d", r);
        }
    }
    return handle;
}

void OnModuleLoaded(void* self, const ZygiskNextAPI* api) {
    if (!api || !api->pltHook || !api->newSymbolResolver) return;
    memcpy(&g_api, api, sizeof(g_api));
    g_self = self;
    // Already loaded (module injected late): hook it now; registration may already be done.
    if (void* loaded = dlopen(kModuleLibrary, RTLD_NOW | RTLD_NOLOAD)) {
        LOGW("event=module_already_loaded");
        HookModuleLibrary(kModuleLibrary);
        dlclose(loaded);
    }
    if (ZnSymbolResolver* linker = g_api.newSymbolResolver(kLinker, nullptr)) {
        g_loader_dlopen = reinterpret_cast<void* (*)(const char*, int, const void*)>(
                g_api.symbolLookup(linker, "__loader_dlopen", false, nullptr));
        g_api.freeSymbolResolver(linker);
    }
    if (!g_loader_dlopen) {
        LOGW("event=no_loader_dlopen");  // fail closed: leave dlopen() alone
        return;
    }
    void* service = BaseOf(kServicePath);
    const int result = service ? g_api.pltHook(service, "dlopen", reinterpret_cast<void*>(DlopenHook),
                                               reinterpret_cast<void**>(&g_dlopen))
                               : ZN_FAILED;
    LOGW("event=loaded dlopen_hook=%d service_base=%p", result, service);
}

}  // namespace

extern "C" __attribute__((visibility("default"), used)) ZygiskNextModule zn_module = {
        ZYGISK_NEXT_API_VERSION_1,
        OnModuleLoaded,
};
