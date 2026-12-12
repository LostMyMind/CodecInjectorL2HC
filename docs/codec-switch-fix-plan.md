# 修复方案：AAC → L2HC 切换后耳机无声（AVDTP 流不开）

> 状态：**方案已定型，代码未实施**。  
> 分支 `fix` @ `20f89ac` + 未提交的 `core/src/main/cpp/stack.cpp` 改动。  
> 设备：小米 17 Pro Max（2509FPN0BC / Android 17 / HyperOS 4），`ed35afed`。  
> 耳机：HUAWEI FreeClip 2（`C0:E5:79:96:5D:32`）。

---

## 1. 现象

| **路径**                    | 结果                                             |
| ------------------------- | ---------------------------------------------- |
| **直连 L2HC（首次协商就选中 L2HC）** | ✅ 正常：编码器在跑、`AVDT_WriteReq` 持续返回 0、码流与参考抓包逐字节一致 |
| AAC → L2HC（手动切或自动升档）      | ❌ **耳机无声，手机（扬声器）出声**                           |

触发面变大的原因：修复「耳机能力块」后 L2HC 匹配变慢，耳机常先协商成 AAC，  
再在几秒内升档到 L2HC —— 于是这条**一直存在但很少被走到**的路径被高频暴露。

---

## 2. 根因（已被设备日志双向证实）

**不在 L2HC 的技术实现、注入实现或参数上。** 两条路径下 L2HC 侧完全相同：

```
l2hc_vendor_config  48000 / 320      （采样率 / 码率）
l2hc_encoder_init   48000 / 480      （采样率 / 每帧采样数）
l2hc_encoder_bitrate 320  / 352      （码率 kbps / 掩码 0x0160）
SET_CONFIGURATION CIE  FF FF 7D 02 00 00 37 4C 02 04 01 60 00
```

坏的是 **AVDTP 流的生命周期**：切换后流停在 `Opened`，`AVDT_WriteReq` 再也不会被调用 ——  
编码器根本没机会发包，于是播放回落扬声器。

### 2.1 ROM 与 AOSP 的分叉（决定性）

AOSP（`system/btif/src/btif_av.cc`）：

```cpp
log::info("Peer {} : Reconfig done - calling startSession() to audio HAL", ...);
btif_a2dp_source_start_session(peer_.PeerAddress(), std::move(peer_ready_promise));
```

本 ROM（同文件 `:2990`）：

```
Reconfig done - Ignore calling startSession(), just update codec to audio HAL
```

ROM 跳过的正是 `StartRequest → bta_av_do_start → AVDT_StartReq` 这条  
**「重新开流」链路的唯一来源**。ROM 里两条字符串同时存在（`0x2bc48` "calling"、  
`0x9eeda` "Ignore"），说明该分支是有条件的。

### 2.2 HAL 配置投递的两条路

|        | 会话**不存在**时                                                                 | 会话**已存在**时                                                                                                                       |
| ------ | -------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------- |
| 栈侧入口   | `UpdateAudioConfig`                                                        | `updateAudioConfiguration` / `ReportAudioConfigChanged`                                                                          |
| 栈侧日志   | `UpdateAudioConfig: BluetoothAudioHal session has not started` → **配置进缓存** | 就地更新活会话                                                                                                                          |
| 新会话建立时 | `UpdateAudioConfig - audio_config_tag=pcmConfig` → **HAL 接受**              | —                                                                                                                                |
| HAL 结果 | ✅ 接受                                                                       | ❌ `E/BTAudioSessionAidl: ReportAudioConfigChanged invalid non-a2dpConfig type for SessionType = A2DP_SOFTWARE_ENCODING_DATAPATH` |

**直连能好，正是因为它不经过 reconfig**：会话尚不存在 → 配置进缓存 → 新会话建立时补发 → HAL 接受。  
**切换会坏，正是因为会话还活着** → 走「就地更新」→ ROM 的 HAL 对软件编码通路只收 `a2dpConfig` → 拒。

### 2.3 两条路径对照（设备实测）

|         | 直连 L2HC                                                                       | AAC→L2HC 切换                                                           |
| ------- | ----------------------------------------------------------------------------- | --------------------------------------------------------------------- |
| 栈路径     | `btif_a2dp_source_restart_session` → `A2dpEncoding::init()` → `start_session` | 只有 `setup_codec`                                                      |
| AIDL    | `setup_codec: Switching BluetoothAudio HAL to Software`                       | `setup_codec: is_audio_share_mode false` → `updateAudioConfiguration` |
| HAL 报错  | 无                                                                             | `ReportAudioConfigChanged invalid non-a2dpConfig type`                |
| 开流      | provider `startSession` → `StartRequest` → `AVDT_StartReq` ✅                  | **全都没有** ❌                                                            |
| L2HC 参数 | 48000/480、320、0x0160                                                          | **完全相同**                                                              |

### 2.4 AVDTP 状态机落点

```
BTA_AvReconfig(suspend=true) → AVDT_SuspendReq → AVDT_ReconfigReq
    → STR_OPEN_OK（state 4 RCFG → 3 OPEN）→ BTA_AV_RECONFIG_EVT
    → ROM 走私有分支，止步于此
```

流停在 `Opened`，没有 `StartRequest` → `bta_av_do_start` → `AVDT_StartReq` → 写路径永久冻结。

---

## 3. 已排除的假设

| # | 假设                            | 排除依据                                                                                                                                                                                       |
| - | ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 1 | L2HC 参数 / 码流问题                | 两条路径参数逐项相同，且直连 L2HC 已验证正常                                                                                                                                                                  |
| 2 | `end_session` + 重建 HAL 会话能解决  | mode 0/1：provider 收到 `startSession`，但栈侧 transport 随 `end_session` 一起销毁 → 无 `StartRequest`                                                                                                  |
| 3 | 只重建不结束                        | mode 2：ROM 的 `start_session()` 开头有 `if (session_ == provider) return;` 短路 → provider 连 `startSession` 都收不到                                                                                 |
| 4 | 强制 `start_session_internal()` | mode 3：provider 侧仍没收到 `startSession`                                                                                                                                                       |
| 5 | 补发 `AVDT_StartReq` 即可         | mode 4：`AVDT_StartReq` 返回 0（`avdtp_resumed a=9`），**对端确实回了** `bta_av_start_ok` → `BTA_AV_START_EVT status=0` → `state=Started`；**但紧接着** `BTIF_AV_SUSPEND_STREAM_REQ_EVT(0x1e)`（出现 6 次）把流又挂起 |
| 6 | SSC 的处理方式可直接抄                 | SSC 只在自身内部切采样率（48k↔96k），**从不切换 codec 身份**；codec 由 native 槽位优先级在首次协商时选定。可复用的只是「用 native 槽位优先级在首次协商时选定 codec」这一思路                                                                            |
| 7 | 「切到标准 codec 也一样坏」             | **该对照实验无效**：L2HC 槽位优先级 1200000 > `CODEC_PRIORITY_HIGHEST`(1000000)，栈每次重新选中的仍是 L2HC（`Current Codec` 全程 L2HC、`l2hc_encoder_init` 每次重跑）。实验只证明了「**任何 reconfig 都会冻结写路径**」，没证明标准 codec 切换也坏      |

