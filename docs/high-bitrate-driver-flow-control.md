# 高码率断续的驱动层修复：发送队列水位护栏与 pacing 收敛

适用范围：`codec-l2hc`（L2HC 2.0，24-bit / 96 kHz，640 / 960 kbps）。
现象：三个档位都能协商并实际出帧（编码器输出长度、帧头、读回都正常），但 640 kbps
「一断一断」，960 kbps「完全不能听」。

## 1. 编码器与封包层已排除

- vendor `libl2hcV2.so`：`SetParam` 对 48k/96k × 320/640/960 全部返回 0，`Apply`
  输出精确 400 / 800 / 1200 B（10 ms 帧，100 帧/秒），96k/960k 只比 320k 多约 41% 指令。
- 一帧一包：`b949e8a` 之后编码帧不再由项目切片，超过 peer MTU（约 871 B）时由栈
  `bta_av_data_path` 做 RTP 兼容分片；960 帧 1200 B + 12 B RTP 头 = 2 片。
- 时间戳：只在整帧 emit 成功时由 `Packetizer::commit()` 推进。

## 2. 根因：栈的 28 帧发送队列会整队清空

AOSP 蓝牙栈（`btif_a2dp_source_enqueue_callback`）：

```cpp
if (fixed_queue_length(tx_audio_queue) + frames_n >
    btif_a2dp_source_dynamic_audio_buffer_size /* 默认 28 */) {
    LOG_WARN("TX queue buffer size now=%zu adding=%zu max=%zu", ...);
    tx_queue_dropouts++;
    // osi_free 整队 28 帧 + 清空队列 + 上报 overrun
}
```

一次整队清空 = 28 × 10 ms ≈ 300 ms 音频直接消失，听感就是「断一下」。队列深度的
消费端由 L2CAP（每 cid 5 个包窗口，`L2CA_FlushChannel(GET)` 反馈）和控制器 ACL 配额决定：

- 320 kbps：帧 413 B，1 片，空口余量充足，队列不会涨；
- 640 kbps：帧 813 B，1 片（接近 MTU），重传 / 2.4G 共存时消费端短暂落后，队列涨满
  一次就断一下；
- 960 kbps：帧 1213 B，**每帧 2 片**，每个 tick 的 AVDTP 写请求数量翻倍，写确认又被
  `p_scb->cong` / `a2dp_list`（>3 直接丢包）二次限流，队列几乎持续上涨，30 秒内多次整队
  清空，因此「完全不能使用」。

同时驱动层的 pacing 有放大效应：`due` 单次最多补 4 帧，且 `pacing_clock` 只按实际发出的
帧数推进；一旦某轮因短读 / enqueue 失败少发，欠账会累积，下一次回调把 2~4 帧一次性灌进
队列和 L2CAP 窗口，进一步推高队列。

## 3. 修复（全部在 `l2hc_interface.cpp` / `l2hc_packet.h`）

### 3.0 自适应档 v2：锁 960、必降才降 640、无断音（2027-01-01 重写）

用户需求：自适应档尽量锁 960 kbps，拥塞时先降 640（再降到 320 兜底），
全程无断音/爆音，音质最大化。旧实现（声明掩码最高档起步 + 失败计数降档 +
30 秒零失败 + 60 秒冷却升档）在 FreeClip 2 上永远跑不到 960。

新实现（`abr_evaluate()`，仅 mode 0）：

- **档位表固定 `{960, 640, 320}`**（与 App 界面三档一致）；起流/切换到自适应
  都从 960 起步（`init()` / `set_quality_mode()` / `set_target_kbps()`）。
- **降档触发**（每个发送 tick 评估，~92 次/秒）：
  1. `tx_queue_len >= 20`（水位预警线，硬上限 24 之前——理想情况一次帧都不丢）；
  2. 1 秒窗口内拥塞事件（enqueue 失败 + 护栏丢帧）>= 3。
  每次 960→640→320 逐级，`apply_bitrate()` 在帧边界 live 改码率，耳机无感。
