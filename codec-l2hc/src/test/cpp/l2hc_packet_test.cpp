// 作者：WorkBuddy
// L2HC 封包层的主机测试：分片重试、时间戳提交语义、高码率帧容量。
// 不依赖 Android / 蓝牙栈，分配与 enqueue 都用桩函数模拟。

#include "l2hc_packet.h"

#include <cassert>
#include <cstring>

using namespace l2hc;

namespace {

struct Sink {
    int enqueue_calls = 0;
    int fail_first_n = 0;
    int sent_bytes = 0;
    uint8_t first_header = 0;
    uint32_t last_timestamp = 0;
};

Sink* g_sink = nullptr;

void* fake_alloc(size_t) {
    static uint8_t storage[sizeof(port::BtHdr) + kBufferBytes];
    memset(storage, 0, sizeof(storage));
    return storage;
}

bool fake_enqueue(port::BtHdr* hdr, size_t, uint32_t) {
    assert(g_sink != nullptr);
    ++g_sink->enqueue_calls;
    auto* data = reinterpret_cast<uint8_t*>(hdr + 1);
    memcpy(&g_sink->last_timestamp, data, sizeof(g_sink->last_timestamp));
    if (g_sink->enqueue_calls <= g_sink->fail_first_n) return false;
    g_sink->sent_bytes += hdr->len - kPayloadHeaderSize;
    if (g_sink->first_header == 0) g_sink->first_header = data[kMediaOffset];
    return true;
}

}  // namespace

int main() {
    // 960 kbps @ 10 ms = 1200 B，必须装得下（原来 1400 余量太小）。
    static_assert(1200 <= kMaxFrameBytes, "960 kbps frame must fit");
    static_assert(kMaxFrameBytes < kPayloadMax, "frame buffer must fit stack packet");

    uint8_t frame[1200];
    for (size_t i = 0; i < sizeof(frame); ++i) frame[i] = static_cast<uint8_t>(i);

    // 1) 健康链路：MTU 672 时 1200 B 被切成 2 片，首片头 0x01。
    Sink sink1;
    g_sink = &sink1;
    Packetizer p1(672, fake_alloc, fake_enqueue);
    assert(p1.capacity() > 0 && p1.capacity() < 1200);
    assert(p1.emit(frame, sizeof(frame), 5760, 960));
    assert(sink1.enqueue_calls == 2);
    assert(sink1.sent_bytes == 1200);
    assert(sink1.first_header == 0x01);
    assert(p1.enqueue_ok() == 2 && p1.enqueue_fail() == 0);
    // emit() 不推进时间戳，必须显式 commit()。
    assert(sink1.last_timestamp == 0);
    p1.commit();
    assert(p1.emit(frame, 4, 5760, 960));
    assert(sink1.last_timestamp == 960);

    // 2) 不重发语义（kMaxFragmentAttempts=1）：首片失败即整帧失败，
    //    且只计一次 enqueue_fail，不会把一次拥塞放大成多次降档触发。
    //    首片失败后不再尝试续片，时间戳不推进。
    Sink sink2;
    sink2.fail_first_n = 1;
    g_sink = &sink2;
    Packetizer p2(672, fake_alloc, fake_enqueue);
    assert(!p2.emit(frame, sizeof(frame), 5760, 960));
    assert(sink2.enqueue_calls == 1);  // 只发首片，失败即止
    assert(p2.enqueue_fail() == 1 && p2.enqueue_ok() == 0);
    p2.commit();  // 空操作
    assert(sink2.last_timestamp == 0);

    // 3) 全部 enqueue 失败：整帧失败，调用次数等于重发上限。
    Sink sink3;
    sink3.fail_first_n = 100;
    g_sink = &sink3;
    Packetizer p3(672, fake_alloc, fake_enqueue);
    assert(!p3.emit(frame, sizeof(frame), 5760, 960));
    assert(sink3.enqueue_calls == kMaxFragmentAttempts);
    assert(p3.enqueue_fail() == 1 && p3.enqueue_ok() == 0);
    p3.commit();  // 空操作
    assert(sink3.last_timestamp == 0);

    g_sink = nullptr;
    return 0;
}