---

## 4. 修复方案

方案由**两个必须同时成立的修复**组成。A 修「配置送不到 HAL」，B 修「流不开」。

### A（主方案）让 PCM 配置走「缓存 → 新会话补发」这条路

> ⚠️ **前置条件（2026-12-11 11:2x 复审补充）**：A 方案有一个尚未验证、  
> 且**失败概率很高**的前提 —— **重建 HAL 会话会不会把 PCM 链路打断**。  
> 见 §4.5 与 §5-Q6。**在这个前提被实测证伪之前，不要按本文实现 A。**

**关键点：重建 HAL 会话必须发生在 ROM 的 `setup_codec` *之前*，而不是之后。**

当前代码的顺序是反的：

```cpp
// 现状（core/src/main/cpp/stack.cpp）
bool observe_setup_codec(const void* config) {
    bool result = ROM_setup_codec(config);      // ← 先调用 ROM：会话还活着 → 走「就地更新」→ HAL 拒绝
    ...
    observe_end_session();                       // ← 后结束会话：已经晚了
    observe_start_session();
}
```

改成：

```cpp
bool observe_setup_codec(const void* config) {
    // 1) 先结束 HAL 会话 → 之后 ROM 的 setup_codec 找不到活会话，
    //    PCM 配置才会进缓存，而不是就地更新一个活着的软件会话。
    // 2) 再调 ROM 的 setup_codec（配置进缓存）。
    // 3) 延迟重建会话 → 新会话建立时缓存配置被补发 → HAL 接受。
}
```

判据：`setup_codec` 调用期间栈侧必须打印  
`UpdateAudioConfig: BluetoothAudioHal session has not started`（而不是 `updateAudioConfiguration`），  
且重建后必须出现 `UpdateAudioConfig - audio_config_tag=pcmConfig` 且 **HAL 不再报**  
`ReportAudioConfigChanged invalid non-a2dpConfig type`。

> **为什么之前没发现**：mode 0/1 是「先 ROM setup_codec，再 end+start」——顺序反了，  
> 所以配置早就在「就地更新」这一步被 HAL 拒掉了；重建会话时缓存里是空的或过期的。

### B 恢复开流

A 修好后 HAL 配置是对的，但**流仍然停在 `Opened`**——ROM 私有分支跳过了  
`StartRequest → bta_av_do_start → AVDT_StartReq`。两条子路，按优先级：

**B1（首选）调用与 AOSP 同职责的 btif 层入口**

AOSP 在这个位置调的是 `btif_a2dp_source_start_session()`，它自带完整链路  
（重建 transport → `A2dpTransport::StartRequest` → `btif_a2dp_source_start_audio_req`  
→ `bta_av_do_start` → `AVDT_StartReq`）。

- 障碍：该函数带 `std::promise` / `std::shared_future` 参数，直接传 null 有崩溃风险。
- 需要先从 ROM 的 `.gnu_debugdata`（MiniDebugInfo）确认签名与参数个数，  
  再决定是用「真实 promise 对象」还是「找同职责的无 promise 变体」。
- 备选符号：`btif_a2dp_source_start_session`、`btif_a2dp_source_start_audio_req`  
  （已能解析）、`BTA_AvStart(bta_handle, latency)`（缺 BTA handle，暂不可用）。

**B2（兜底）继续补发 `AVDT_StartReq`，但要改注入时机**

现有 `resume_avdtp_stream()`（扫 `avdt_scb_by_hdl()` 找活 SCB → `AVDT_StartReq`  
→ `btif_a2dp_source_start_audio_req()`）在 mode 4 里**确实让流进了 `Started`**，  
被 `BTIF_AV_SUSPEND_STREAM_REQ_EVT(0x1e)` 打断。这说明：

- 要么 framework 的 suspend 是 codec 切换流程的一部分（先 suspend → 再 reconfig → 再 start），  
  我们的 START 抢在它的 suspend 之前落地，于是又被挂起；
- 要么 A 修好后 HAL 不再报错，framework 就不再 suspend。

因此 B2 的实施要点是：**把注入点挪到 framework 自己的 suspend/reconfig 序列之后**，  
并对「注入后又被 suspend」做一次有限次重试（用状态计数，不无限重试）。


### 4.5 前置条件：PCM 链路能不能活过「会话重建」？—— A 方案的真正风险

> 这一节是 2026-12-11 11:2x 复审补上的。**它推翻了 A 方案的「手工 end+start」形态。**

**实测事实（设备 ed35afed）：**

| 事实                                                         | 证据                                                                                                                                                                                                         |
| ---------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| FMQ / 输出流 / PCM 泵**不在蓝牙进程**，在 `audiohalservice.qti`        | `BTAudioProviderA2dpSW`（建 FMQ、7680 字节缓冲）与 `BTAudioSessionAidl` 的全部日志都来自 pid **25077 = `audiohalservice.qti`**；`com.android.bluetooth`(14343) 与 `android.hardware.bluetooth@aidl-service-qti`(2113) 都没有这些日志 |
| PCM 饿死的特征签名就在这个进程                                          | `BTAudioSessionAidl: Data 0/2880 overflow 1000 ms`（要 2880 字节、拿到 0、已等 1000 ms）—— 设备 11:16 正在刷                                                                                                               |
| PCM 是 AudioFlinger 写进 HAL 的 FMQ，栈用 `ReadAudioData` 拉出来喂编码器 | `l2hc_interface.cpp:254` 拿到 `read` 回调；`A2DP-PCM-CHAIN.md` §2                                                                                                                                               |

