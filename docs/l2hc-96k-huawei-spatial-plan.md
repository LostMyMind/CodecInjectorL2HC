# L2HC 24-bit/96 kHz 高码率稳定性 + 华为原版空间音效：实施方案

> 基准：`main` @ `557078f`（upstream 1.0.7，2026-12-15）。
> 本文先落盘、后动代码，遵守 `TODO.md`「不可违反的项目约定」：
> 单变量改动 + 编译期开关、不改 SSC/AAC-ELD、不用设备白名单、真机耳朵 + `dumpsys audio` 才算验收。

## 0. 结论摘要（先读这段）

1. **96 kHz / 640 / 960 kbps 的"不稳"不是单一 bug，而是四个独立薄弱点叠加**：
   - 固定 640/960 档完全不走 ABR，ACL 一拥塞就持续丢帧；
   - `Packetizer::emit()` 把 enqueue 失败计入计数却照常推进 RTP 时间戳，丢片变成不可逆的音频空洞；
   - `kMaxFrameBytes = 1400` 对 960 kbps 的 10 ms 帧（1200 B）余量只有 200 B；
   - `vendor_configure()` 在 `kVendorValidationOn = false` 下可能静默失败（桩函数返回 0），模块却报告成功。
   四项分别修，各带开关。

2. **"华为原版的空间音效"有两种，只有一种在这台小米上可达**：
   - **高清空间音频**：华为自研渲染引擎在**手机端**跑，需 HarmonyOS 4+ 华为手机，本项目无法移植（闭源引擎 + Audio Vivid 码流）。
   - **独立空间音频 / Unlimited spatial audio**：渲染在**耳机端**（Kirin A2/A3 本地算力），任何 Android/iOS 手机都能用，由「华为智慧音频 App」下发开关命令开启；支持头动跟踪（耳机自己的六轴传感器）。**这才是本项目应接入的"华为原版"**。
   - 好消息：当前 `codec-l2hc` 的 PCM **不经过**本模块的 Dolby 阶段（`port::spatial().process()` 只在 SSC/AAC-ELD 调用），所以耳机端渲染不会被二次处理；只要把开关命令发出去即可。
   - 坏消息：该开关命令的字节序列**未被任何公开项目建模**（HyperEars/OpenFreebuds 只公开了电量 `01 08` 和 ANC `2B 04/2A/03`）。因此实现为「可配置的 Hiecho 帧注入 + 透传模式」，默认关闭，命令由用户抓包后填入，绝不猜字节。

3. **验证边界**：静态检查与 host 单测只能证明"不回归协议解析/封包"。96k 高码率是否稳定、华为空间音效是否真的响，**必须真机耳朵 + `dumpsys audio` 的 `deviceIds`（非 `[3]`）+ `state=STARTED`**，本方案不把离线测试当验收。

---

## 1. 高码率稳定性：逐项定位与改法

所有改动都在 `codec-l2hc/`，不改 `core/`、`codec-ssc/`、`codec-aeld/`。
每项一个 `constexpr bool` 开关，`false` 即回到当前 main 的行为。

### S1. 固定高档位也加 ACL 拥塞护栏

- **现状**：`l2hc_interface.cpp::abr_evaluate()` 第 217 行 `if (mode != 0) return;`
  → 选 640/960 时 `enqueue_fail` 只增不处理，ACL 拥塞时连续丢片，表现为"卡/爆音"。
- **改法**：新增 `kHighTierGuard = true`。
  - 固定档位若 kbps ≥ 528，启用一条**护栏阶梯**：`[选中档, 320]`（不跨过耳机声明档以下）。
  - 触发条件比自适应更保守：`kAbrDownFails * 2` 次失败/秒才降，降档后 90 秒不允许再升；
  - 一旦降档，保持在该档直到**本次会话结束**（避免高档位来回震荡）；下次 `init()` 重新从用户选的档开始。
  - 用户选 320 及以下档位时行为完全不变。
- **验收**：选 960 档、96 kHz，播放 5 分钟；logcat 出现 `l2hc_guard_down 960->320` 时耳朵不应出现长空洞；`deviceIds` 仍为蓝牙。

### S2. enqueue 失败不再推进 RTP 时间戳

- **现状**：`l2hc_packet.cpp::emit()` 任一分片 enqueue 失败只 `++enqueue_fail_`，循环继续、
  末尾 `timestamp_ += frame_samples`。对方按时间戳继续播，丢掉的分片成为静音洞。
- **改法**：新增 `kMaxFragmentAttempts = 3`（首次 + 2 次重发，设为 1 即回退基线）。
  - 单个分片 enqueue 失败时，**重发该分片最多 2 次**（同一 timestamp、同一首片/续片头）；
    包所有权归 enqueue 回调（成功失败都一样），每次重发都重新分配缓冲，绝不复用已交出的指针；
  - 重发仍失败才整帧失败；`emit()` 不再推进时间戳，改为调用方在整帧成功后 `commit()`，
    避免 RTP 时钟推到未送达的音频上。
  - 注意：重发分片可能与栈的重传并存；若真机出现重复音频则把常量改为 1 回退。