- **升档触发**：队列 <= 6 持续 5 秒且期间无新拥塞 → 升一级；每档最短停留
  3 秒防抖。没有旧版长冷却，拥塞一过尽快回 960。
- 固定档的拥塞避让（3.1 节）只服务 `target_kbps != 0`，两者互不干扰；
  硬上限丢帧护栏全程保留，永不越过栈 28 帧整队清空线。
- 遥测：`l2hc_abr a=<新档 kbps> b=<当时队列深度>`（降/升都打）。
  健康自适应流应长期停在 960，偶发 down/up 对。

### 3.1 固定档位的拥塞避让（2027-01-01 新增，640 稳定性收敛）

2027-01-01 真机遥测（FreeClip 2，96 kHz / 640 kbps，`l2hc_peer_link a=3` 即 3 Mbps EDR）：
pacing、编码耗时、帧形状、栈整队清空（0 次 `TX queue buffer size` 警告）全部健康，
唯一残存断续是一次拥塞突发（Wi-Fi 共存抢占空口）里护栏连续丢 16 帧 ≈ 160 ms 静音。
320 档同突发下队列涨不起来（每帧空口字节只有一半），因此稳。

方案（`congestion_relief_tick()`，固定档 `target_kbps != 0` 且 > 320 时启用）：

- 队列涨到 **20 帧**（硬上限 24 之前）→ `apply_bitrate(320)` 临时降档：
  帧从 813 B 变 413 B，空口消费速率约翻倍，积压在几十 ms 内排空；
- 队列回落到 **≤6** 且安静 **2.5 s**（且避让满 2 s）→ 自动 `apply_bitrate(target)`
  恢复用户选择的固定档位（必定回位，不是 2026-12-19 被回退的永久降档护栏）；
- 恢复后 **15 s 冷却**，期间队列再逼近上限只丢帧不再降档，防止档位来回抖动；
- 硬上限丢帧逻辑全程生效，任何时刻都不会越过栈的 28 帧整队清空线。

遥测：`l2hc_relief_down`（a=降档前的码率, b=触发时队列深度）、
`l2hc_relief_up`（a=恢复的固定档, b=恢复时队列深度）。健康流里这两行应几乎不出现。

驱动层不改变栈，只做「不让栈走到整队清空」的流量控制：

1. **水位护栏**：`set_transmit_queue_length()`（栈在每个 10 ms tick 的 `send_frames()`
   之前调用）记录 `tx_audio_queue` 当前长度。
   - `tx_queue_len + emitted >= 24`（`kTxQueueHardLimit`）：主动丢弃当前帧——
     `Packetizer::skip()` 不分配、不入队，但推进 RTP 时间戳并计数（`skipped_`）。
     耳机看到 10 ms 缺口会做丢帧隐藏，而不是让栈清掉 300 ms；栈的队列永远到不了 28。
     阈值 24 给栈留 4 帧（40 ms）余量。
   - ~~`tx_queue_len >= 6`（`kTxQueueSoftLimit`）：本轮只发 1 帧~~ —— **已回退**。
     本 ROM 的音频 tick 实测只有约 92 次/秒（每约 13 tick 有一个 19 ms 空档），
     RTP 时钟要维持 100 帧/秒必须靠每个被漏掉的 tick 补发第 2 帧；
     压到「1 帧/tick」后 RTP 只有约 92 帧/秒，耳机 jitter buffer 每秒净流失约 8 帧
     （80 ms），几秒内必然抽空，表现为 640 仍周期性断一下。队列堆积只能由硬上限
     （24 帧）丢帧吸收，不能靠牺牲补帧来压。