**推论：** `EndSession` 删掉 FMQ，`StartSession` 新建一个 FMQ；但 **AudioFlinger 的 track 还开着**，  
它写的是**旧的那条流**。新 FMQ 没人喂 → 永久 underflow → **PCM 饿死**。  
这正是老项目需要「守护脚本吊命」的机制。

> 当前仓库**没有** watchdog（`grep -rn watchdog` 在 `core/ codec-*/` 下零命中），  
> 所以 PCM 一旦死了就是死透，不会自愈。

**但有一个转机，决定了正确的形态：** AAC(offload) → L2HC(software) **本来就换了数据通路**  
（offload 写压缩帧，software 写 PCM），**AudioFlinger 必然要重开流**。  
只要新会话建立得**晚于** AF 的重开，PCM 就是活的。

**因此：**

| 形态                                                                             | 判定                                                              |
| ------------------------------------------------------------------------------ | --------------------------------------------------------------- |
| 我们自己在 `setup_codec` 里 `end` + `start`（B2 手工重建）                                 | ❌ **高概率打断 PCM** —— AF 不知道要重开，新 FMQ 永远空                          |
| 让 ROM 走它自己那条「重建会话 + 触发 AF 重开」的路径（AOSP 的 `btif_a2dp_source_start_session()`，B1） | ✅ **首选** —— 顺序由 ROM 保证                                          |
| 不动 HAL 会话，改 HAL 侧对 `pcmConfig` 的接受度                                            | ❌ 不可行 —— 拒绝逻辑在 `audiohalservice.qti` 进程里，LSPosed 的 native 注入进不去 |

**结论：A 方案必须依附于 B1，不能独立存在。**  
先跑 §5-Q6 的实验判定 B2 是否可用，再决定落地形态。

### 4.6 备选主线：让第一次协商就是 L2HC（绕开整条 reconfig 路径）

> ★ **2026-12-11 11:5x 复审：这一节的假设已被新抓包推翻并改写**，见 §4.10。

**这是更省事、更稳的路，且原作者对 SSC 用的正是这一招（见 §4.7）。**

事实链：

1. 栈侧 native 槽位优先级 L2HC = **1200000** > `CODEC_PRIORITY_HIGHEST` = 1000000。  
   装机实测（commit e16f385）：**写不写框架层偏好，current codec 都是 L2HC**。  
   |  |  |  |  |  |  
   | --- | --- | --- | --- | --- |
2. `L2hcFeature.java:150` 的 `if (!sel || !hasMandatory(status) || cur) return;`  
   —— **只有栈确实选成了 AAC 时，autoSelect 才会动手**。  
   即「几秒后升档」是我们自己 `conn+500/1500/3500` 的 `host.selectCodec()` 造成的**第二次 reconfig**。
3. 那第一次为什么落 AAC？**因为耳机当时没通告 L2HC 能力** ——  
   耳机要先查手机的 0xFE35 记录才决定要不要通告（`l2c_sdp_forge.cpp:84-90`）。  
   我们那条记录没赶上 → 耳机不通告 → 栈只能选 AAC。

所以抓手不是「提高优先级」（已经最高了），而是 **0xFE35 记录的可见时机**：

| #  | 动作                                                                                | 代价                                           | 收益                                                 |
| -- | --------------------------------------------------------------------------------- | -------------------------------------------- | -------------------------------------------------- |
| R1 | 确认耳机**何时**查 0xFE35（是否只在首次配对时查一次并缓存）                                               | 低（重连一次，观察 `bta_av_conn_cback` 是否看到 L2HC 能力块） | **决定这条路成不成立**：若耳机只查一次，则首次协商永远 AAC，R2/R3 无解，A/B 必须修 |
| R2 | 把 0xFE35 记录的出现时刻压到最前（当前是「进程启动即伪造 + 200 ms×60 次重试 ≈ 12 s」）                         | 低                                            | 首次协商即 L2HC，从根上不走 reconfig                          |
| R3 | 把 `PREF_FRAMEWORK_SELECT` 默认改成 **false**，让 autoSelect 只在「耳机已通告 L2HC 但栈没选它」时才写框架偏好 | 低（一行默认值）                                     | 大幅降低触发切换的概率，A/B 从「天天走」降为「兜底」                       |

**建议的组合：R3 立即做（降触发率），R1 立刻测（定生死），A/B 继续做（兜底）。**

### 4.7 原作者对 SSC 的处理 —— 没有「类似方案」，因为它结构性地规避了这个问题

| 位置                                          | 做法                                                                                                                |
| ------------------------------------------- | ----------------------------------------------------------------------------------------------------------------- |
| `ssc_codec_state.cpp:42 select_ssc_codec()` | SSC 只在**已经是 SSC** 的前提下，在 UHQ(96k)/普通(48k) 两形态间选；`is_ssc_codec(peer)` 不成立直接 `kBadCodec`。**从不切换 codec 身份**          |
| `SscFeature.java:158 selectSscRate()`       | `if (!CODEC.matches(current)) { log("stage=uhq_select skipped=not_ssc"); return; }` —— **不是 SSC 就什么都不做**          |
| `ssc_codec.cpp:125` 优先级注释                   | `1000000, // selected on a fresh connection, so the stack starts its software session` —— **刻意让 SSC 在一次全新连接上被选中** |

**结论：老项目从没遇到过 AAC→SSC，因为它从不发生。**  
可抄两点：①「用 native 槽位优先级在首次协商时选定 codec」（L2HC 已是 1200000，比 SSC 更激进）；  
②「选定之后就不再切身份」—— 这正是 §4.6 的目标状态。


### 4.8 非 L2HC 耳机会不会被误伤？—— 三层独立的门