- **验收**：弱信号环境下 logcat 的 `l2hc_emit_error` 减少；耳朵无周期性"咔"。

### S3. 编码帧缓冲余量

- **现状**：`l2hc_packet.h::kMaxFrameBytes = 1400`；960 kbps @ 10 ms = 1200 B，
  加上 vendor 可能的头开销余量很小；`vendor_encode()` 返回 >capacity 即 `-1` → 永久 `faulted`。
- **改法**：新增 `constexpr size_t kMaxFrameBytes = 2048`（直接改常量，无开关；纯扩容，
  对低码率无行为变化）。`kBufferBytes = 0x1010` 的 payload 上限约 4050 B，2048 仍安全。
- **验收**：host 静态断言 `960 kbps 帧 <= kMaxFrameBytes`；真机 960 档不再是"几秒后静音"。

### S4. vendor 配置写后读回校验

- **现状**：`l2hc_vendor.cpp`：开关 `kVendorValidationOn = false` 时，缺符号用桩、Init/SetParam 失败被吞；
  `vendor_configure()` 只要走到末尾就 `info("l2hc_vendor_config")` 并让调用方认为成功。
  96k + 640/960 这类组合最容易被库拒绝 → 编码器其实没换码率，线上仍跑旧值。
- **改法**：新增 `kVendorConfigReadback = true`（与 `kVendorValidationOn` 独立，不动符号加载策略）。
  - `vendor_configure()` 调 `set_param` 后再 `get_param` 一次，逐字段比对 rate/bits/channels/frame/bitrate；
  - 不一致：`info("l2hc_vendor_mismatch", want, got)` 并返回 false，让 `init()` 走 cleanup 而不半吊子起流；
  - 桩函数（`stub_param`）场景读回必然不一致 → 会拒绝起流，这正是期望（避免无声）。
- **验收**：`l2hc_vendor_config rate=96000 bitrate=960` 后紧跟 readback 一致日志；
  移走/替换 so 时优雅跳过而不是"连上没声"。

### S5. 首连采样率抖动（本轮不做，保留为后续单变量实验）

- **现状**：`l2hc_codec_state.cpp::requested_rate_for()` 在 `request=0` 时用 `preferred_rate_hz`；
  Java `registerQuality()` 已在蓝牙 feature 初始化时从 device-protected Prefs 恢复并调用
  `nativeSetRateHz()`，早于任何 codec 回调。因此跨重连的偏好已经生效。
- **本轮不改的原因**：首次安装时本来就没有偏好；从蓝牙进程写 `persist.*` 系统属性受 SELinux
  属性上下文限制，可能静默失败，作为默认改动风险大于收益。若真机仍见 `correct_hz`，
  另起单变量实验（例如让 Java 在注册监听器前同步读 Prefs），不混入本次稳定性提交。

> 不改的项：CIE 仍宣告对方掩码（S1/S2/S4 已能覆盖高码率稳定性）；
> 不写死设备地址/型号；不动 A2DP SEP framing（`0C 00`）；不动 `spatializer-zn`。

---

## 2. 华为原版空间音效：可达目标与实现

### 2.1 目标定义

"原版空间音效"= **耳机端渲染的华为独立空间音频**（含耳机六轴头动跟踪）。
在本项目中做到：

- 用户在华为智慧音频 App（或抓包得到的命令）开启后，L2HC 码流**原样透传**到耳机，
  模块不叠加 Dolby、不改双声道内容；（当前 L2HC 已天然满足，显式固化防止将来被改坏）
- 提供一条**可配置**的 Hiecho 命令注入通道：用户抓到"开启空间音频"那一帧后，
  填入属性即可由本模块在每次 A2DP START 后重发，无需每次开 App；
- 默认全关，绝不猜命令字节。

### 2.2 为什么不能"直接调用华为音效库"

- 高清空间音频的渲染引擎是华为手机私有实现（AudioAccessoryManager / 音频管家 + Audio Vivid 码流），
  小米 HyperOS 上没有、也无法合法打包进本 GPL 项目；
- 独立空间音频的开关命令**已有开源实测向量**：HuaweiPods / EncoDeck 把
  `2BB4` feature `18` 的三态帧逐字节公开，并与华为智慧音频 App 的操作回读对齐：
  `5A0009002BB401011802010060ED`（关）、`...0170CC`（头部跟踪）、`...0240AF`（固定）。
  HyperEars / OpenFreebuds 只覆盖电量/ANC，但 HuaweiPods 系列确实建模了空间音频。
