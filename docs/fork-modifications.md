# 本仓库改动明细（fork modifications）

## 来源声明

本仓库是 [LostMyMind/CodecInjectorL2HC](https://github.com/LostMyMind/CodecInjectorL2HC) 的修改分支（fork），
基于上游 **1.0.7 时期**（2026-12-18，基线提交 `557078f`）的代码修改而来。

- 下文列出的全部改动均由本仓库作者独立完成、独立真机验证，**与上游项目无关**；
  上游未参与、未审核，其当前版本也不包含这些改动。
- 本仓库所有提交只推送到本 fork 的 `l2hc-96k-spatial` 分支。
- 按 GPL-3.0 要求，本仓库完整保留上游的原始版权声明（见根目录 LICENSE 与
  THIRD_PARTY_NOTICES.md），并在其基础上以同一许可证发布后续修改。

## 版本演进一览

| 版本 | 日期 | 主题 |
|---|---|---|
| 1.0.8 (133) | 2026-12-21 | L2HC 96k 加固收尾、独立 App、切换自动恢复、改名 |
| 1.0.9 (134) | 2026-12-21 | AAC 切换优先级修复 |
| 1.0.10 (135) | 2026-12-21 | MIUI reconfig gate 指令扫描定位 |
| 1.0.11 (136) | 2026-12-22 | 分片续片头 + pacing 平滑 |
| 1.0.12 (137) | 2027-01-01 | 固定档瞬态拥塞避让 |
| 1.0.13 (138) | 2027-01-01 | 自适应码率 v2 |
| 1.0.14 (139) | 2027-01-01 | 场景混响引擎 |
| 1.0.15 (140) | 2027-01-01 | 混响湿声定标修复 |
| 1.0.16 (141) | 2027-01-01 | 场景对比度加强 + RMS 遥测 |

1.0.8 之前的 fork 提交（2026-12-18 ~ 12-19）包含：一帧一 AVDTP 包、瞬时 enqueue 失败
跳帧、发送队列水位流控、vendor 读回仅诊断（解除码率锁 320）、广播身份修复、
独立 App 初版（码率/采样率/位深 UI、推流状态、华为 SPP 空间音效与头姿）——均并入
1.0.8 一并发布。

## 按主题的改动清单

### 1. L2HC 高码率稳定性（96 kHz · 320/640/960 kbps）

- **一帧一包**：一个编码帧只交一个 AVDTP 媒体包，超 MTU 由栈做 RTP 兼容分片；
  修复 640 断续、960 无声的根因。
- **分片续片头预置**：栈切片不给续片补 L2HC payload 头，960 帧 1200 B 切 2 片后
  尾段错位表现为「右耳电流声」。`Packetizer::emit()` 按栈的 `stream_mtu` 预置每片头，
  一帧仍只入队一个 `BT_HDR`。
- **驱动层流控**：水位护栏（队列 ≥24 帧丢当前帧，RTP 时间戳照常推进，耳机做丢帧隐藏）；
  保留每 tick 最多补 2 帧的补帧能力（本机音频 tick ≈92 Hz，必须补帧才能维持 100 帧/秒）；
  删除会掉产速的软限流。
- **瞬时故障只跳帧**：enqueue 失败跳过该帧继续，不再把整条流永久静音。
- **vendor 读回仅诊断**：华为 so 读回内部量化值（请求 960 读到 720/640），严格比对
  会把码率锁死 320——改为读回只显示为「Codec 内部码率」。
- 遥测：`l2hc_transport`（10s 窗口发出帧数/主动丢帧）、`l2hc_queue_peak`、
  `l2hc_frame_frags`、`l2hc_encode_time`、`l2hc_peer_link`。
- 真机结论：960 长稳占空比 ≈95%，主动丢帧 0。

### 2. 编解码切换自愈（L2HC ↔ AAC）

- **AAC 偏好优先级修复**：AAC 需 priority > 1200000（L2HC 槽位优先级）才能切过去，
  切换期间临时 `nativeSetL2hcSelectable(false)` 禁用 L2HC 选择。
- **MIUI reconfig gate 旁路**：MIUI 私有分支在 reconfig 后跳过 `startSession()`，
  表现为切换后无声。hook `is_aidl_enabled()` 在该调用点返回 false，把流程推回
  AOSP 会话重建路径。
- **指令扫描定位 gate**：ROM 更新后 gate 调用点地址漂移（旧硬编码 `0x6ada30` 失效，
  实际为 `0x6adc4c`）。改为 `dl_iterate_phdr` 扫描可执行段全部 BL→`is_aidl_enabled`
  调用点，按调用后指令形状（tbz/adrp/ldrb 组合）自动识别，静态地址仅作兜底。
- **切换后 1.5 s 复核**：用真实 AVDT 成功写时间（`port::write_ok_count()` /
  `ms_since_last_write()`，hook AVDT_WriteReqOpt 记 CLOCK_MONOTONIC）判断切换是否
  成功，失败才物理重连并重新下发偏好——不依赖会误报的 `isA2dpPlaying`。

### 3. 码率策略（自适应 v2 + 固定档避让）

- **自适应 v2（v1.0.13）**：档位表 {960, 640, 320}，**一律锁 960 起步**（旧逻辑跟随
  耳机声明的 320，浪费能力）。降档条件：发送队列 ≥20 帧或 1 s 内拥塞计数 ≥3，逐级；
  升档条件：队列 ≤6 且安静 5 s，逐级；每档最短停留 3 s，无长冷却——目标是音质最大化
  且全程无断音爆音。
- **固定档瞬态拥塞避让（v1.0.12）**：固定档不永久降档；队列 ≥20 帧临时切 320 排空，
  排空且安静 2.5 s 自动恢复，15 s 冷却。日志 `l2hc_relief_down/up`。

### 4. L2HC 手机端空间音效 + 场景混响

- L2HC 会话（空间模式 1/2）启动手机端 Dolby Spatializer 阶段（`port::spatial()`），
  PCM 解 Q8.23 → Dolby 渲染 → 场景混响 → 压回 24-bit 交 vendor 编码器；关闭时零开销。
- 头姿：App 从耳机 `43/88`+`43/89` 读 IMU，经 `PoseLink` 实时写入蓝牙进程驱动渲染。
- **场景混响（v1.0.14~16）**：Freeverb 拓扑立体声引擎（每声道 8 comb + 4 allpass，
  L/R 独立状态、denormal 防冻结、每 comb 自带左右延迟），插在 Dolby 之后、编码之前。
  四场景四维度单调拉开：RT60 ≈0.5/1.5/2.3 s、阻尼 0.70/0.50/0.22、宽度 0.3/1.2/1.9 ms、
  预延迟 4/14/22 ms；湿声约 -18~-26 dB。`scene=0` 直通零开销。
- **湿声 RMS 遥测**（v1.0.16）：`l2hc_scene_rms a=干 b=湿`（毫级 RMS，每 256 帧），
  换算 `20·log10(b/a)` 即湿/干 dB 比，日志即可核对混响电平。
- 混响在编码路径内，**与码率档无关**：自适应/320/640/960 任意档下场景区别一致。

### 5. 独立控制 App（Simple FreeClip2 L2HC）

- 一页完成：码率（自适应/320/640/960）、采样率、位深、codec 切换、空间音效三态、
  场景音效；状态卡显示「请求码率 / 编码器实际码率 / Codec 内部码率 / 推流状态（距上次
  出帧毫秒）/ 帧形状（压缩长度 × 栈分片数）」。
- 广播通路：App → `ACTION_SPATIAL_SET` 等广播 → L2hcFeature（`getSentFromPackage`
  身份校验，shell 无法直发）→ native。设置持久化在蓝牙进程 DP 存储，重启自动恢复。
- App 不需要常驻后台；LSPosed 静态作用域模块本体不打开 App 也生效（见
  `docs/lsp-module-behavior.md`）。

### 6. AAC 链路的华为原版空间音效

- 头部跟踪/固定模式经 App 切到 AAC 后走**华为原版**耳机端渲染 + 耳机 IMU 头追
  （SPP 写 `0x18` 三态帧与场景帧、回读确认）；三态帧与 HuaweiPods 开源实现抓包向量
  逐字节核对，含字节级回归测试。
- 保留纠错：`2BB4 feature 0x0B` 是来电头动控制，与空间音频无关，不再发送。

## 涉及的关键文件

| 文件 | 改动 |
|---|---|
| `codec-l2hc/src/main/cpp/l2hc_interface.cpp` | 流控、ABR v2、拥塞避让、空间化管线接入 |
| `codec-l2hc/src/main/cpp/l2hc_spatial.cpp/.h` | **新增**：场景混响引擎 |
| `core/src/main/cpp/stack.cpp` | gate 指令扫描、AVDT 写时间戳、一帧一包相关 |
| `codec-l2hc/src/main/java/.../L2hcFeature.java` | 切换状态机、空间模式/场景广播、持久化恢复 |
| `app/src/main/java/.../MainActivity.java` | 独立 App 全部界面与状态卡 |
| `docs/` | 各项修复的根因分析与验证记录 |

## 相关文档索引

- `docs/packet-fragmentation-and-spatial-reassert-fix.md` — 一帧一包、分片头、瞬时故障
- `docs/high-bitrate-driver-flow-control.md` — 流控 + 拥塞避让 + ABR v2
- `docs/l2hc-fragment-header-and-pacing-fix.md` — 分片续片头与 pacing
- `docs/codec-switch-auto-recover.md` — 切换自愈与 gate 扫描
- `docs/bitrate-locked-320-fix.md` — 码率锁 320 根因
- `docs/huawei-native-spatial.md` — 华为原版空间音效 + 场景混响
- `docs/lsp-module-behavior.md` — 模块与 App 的职责边界