| 层 | 位置 | 机制 | 对非 L2HC 耳机的效果 |
|---|---|---|---|
| ① SDP 伪造层 | `l2c_sdp_forge.cpp:115-137` | 只插入一条 **service class = 0xFE35（"Huawei TWS"）** 的服务记录，属性 0x0005/0x0100/0xFFFF。**里面没有任何 L2HC 能力字节** | 只有华为系耳机会来查 0xFE35；别的耳机不查 → **零影响** |
| ② 对端能力层 | `l2hc_codec_state.cpp:54 set_peer_capability()` → `l2hc_codec_info.cpp:112 supports_profile()` | 要求对端 capability 块里 **vendor = 0x027D、codec = 0x4C37、位深 = 0x02(24bit)、rate mask 含 48k/96k**；不满足直接 `return false` → 栈不把 L2HC 列入 selectable | **这就是判据本身**：以**对端 GET_CAPABILITIES 响应里的 0x027D/0x4C37 块**为准，与我们的伪造无关 |
| ③ 修复触发层 | `stack.cpp::observe_setup_codec` | 重启条件是 `configured_rate != 0`，而它只在 `encoder_rate_pending` 为真时非零；`note_encoder_rate()` 的**唯一**置位点是 `l2hc_interface.cpp:257`（编码器 `init()` 回调） | 栈没选 L2HC → 编码器 init 从不发生 → `encoder_rate_pending` 永远 false → **修复逻辑一次都不触发** |

**⇒ 结论：不会误伤非 L2HC 耳机。**

**两个需要知道的边界：**

1. **SSC(18) 与 AAC-ELD(17) 也调 `note_encoder_rate`**（`ssc_codec.cpp:77`、`aeld_codec.cpp:88`）
   → 同一段修复会连带覆盖这两个 codec 的切换。这是**同一个 ROM 缺陷**，建议不区分、一并修；
   若要区分，判据是 codec index（L2HC=16 / SSC=18 / AELD=17）。
2. **反向路径（L2HC → AAC）没被覆盖**：`encoder_rate_pending` 在切到 AAC 时为 false → 不触发。
   但 ROM 的私有分支对**任何** reconfig 都跳过 startSession，所以 L2HC→AAC **很可能同样是死的**
   （offload 路径 HAL 接受 `a2dpConfig`，卡的是流没开）。这是**已知未覆盖的洞**：
   要么明确接受，要么把触发条件放宽到「所有 codec reconfig」（风险更高，因为会碰到 offload 通路）。


### 4.9 ★ 华为固件对照：MIUI 私有分支的精确条件，以及「抄」的落点（2026-12-11 11:4x）

> 本节全部来自对 `G:/L2HC/work/huawei_stack/libbluetooth.so`（华为 P50 Pocket）与
> 本 ROM `libbluetooth_jni_9158bc9f.so` 的反汇编对比，**不是推测**。

#### 4.9.1 华为栈没有 MIUI 那条私有分支

| 栈 | `Reconfig done` 相关日志 |
|---|---|
| **华为** `libbluetooth.so` | `Reconfig done - calling startSession() to audio HAL`（@0x6740d4）<br>`Reconfig done - calling BTA_AvStart(`（@0x67420c）<br>**两条相距 0x138 字节 → 同一个函数内** |
| **小米** 本 ROM | `Reconfig done - calling startSession() to audio HAL`（@0x6add58）<br>`Reconfig done - Ignore calling startSession(), just update codec to audio HAL`（@0x6ada4c）<br>`Reconfig done - calling BTA_AvStart(`（@0x6a5694）<br>**三条分散在不同函数 → MIUI 拆过** |

**结论：华为永远走 AOSP 的完整恢复链；MIUI 加了一条旁路把它截断了。**

#### 4.9.2 MIUI 私有分支的判定条件（已精确解出）

函数：`BtifAvStateMachine::StateOpened::ProcessEvent(unsigned int, void*)` @0x6ac768（6072 字节）

```
0x6ada24: bl  0x6a7fa8   →  BtifAvPeer::IsActivePeer()          （_ZNK10BtifAvPeer12IsActivePeerEv）
0x6ada28: tbz w0, #0, → 0x6addd8          ; 非 active peer → 什么都不做
0x6ada2c: bl  0x7f7b2c   →  bluetooth::audio::a2dp::is_aidl_enabled()
0x6ada34: tbz w0, #0, → 0x6add50          ; ← AIDL 传输关闭 → 走 AOSP 分支
0x6ada38: adrp x9, #0xf34000
0x6ada3c: ldrb w9, [x9, #0x92c]           ; 一个全局 bool（@0xf3492c，语义待查）
0x6ada40: tbnz w9, #0, → 0x6add50         ; 该全局为真 → 走 AOSP 分支
0x6ada44: mov w9, #0xbae                  ; 行号 2990 → btif_av.cc:2990 ✔ 与既有记录对上
          log("Peer {} : Reconfig done - Ignore calling startSession(), just update codec to audio HAL")
          bl 0x69d774  →  btif_a2dp_source_setup_codec(peer, promise)
          bl 0x67a4ac  →  bta_av_co_report_codec_config_changed(peer)
```

```
; AOSP 分支（华为走的就是这条）
0x6add50: mov w9, #0xbbe                  ; 行号 3006
          log("Peer {} : Reconfig done - calling startSession() to audio HAL")
          std::promise<void> p;  p.get_future();
          peer->flags &= ~0x4;
          bl 0x69cfa0  →  btif_a2dp_source_start_session(peer_address, std::move(p))
```

#### 4.9.3 ROM 自己写的 AOSP 恢复链 —— 正是方案 A 的顺序

`btif_a2dp_source_start_session` → `do_in_main_thread` → **`btif_a2dp_source_start_session_delayed`** @0x69d4bc：

```
0x69d660: bl 0x69d774  →  btif_a2dp_source_setup_codec(peer, promise)   ← 先配置
0x69d674: bl 0x7f79dc  →  bluetooth::audio::a2dp::is_hal_enabled()
0x69d67c: bl 0x7f82b8  →  bluetooth::audio::a2dp::start_session()      ← 后建会话
0x69d684: bl 0x6b7e88  →  btif_av_get_audio_delay(A2dpType)
0x69d688: bl 0x7f8968  →  bluetooth::audio::a2dp::set_remote_delay(uint)
0x69d690: bl 0x67a4ac  →  bta_av_co_report_codec_config_changed(peer)  ← 通知框架
```

**「先 setup_codec（配置进缓存）→ 再 start_session（建立会话并补发缓存配置）」——
这正是方案 A 想要的顺序，而且由 ROM 自己保证。**
所以 §4.5 担心的「PCM 被我们自己手工 end+start 打断」在这一条路上不存在。

#### 4.9.4 为什么 mode 2 / mode 3 会失败 —— 终于解释清楚了