2. **补帧收敛**：`kMaxDuePerTick` 从 4 降到 2；`pacing_clock` 按
   `emitted + dropped`（已处理的 slot 数）推进，护栏丢弃的帧同样消耗一个 10 ms 槽；
   长停顿重锚时 `pacing_clock` 回退一个 slot，循环末尾统一推进正好落到 `now`。
   **2026-12-20 追加**：`due` 取整由向下取整改为四舍五入（`kPacingRoundNearest = true`），
   19 ms tick 空档的回调会立即补 2 帧，消除周期性 19 ms 帧间隔（见
   `docs/l2hc-fragment-header-and-pacing-fix.md`）。
3. **拥塞统计接入**：新增 `congestion_events() = packets.enqueue_fail() + dropped_frames`，
   自适应档（mode 0）与护栏评估都改用它，否则护栏丢帧对 ABR 不可见。固定档位
   （`kHighTierGuard = false`）仍不自动降档。
4. **遥测**（每 1024 帧一行，`logcat -s CodecInjector`）：
   - `l2hc_peer_link`：`a` 位0=EDR、位1=对端声明 3 Mbps EDR；`b`=stream_mtu。
   - `l2hc_encode_time`：`a`=窗口内平均编码微秒/帧，`b`=最慢一帧。
   - `l2hc_transport`：`a`=本窗口（约 1024 帧）实际发出的帧数（应约 1024 ≈ 100 帧/秒），
     `b`=本窗口护栏主动丢弃的帧数（健康时应为 0）。
   - `l2hc_queue_peak`：`a`=窗口内 `tx_audio_queue` 峰值，`b`=累计主动丢帧数。
   - `l2hc_frame_frags`（2026-12-20 新增）：`a`=最近一帧被栈切出的 AVDTP 分片数、
     `b`=staged 长度（帧长 + 分片数）。每片开头的 L2HC payload 头由 packetizer
     预置，见 `docs/l2hc-fragment-header-and-pacing-fix.md`。
   - 原有 `pacing`、`l2hc_frame_shape`、`l2hc_emit_error`、`l2hc_bitrate` 保留。

## 4. 真机判读

- `l2hc_transport` 的 `a` 明显小于 1024：tick 漏拍或编码/入队跟不上，RTP 时钟在流失，
  耳机 jitter buffer 迟早抽空；`b` 增长说明队列撞到 24 帧硬上限，链路吞吐不足。
- `l2hc_queue_peak` 的 `a` 长期贴近 24 且有 `b` 增长：链路/控制器吞吐确实低于码率，
  此时是丢 10 ms 帧保持连续，而不是 300 ms 静默；若 `l2hc_peer_link` 位1=0，说明
  链路只有 2 Mbps EDR，960 kbps（约 75% 占空比）在重传下没有余量，属于硬件上限。
- `l2hc_encode_time` 的 `b` 接近 10000：编码逼近 10 ms 预算，会推高迟到 tick 与补帧。
- 队列峰值低（`a` 远小于 24）但仍有断续：检查 AOSP 日志
  `TX queue buffer size now=`、`Dropped media packet; congested`、
  `ignore AVDT_SCB_API_WRITE_REQ_EVT`、`UNDERFLOW: ONLY READ`。
- 正常运行应看到：`pacing` 的 `a` 多数为 1、`catchup` 很小；`l2hc_frame_shape`
  640 档约 800 B、960 档约 1200 B 且包数恒为 1；`l2hc_transport` 的 `a≈1024`、`b=0`；
  `l2hc_queue_peak` 的 `b` 不增长。

## 5. 测试

`codec-l2hc/src/test/cpp/l2hc_packet_test.cpp` 新增第 5 组断言：`skip()` 不调用 enqueue、
`skipped()` 递增、`last_frame_bytes()/last_packet_count()` 保持上一次真实发帧值、
`commit()` 在 `skip()` 后为空操作、下一次 `emit()` 的 RTP 时间戳精确前进一个帧长
（960 采样）、`reset()` 清零计数。