- 因此本项目采用上述**已验证向量**，不再让用户自己抓包填帧；但必须遵守两点：
  ① 写完要回读 `2B B4 01 01 18 02 01 [mode]` 确认，ACK 不算成功；
  ② 只支持「独立空间音频」机型（FreeClip 2 / FreeBuds 7i / FreeBuds Pro 5 等）
     在非华为手机上产生耳机端头随动效果；「高清空间音频」机型写成功也不会有该效果。

### 2.3 实现

新增 `codec-l2hc/src/main/cpp/l2hc_spatial.cpp/.h`，由 `l2hc_codec.cpp::bind_encoder()` 调用 `install()`：

- 配置项（系统属性，全部 `persist.` 前缀，重启保留；蓝牙进程可读）：

  | 属性 | 值 | 含义 |
  |---|---|---|
  | `persist.codecinjector.l2hc.spatial.mode` | `0`(默认)/`1`/`2` | 0=不干预；1=只透传（禁 Dolby + 不动码流）；2=透传 + 每次会话 init 后重发命令帧 |
  | `persist.codecinjector.l2hc.spatial.frame` | 十六进制字符串（≤256 B） | 用户抓包得到的完整 Hiecho 请求帧，如 `3F0A01...<crc>` |

- 帧发送复用现有 `l2c_echo_hook.cpp::send_request()` 所需的 `send_peer_req` + `find_lcb_by_bd`，
  在 `l2c_echo_hook.h` 暴露 `bool send_raw_frame(const uint8_t* frame, size_t len)`：
  地址取最近一次完成 audio-SDP 的链路（`State::recent_bd()`），没有已建立链路就静默跳过。
  只在此模块调用，SSC/AAC-ELD 路径不触碰。Hiecho 是独立的 L2CAP 控制通道，
  与 AVDTP 媒体 START 不共用时序窗口，因此会话 init 后立即发送即可，不需要额外延迟线程。
- 解析十六进制帧后校验：首字节必须是 `0x3F`（Hiecho 请求），长度 ≥5，CRC 由用户提供不再重算；
  非法帧拒绝发送并 `info("l2hc_spatial_bad_frame")`。
- 透传：调用 `port::spatial().set_enabled(false)`（core 已有接口）；下次 L2HC codec 起流都会强制关，
  防止系统 Spatializer 与本模块的 Dolby 叠加。**只在 mode>=1 时执行**。
- 所有路径 try/catch 风格：属性读不到、帧为空、LCB 尚未建立都静默跳过，绝不影响正常 L2HC 出声。

### 2.4 用户如何抓到那一帧（写进 README）

1. 华为手机 + FreeClip 2 + 华为智慧音频 App，开 `adb shell btsnoop` 或用 `btsnoop_hci.log`；
2. 在 App 里点开/关闭"空间音频"，对比两次操作的 Hiecho L2CAP（0x3F 开头）帧差异；
3. 取"开启"方向的那一帧（请求帧，非 `0xF3` 应答），转成 hex 写入上述属性；
4. 小米手机上把 `mode` 设为 `2`，重连耳机，耳朵验证。

> 若抓不到（例如命令走 BLE GATT 而非 Hiecho），本方案只能提供透传模式（mode=1），
> 用户仍需用华为智慧音频 App 在配对过的华为设备上开启一次（部分耳机会记住设置）。

---

## 3. 单变量开关一览

| 开关 | 位置 | 默认 | false 行为 |
|---|---|---|---|
| `kHighTierGuard` | `l2hc_interface.cpp` | true | 固定 640/960 不做降档，等于当前 main |
| `kMaxFragmentAttempts` | `l2hc_packet.h` | 3 | 设为 1 = 分片失败即计数、时间戳照推，等于当前 main |
| `kVendorConfigReadback` | `l2hc_vendor.cpp` | true | 配置后不读回，等于当前 main |
| `kMaxFrameBytes` | `l2hc_packet.h` | 2048 | 1400（改常量回退） |
| spatial `mode` 属性 | `l2hc_spatial.cpp` | 0 | 0 = 完全不介入 |

> S5（首连采样率抖动）本轮未改，理由见 §1。

## 4. 验收顺序（一次只改一项）

1. `kMaxFragmentAttempts=1`（其余保持默认）→ 48k/320 基线不回归；
2. 逐项打开 → 96k/640、96k/960 各听 5 分钟，`deviceIds` 蓝牙 + `state=STARTED`；
3. 最后开 spatial mode=1 → 确认双端都不叠加 Dolby；mode=2 → 只在抓到真帧后测；
4. SSC/AAC-ELD 三条路径（冷启、物理重连、切码率）各跑一遍，logcat 无 `l2hc_guard` / `l2hc_spatial` 打点。

## 5. 明确不做

- 不打包/反编译华为私有音效库；不硬编码未经验证的空间音频命令字节。
- 不改 `core/` 的公共 hook、不改 SSC/AAC-ELD 的任何文件。
- 不用设备地址/型号白名单。
- 不把 host 单测或静态差分当真机验收。