`bluetooth::audio::aidl::a2dp::start_session()` @0x7fa568：

```
0x7fa590: ldr x8, [0xf46e78]        ; session_
0x7fa594: cbz x8, → 正常路径
0x7fa5a0: cmp x8, [0xf46e50]       ; session_ == provider ?
0x7fa5a4: b.ne → 正常路径
   log("bluetooth-a2dp-aidl", "a2dp_encoding_aidl.cc:349",
       "BluetoothAudio HAL session already started during setup codec")
   str xzr, [0xf46e78]             ; ★★ session_ = nullptr，然后 return
```

**短路分支不是「什么也不做」，而是把 `session_` 置空。**
含义是：**setup_codec 期间 HAL 会话已经被建立起来了**（所以 `session_` 指向 provider），
因此 start_session 认为不必再建一个。而这正是问题根源：

> setup_codec 是**先建会话、后送配置** → 配置以「就地更新活会话」的方式送达 →
> ROM 的 HAL 对软件编码通路拒收 `pcmConfig`
> （`ReportAudioConfigChanged invalid non-a2dpConfig type`）→ 配置永远没进过新会话。

mode 2/3 只调了一次 `start_session`，正好命中这个短路 → 会话指针被清空却没人重建 → **什么也没发生**。

#### 4.9.5 三种「抄法」，按推荐度排序

| # | 做法 | 机制 | 优点 | 风险 |
|---|---|---|---|---|
| **(a) ★推荐** | hook `bluetooth::audio::a2dp::is_aidl_enabled()`，**仅当返回地址等于 0x6ada30 时返回 false** | 让 MIUI 的判定条件 2 失效 → ROM 走 AOSP 分支 → 自己调 `btif_a2dp_source_start_session()` → 完整恢复（会话重建 + StartRequest + 开流 + 通知框架） | **一次 hook 解决全部**；顺序由 ROM 保证；**不碰 PCM 管道**（走 ROM 自己的流程）；与华为行为一致 | 需要精确匹配调用点（LR）；`is_aidl_enabled()` 在别处也用，必须按 LR 区分 |
| **(b)** | 在 `observe_setup_codec` 里按 ROM 的官方顺序复刻：<br>`setup_codec` → `start_session()`（命中短路，顺带把 `session_` 清空）→ `setup_codec`（此时无会话 → 配置进缓存）→ 延迟 → `start_session()`（建会话 + 补发） | 用 ROM 自己的 `start_session` 短路来达成「先结束效果」，避免手工 `end_session` | 不需要构造 `std::promise`；不需要精确 LR | 仍然是**我们**在重建会话 → §4.5 的 PCM 风险仍在；时序要自己把握 |
| **(c)** | 现状：只调一次 `start_session` | 命中短路 → 清指针 → 无重建 | — | **无效**（mode 2/3 已证） |

**(a) 的实现细节**：hook 目标 `_ZN9bluetooth5audio4a2dp15is_aidl_enabledEv` @0x7f7b2c。
在 hook 里读 `__builtin_return_address(0)`，只有当它等于 **基址 + 0x6ada30** 时才返回 false，
其余调用点一律透传原值。这样只影响 reconfig 这一处判定，不影响传输选择
（传输选择在 `bluetooth::audio::a2dp::start_session` @0x7f82b8 里，用的是 `0x8584c0` 这个另外的函数）。

#### 4.9.6 华为的 L2HC 是原生的 —— 这解释了「为什么华为从不踩这个坑」

华为 `libbluetooth.so` 里有 **49 处 L2HC 原生实现**，例如：

```
L2hcA2dpReadFeeding                        ← PCM 喂入编码器
L2hcA2dpVendorLoadDecoderLibso             ← 厂商解码库加载
L2hcV2A2dpSplitPcmInto16BitChanels         ← PCM 拆分
L2hcV2HwTwsGetNewBitRateForGivenSpeedInfos ← 自适应码率
L2hcV2HiTwsAdjustBitrateForMultiFrame
"%s: l2hc encoding failed: error code:%d, bytesFromFeeding = %d"
"%s: recovering l2hc header"
```

**⇒ 华为栈把 L2HC 当成一等公民：框架层从一开始就知道 L2HC，第一次协商直接选它，
根本不会产生 AAC→L2HC 的 reconfig，也就永远走不到那条坏路径。**
这正是 §4.6 的目标状态，也是 Q4 的最终答案：**要做到「恒早于 AAC」，本质上要做到
「框架层认识 L2HC」**，而不是在栈侧把优先级调高。

（我们做不到完全一样：MIUI 的 `libmiaudiopolicymanager.so` 里没有 L2HC，
`persist.bluetooth.a2dp_offload.cap` 也不含 l2hc。所以只能靠 §4.6-R3 降低触发率，
再靠 (a) 保证万一触发也能自愈。）

### 4.10 ★★ 「L2HC 晚于 AAC」的真正原因（2026-12-11 11:5x，新旧抓包对比）

> 素材：**新抓包**（12-11 夜，补了握手包）`G:/L2HC/work/logs/verify_20261211/`
> `btsnoop_hci_20261211_{000936,001223,001630}.log`；
> **老抓包**（11-08 老项目）`G:/L2HC/work/logs/xiaomi/btsnoop_aac.log`、`snoop_*.log`。
> 判据用**合法头严格匹配**（避免媒体负载造成的假阳性）：
> `SET_CFG seid9 AAC = 50 03 24 08 01 00 07`、`SET_CFG seid25 L2HC = 50 03 64 24 01 00 07`、
> `RECONFIG = 50 05 <seid> <svc_category>`。

#### 4.10.1 新旧抓包对照（同一把尺子）

| 判据 | **新 001223（12-11，28MB）** | **新 000936（12-11，2.1MB）** | **老 btsnoop_aac（11-08）** |
|---|---|---|---|
| 耳机 GET_CAP 通告 L2HC(0x4C37, SEID25) | ✓ 有 | ✓ 有 | ✓ 有 |
| 耳机 GET_CAP 通告 AAC(SEID9) | ✓ 有 | ✓ 有 | ✓ 有 |
| **SET_CFG → SEID 9（AAC）** | **0 次** | **0 次** | **1 次** ✓ |
| **SET_CFG → SEID 25（L2HC）** | **1 次** ✓ | **1 次** ✓ | **0 次** |
| 合法 RECONFIG | 0 次 | 0 次 | 0 次 |

