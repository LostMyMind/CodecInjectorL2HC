// 作者：WorkBuddy
// L2HC 封包层的主机测试：一帧一包、时间戳提交语义、高码率帧容量。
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

    // 1) 健康链路：一帧一包，MTU 672 时 1200 B 也只 enqueue 一个 BT_HDR，
    //    由栈按 stream_mtu 做 RTP 兼容分片（PR-FULL 真机已证实栈会 re-fragment）。
    //    effective_frame_size() 用的 capacity() 仍是 mtu-13，不能随封包策略变化。
    Sink sink1;
    g_sink = &sink1;
    Packetizer p1(672, fake_alloc, fake_enqueue);
    assert(p1.capacity() > 0 && p1.capacity() < 1200);
    assert(p1.frame_capacity() >= 1200);
    assert(p1.emit(frame, sizeof(frame), 5760, 960));
    assert(sink1.enqueue_calls == 1);
    assert(sink1.sent_bytes == 1200);
    assert(sink1.first_header == 0x01);
    assert(p1.enqueue_ok() == 1 && p1.enqueue_fail() == 0);
    assert(p1.last_packet_count() == 1 && p1.last_frame_bytes() == 1200);
    // emit() 不推进时间戳，必须显式 commit()。
    assert(sink1.last_timestamp == 0);
    p1.commit();
    assert(p1.emit(frame, 4, 5760, 960));
    assert(sink1.last_timestamp == 960);

    // 2) 不重发语义（kMaxFragmentAttempts=1）：首包 enqueue 失败即整帧失败，
    //    且只计一次 enqueue_fail，不会把一次拥塞放大成多次降档触发。
    //    本次不推进时间戳，下一帧仍按同一时刻发送，避免不可逆静音洞。
    Sink sink2;
    sink2.fail_first_n = 1;
    g_sink = &sink2;
    Packetizer p2(672, fake_alloc, fake_enqueue);
    assert(!p2.emit(frame, sizeof(frame), 5760, 960));
    assert(sink2.enqueue_calls == 1);
    assert(p2.enqueue_fail() == 1 && p2.enqueue_ok() == 0);
    assert(p2.last_packet_count() == 0);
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

    // 4) 超过一包缓冲上限的帧必须整帧拒绝，且绝不能推进 RTP 时钟。
    Sink sink4;
    g_sink = &sink4;
    Packetizer p4(672, fake_alloc, fake_enqueue);
    assert(p4.frame_capacity() < 4096);
    uint8_t huge[kMaxFrameBytes + 16];
    memset(huge, 0x5a, sizeof(huge));
    assert(!p4.emit(huge, sizeof(huge), 5760, 960));
    assert(sink4.enqueue_calls == 0);

    // 5) 水位护栏主动丢弃（skip）：不分配、不入队，但推进 RTP 时间戳并计数；
    //    最近一帧诊断值保持上一次真正发出的帧不变；skip 后 commit 是空操作。
    Sink sink5;
    g_sink = &sink5;
    Packetizer p5(672, fake_alloc, fake_enqueue);
    assert(p5.emit(frame, sizeof(frame), 5760, 960));
    p5.commit();
    assert(sink5.enqueue_calls == 1 && sink5.last_timestamp == 0);
    p5.skip(960);
    assert(sink5.enqueue_calls == 1);  // 未再入队
    assert(p5.skipped() == 1);
    assert(p5.last_frame_bytes() == 1200);
    assert(p5.last_packet_count() == 1);
    p5.commit();  // pending_samples_ 已清零：时间戳不再重复推进
    assert(p5.emit(frame, 4, 5760, 960));
    // 第一帧 commit 后时钟=960，skip 再推进 960 -> 下一帧时间戳 1920：
    // 丢弃的那一帧同样占了一个 10 ms 时间槽。
    assert(sink5.last_timestamp == 1920);
    assert(sink5.enqueue_calls == 2);
    p5.reset();
    assert(p5.skipped() == 0);

    g_sink = nullptr;
    return 0;
}