**⇒ 新抓包覆盖的三次会话里，手机的**唯一**一次 SET_CONFIGURATION 就是 L2HC（SEID 25，
CIE 逐字节正确 `0c00 ff7d020000 374c 02 10 0160 0800`），28MB 里**没有任何一条合法的
AAC SET_CONFIGURATION**。**

#### 4.10.2 握手包时机：**不是原因**

新抓包 001223 的 SDP 时序（`work/tools/sdp.py`）：

```
[earbud->phone] ServiceSearchAttributeReq  0xfe35  max_bytes=300
[phone->earbud] ServiceSearchAttributeRsp  len=302          ← 我们的伪造记录在位 ✓
[phone->earbud] ServiceSearchAttributeReq  0x110e A/V RemoteControlTarget
[phone->earbud] ServiceSearchAttributeReq  0x110b AudioSink
[earbud->phone] ServiceSearchAttributeReq  0xfe35           ← 耳机又查了一次
[phone->earbud] ServiceSearchAttributeRsp  len=302
```

耳机在 SDP 阶段**一共查了 3 次 0xFE35，每次都拿到 302 字节**（伪造记录在位），
且这些查询都发生在 **AVDTP 协商之前**。随后耳机的 GET_CAP 应答里 L2HC SEP 完整出现。
**⇒ §4.6-R1/R2（耳机何时查 0xFE35）不再是问题。**

> 注：dossier §9 的对照表写「SDP UUID 0xFE35 已注入，但**非 L2HC 必要条件**」——
> 那是老项目的结论。**新抓包证明 0xFE35 查询发生在 AVDTP 协商之前且被正确应答**，
> 因此在新模块的链路上它**是**时序上必要的一环（老项目那句结论不要照搬）。

#### 4.10.3 真正的因果链

```
① 空口：栈按 native 槽位优先级 1200000 直接选中 L2HC（SEID 25），
   SET_CONFIGURATION 带 L2HC CIE。── 空口**没有** AAC→L2HC 的切换。
② 框架层：MIUI 不认识 L2HC（persist.bluetooth.a2dp_offload.cap 无 l2hc、
   libmiaudiopolicymanager.so 无 L2HC）→ 连接建立时框架的 mCodecConfig 仍是 AAC，
   蓝牙页/UI 先显示 AAC。
③ 我们的 autoSelect（conn+500/1500/3500）发现 current != L2HC
   → 写框架偏好 L2HC → 框架下发 codec 变更 → 栈走 reconfig
   → 命中 MIUI 私有分支（§4.9.2）→ 无新 HAL 会话、无 StartRequest、无 AVDT_StartReq
   → 流停在 Opened → **耳机无声 + 回落扬声器**。
④ 与此同时 UI 从 AAC 变成 L2HC —— 这就是用户看到的「L2HC 晚于 AAC」。
```

**「L2HC 晚于 AAC」发生在框架/UI 层，不是空口层。**
老项目 11-10 15:30 已经定性过同一件事（`P50P-FULL-DOSSIER.md` §8）：
「传输面确定是 L2HC，UI 的 AAC 是显示层未同步」。

#### 4.10.4 对修复方案的影响（优先级重排）

| 变更 | 原定位 | 新定位 |
|---|---|---|
| **R3：`PREF_FRAMEWORK_SELECT` 默认改 false（不写框架偏好）** | 降触发率 | **首选修复**。不写框架偏好 → 框架不下发 codec 变更 → 不触发 reconfig → 空口的 L2HC 保持、耳机一直有声。代价是 UI 可能一直显示 AAC（**显示层问题**，远轻于「显示对了但没声」的功能问题） |
| **§4.9.5-(a) hook `is_aidl_enabled()`** | 兜底 | **仍然必须做**：用户手动切 codec、MIUI 自身逻辑、其它 app 写偏好，任何一次框架下发 codec 变更都要能自愈 |
| §4.6-R1/R2（0xFE35 时机） | 主线 | **已由新抓包排除**，降级为背景知识 |

#### 4.10.5 唯一的决定性验证（一次就够）

```
setprop debug.codecinjector.restart 5        # 或先跑 (a)
+ PREF_FRAMEWORK_SELECT 默认 false
→ 连接耳机 → 放音乐
判据：空口 SET_CFG seid25（可用抓包复核）+ write_req 持续 + 耳机有声
      （UI 可能仍显示 AAC —— 这是预期代价）
若这样就出声 → R3 + (a) 即完整修复；
若仍无声    → 说明框架偏好是必需路径，则 (a) 成为必须项。
```

### C 代码改动清单

| 文件 | 改动 |
|---|---|
| `core/src/main/cpp/stack.cpp` | **①（新增，§4.9.5-a）hook `bluetooth::audio::a2dp::is_aidl_enabled()`**（`_ZN9bluetooth5audio4a2dp15is_aidl_enabledEv`）：仅当返回地址 == 基址+0x6ada30 时返回 false，其余透传 → ROM 走 AOSP 分支。<br>② `observe_setup_codec()` 重排顺序：A 先 `observe_end_session()` → 再 ROM `setup_codec` → 再延迟 `observe_start_session()`（**若采纳 (a) 则本项不必做**）。<br>③ `session_restart_mode()` 扩展到 0..5，新增 **mode 5 = 新方案**。<br>④ 新增「栈是否自行开流」的判定（`AVDT_StartReq` 成功计数 / `write_req` 计数），未开流才补发 START。<br>⑤ 清理 mode 4 的立即补发路径。 |
| `core/src/main/cpp/stack.cpp` | （(b) 若采纳）按 ROM 官方顺序复刻：setup_codec → start_session → setup_codec → 延迟 → start_session。 |
| `codec-l2hc/.../L2hcFeature.java` | （§4.6-R3）`PREF_FRAMEWORK_SELECT` 默认值改为 **false** —— 让 autoSelect 只在「耳机已通告 L2HC 但栈没选它」时才写框架偏好，把切换从常态降为兜底。 |
| `TODO.md` | P0 里「修复 AAC→L2HC 切换」条目更新为本文档链接与结论。 |

### D 调试开关（保留到定案）

```
adb shell setprop debug.codecinjector.restart <0..5>
```

| mode | 语义 |
|---|---|
| 0 | 结束会话后立即重建（旧行为） |
| 1 | 结束会话，延迟重建 |
| 2 | 不结束会话，只延迟重建 |
| 3 | 不结束会话，延迟后强制 `start_session_internal()` |
| 4 | 补发 `AVDT_StartReq`（当前设备上的值） |
| **5** | **新方案：先结束会话 → 再 setup_codec → 延迟重建 →（必要时）补发 START** |

**定案并验证通过后必须删掉这个开关**（连同 0..4 的实验分支）。

---


## 5. 待确认的前提（动手前先答掉）

| # | 问题 | 为什么重要 | 怎么答 |
|---|---|---|---|
| Q1 | 我们的编码器 `init`（→ `note_encoder_rate`）发生在 ROM `setup_codec` **之前**还是**之内**？ | 决定 A 方案能否在 ROM 调用**之前**就知道「新 codec 是我们的」并提前结束会话。若在之内，则改为「先 ROM setup_codec → 结束后再补一次 setup_codec（此时无会话 → 进缓存）」 | 真机触发一次 AAC→L2HC 切换，抓 logcat 对比 `l2hc_encoder_init` 与 ROM 的 `setup_codec:` 标记的时间戳。切换可用模块广播：<br>`adb shell am broadcast -p com.android.bluetooth -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 1`（AAC=1）<br>`--ei index 16`（L2HC=16） |
| Q2 | 栈侧 `end_session()` 会不会清掉已缓存的音频配置？ | 决定 A 的「结束 → setup_codec → 重建」三步是否成立 | 抓 `client_interface` 的缓存行为日志；或 A 落地后看重建时是否真的补发了 `pcmConfig` |
| Q3 | 二次调用 ROM `setup_codec` 是否安全（幂等）？ | Q1 答案是「在之内」时的兜底路径依赖它 | 读 ROM 的 `setup_codec` 反汇编；或真机 A/B |
| Q4 | `BTIF_AV_SUSPEND_STREAM_REQ_EVT(0x1e)` 是谁发的、什么时序？ | 决定 B2 的注入点与重试策略 | 在 `btif_av.cc` 侧追 `btif_av_send_msg(BTIF_AV_SUSPEND_STREAM_REQ_EVT)` 的调用方 |
| Q5 | `btif_a2dp_source_start_session` 的真实签名 | B1 的可行性 | ROM 的 `.gnu_debugdata`（MiniDebugInfo）里读 DWARF 参数表；仓库已有 `resolve_symbols()` 与 debugdata 解压链路 |
| **Q6** | **会话重建后 PCM 链路还活着吗？（整个修复的分水岭）** | **A/B2 是否可行**。见 §4.5 | **重跑 mode 1**（现成的 end+start 实验），在 `audiohalservice.qti`（pid 25077）上看 `BTAudioSessionAidl: Data 0/2880 overflow` 是否持续出现：出现 → PCM 饿死，B2 作废，只能走 B1；不出现 → HAL 的 `StartSession` 会重新绑定 AF 已开的流，B2 可用 |
| **Q7** | **耳机什么时候查 0xFE35？重连会不会再查？** | **§4.6 这条主线成不成立** | 重连一次，在 `l2hc_echo_hook.cpp` 的 `bta_av_conn_cback` 处观察对端 capability 块里有没有 L2HC（0x027D/0x4C37）。若耳机只在首次配对时查一次并缓存 → 首次协商永远 AAC → R2/R3 无解，A/B 必须修 |

---

## 6. 验证步骤

### 6.1 编译与装机

```sh
# JDK 21: G:/L2HC/work/tools/jdk-21.0.13.1+2
# Gradle 9.9.2 本地安装（wrapper 缓存损坏不可用）
gradle -I G:/L2HC/work/tools/gradle-proxy.init.gradle :app:assembleDebug
adb -s ed35afed install -r app/build/outputs/apk/debug/app-debug.apk
adb -s ed35afed shell cmd bluetooth_manager disable && adb -s ed35afed shell cmd bluetooth_manager enable
adb -s ed35afed shell setprop debug.codecinjector.restart 5
```


### 6.2 复现与取证

```sh
# 清缓冲后重启蓝牙，按新 pid 过滤
adb -s ed35afed logcat -c
adb -s ed35afed shell cmd bluetooth_manager disable && adb -s ed35afed shell cmd bluetooth_manager enable
# 切换 AAC → L2HC
adb -s ed35afed shell am broadcast -p com.android.bluetooth \
    -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 1
adb -s ed35afed shell am broadcast -p com.android.bluetooth \
    -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 16
```

### 6.3 验收判据

| # | 判据 | 观测点 |
|---|---|---|
| 1 | 配置进缓存 | logcat 出现 `UpdateAudioConfig: BluetoothAudioHal session has not started`（在 `setup_codec` 期间） |
| 2 | 缓存被补发且 HAL 接受 | 重建后出现 `UpdateAudioConfig - audio_config_tag=pcmConfig`，**且不再出现** `ReportAudioConfigChanged invalid non-a2dpConfig type` |
| 3 | 流进入 Started | `bta_av_start_ok` / `BTA_AV_START_EVT status=0` / `OnEnter: state=Started`，**且其后没有** `BTIF_AV_SUSPEND_STREAM_REQ_EVT` |
| 4 | 写路径恢复 | `write_req a=<handle> b=0` 持续出现；`write_req_ok` 计数重新增长 |
| 5 | 框架侧正常 | `dumpsys bluetooth_manager` 的 A2DP TxQueue（enqueue/dequeue/frames）开始增长 |
| 6 | **PCM 没被打断** | `audiohalservice.qti`（pid 25077）上 `BTAudioSessionAidl: Data 0/2880 overflow` **不再持续出现**；栈侧 `ReadAudioData want=2880 got=0` 归零 |
| 7 | 听感 | 耳机有声 + 蓝牙页徽标显示 L2HC + 手机不再出声 |

### 6.4 回归（不能被这次修复弄坏）

| 场景 | 期望 |
|---|---|
| 直连 L2HC | 仍正常（当前基线） |
| L2HC → AAC → L2HC 往返 | 两个方向都正常 |
| AAC / SBC / LDAC 等标准 codec | 不受影响（`session_restart` 只在 `encoder_rate_pending` 为真时触发） |
| 96 kHz 档位（`rate_96k`） | 不回归 |
| 断开重连 | 正常 |

---

## 7. 风险与回退

| 风险 | 影响 | 缓解 |
|---|---|---|
| **重建 HAL 会话打断 PCM 链路**（最高风险，见 §4.5） | 新 FMQ 无人喂 → PCM 永久饿死 → 耳机无声；当前仓库无 watchdog 兜底 | **先跑 §5-Q6 的 mode 1 实验再决定形态**；优先走 B1（ROM 自己的重建路径），把 B2（手工 end+start）当兜底 |
| 修复误伤非 L2HC 耳机 | 普通耳机切换时走同一段代码 | 触发条件是 `encoder_rate_pending`，只在**我们的编码器 init 之后**为真 —— 栈没选 L2HC 就永远不触发（`l2hc_interface.cpp:257` 是唯一的置位点）。三层判据见 §4.8 |
| `end_session` 提前调用打断 framework 正在进行的切换流程 | 可能导致切换失败或流状态更乱 | mode 开关可切回旧行为；分步验证（A 单独验、B 单独验） |
| 延迟重建的时序不当（binder 还没解绑） | `startSession` 被静默丢弃 | 已知的 250 ms 间隔来自现场日志（`binderUnlinkedCallbackAidl` 紧跟 `endSession`）；必要时拉长到 400 ms |
| 补发 `AVDT_StartReq` 打到错误的 SCB | 影响其它流 | `resume_avdtp_stream()` 只扫 `avdt_scb_by_hdl()` 找到的第一个活 SCB，且仅在 L2HC 软件会话激活时 |
| 二次 `setup_codec` 触发栈侧副作用 | 未知的栈行为 | 只在 Q1 判定必要时才走这条路 |

**回退方式**：`adb shell setprop debug.codecinjector.restart 1` 回到当前线上行为；
代码层面 `git checkout -- core/src/main/cpp/stack.cpp` 可回到 `20f89ac`。

---

## 8. 现状与本方案的差距（一句话）

> 现状：代码里已经有「重建 HAL 会话」的机制，但**顺序反了**（先 setup_codec 再 end/start），
> 所以配置在 HAL 侧被拒；mode 4 补发 START 能让流进 `Started` 却会被 framework 的
> suspend 打断。
> 本方案：**把重建挪到 ROM `setup_codec` 之前**（让配置进缓存并在重建后被补发），
> **再让流真正开起来**（B1 优先，B2 改注入时机 + 有限重试兜底）。

---

## 9. 2026-12-11 11:2x 复审修订（四个提问的结论）

| 提问 | 结论 | 对方案的影响 |
|---|---|---|
| Q1 会误伤非 L2HC 耳机吗？ | **不会**，三层独立的门（§4.8） | 触发条件天然收敛；注意 SSC/AELD 共用同一机制；L2HC→AAC 反向未覆盖 |
| Q2 PCM 会不会烂掉？ | **会**，这是本方案的最高风险（§4.5） | **A/B2 不能独立存在**；但 §4.9.5-(a) 走 ROM 自己的流程，PCM 风险不成立 |
| Q3 原作者对 SSC 怎么处理？ | **没有类似方案，因为他结构性地规避了**（§4.7） | 抄的是「首次协商选定 + 之后不切身份」，不是某段可复制的代码 |
| Q4 能不能让 L2HC 恒早于 AAC？ | **能，但抓手不是优先级而是 0xFE35 的可见时机 + 框架层认不认识 L2HC**（§4.6、§4.9.6） | 新增主线 R1/R2/R3；R3 是一行默认值，立即可做；R1 决定这条主线成不成立 |

---

## 10. ★ 2026-12-11 11:4x 华为固件对照（新增，决定性）

对照 `huawei_stack/libbluetooth.so` 与本 ROM 的反汇编，得到三个改写方案的事实：

1. **华为栈没有 MIUI 的 `Ignore calling startSession()` 分支**，永远走 AOSP 的完整恢复链。
2. **MIUI 分支的判定条件已精确解出**（§4.9.2）：
   `IsActivePeer() && is_aidl_enabled() && !global[0xf3492c]`
   → **hook `is_aidl_enabled()` 在这一处返回 false，ROM 就走华为那条路。**
3. **ROM 自己写的 AOSP 恢复链**（§4.9.3）= `setup_codec → start_session → report_codec_config_changed`
   —— **正是方案 A 的顺序，且由 ROM 保证**；§4.5 担心的 PCM 风险在这条路上不存在。
4. **mode 2/3 失败的原因终于清楚了**（§4.9.4）：AIDL `start_session()` 在
   `session_ == provider` 时会**清空 `session_` 然后返回**（不是「什么也不做」）。
   它说明 **setup_codec 期间 HAL 会话已经被建立** → 配置以「就地更新」送达 → 被 HAL 拒。

**⇒ 方案形态改写：主方案从「我们自己 end+start」改为「让 ROM 走它自己的 AOSP 恢复链」。**

---

## 11. 修订后的落地顺序（最终）

```
第 0 步（先做，代价最小，不写修复代码）
  ├─ Q7/R1：重连一次，看耳机是否重新查 0xFE35  → 定 §4.6 主线生死
  ├─ Q6：重跑 mode 1，在 audiohalservice.qti(25077) 上看 Data 0/2880 overflow
  └─ R3：PREF_FRAMEWORK_SELECT 默认 false（一行）

第 1 步 ★ 主修复（新增）
  └─ 实现 §4.9.5-(a)：hook is_aidl_enabled()，仅在 LR == 基址+0x6ada30 时返回 false
     → 让 ROM 走 AOSP 分支 → btif_a2dp_source_start_session()
     → 会话重建 + StartRequest + 开流 + 通知框架，全部由 ROM 完成
     验证判据（§6.3 六条全部适用）+ 新增一条：
       logcat 出现 "Reconfig done - calling startSession() to audio HAL"（而不是 Ignore 那条）
       且出现 "BluetoothAudio HAL session already started during setup codec"（证明命中短路分支）
       再之后出现 "UpdateAudioConfig - audio_config_tag=pcmConfig" 且 HAL 不再报错

第 2 步（仅当第 1 步不够时才做）
  ├─ (b) 按 ROM 官方顺序复刻（§4.9.5-b），或
  └─ 补发 AVDT_StartReq（仅在 Q6 证明 PCM 不受影响时启用）

第 3 步 回归（§6.4 五项） + 删除调试开关
```


