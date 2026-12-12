# FIX 分支 vs main 改动审查：证伪残留与可优化项

> 2026-12-12 13:10 落盘；13:30 更新执行状态。
> 对比基准：`main@cc06385` → `fix@20f89ac`（现已 `efaee20`）。
>
> **执行状态**：A 级（3 项）、B 级（音调注入链）、C 级（session_probe）已于 13:30 全部清理，
> `BUILD SUCCESSFUL` 编译通过（native + Java 均重编）。D/E 级与 B1 属行为决策，仍待拍板、未动。
>
> **14:05 做法 A：拆掉 framework_select（用户拍板）**：`L2hcFeature.java` 删除 `PREF_FRAMEWORK_SELECT`
> 常量 + `frameworkSelect()` 方法 + `trySelect`/`force96k` 里的分支，恒走"写框架偏好"路径（与 main 一致）；
> 保留 `BluetoothHost.codecConfig()`（做法 A 的核心：补 codecType + priority 1200000，不用 main 的裸 Builder）。
> 现在 L2hcFeature 与 main 的实质差异只剩 codecConfig() + 两个迁移标记。
>
> **14:12 做法 A 上机验证（通过）**：装机重启，坏路径指纹 4 次均命中、每次 A2 cycle 介入；
> framework `mCodecConfig = L2HC / 1200000`（徽标在，恒写偏好生效）；
> 播放态网易云音乐轨 piid:151 `deviceIds:[180]`（非 [3]）、active device=bt_a2dp、
> `l2hc_frame_bytes` 持续、用户耳朵正常。`framework=` 日志字段已消失。做法 A 无回归。
> 快照：`.cache/post_fwremoval_boot.log` / `.cache/post_fwremoval_test.log`。
>
> **14:36–14:38 DexKit 加固（跨小版本抗改名）**：`core/build.gradle` 加 `org.luckypray:dexkit:2.3.0`，
> 新增 `SystemServerDexKit.java` 统一 `System.loadLibrary("dexkit")` 与 `services.jar`/`framework.jar` 扫描；
> 删除临时 `SystemServerDexProbe.java`（避免重复扫描），`PortRuntime.onSystemServerStarting()` 不再安装探针。
> `OutputRebuildProbe` 的四个 A2 目标全部改为 DexKit 特征定位优先：
> **declaring class + parameter types**（有 return type 时也加）匹配，不使用方法名，覆盖
> `makeA2dpDeviceUnavailableNow`、`makeA2dpDeviceAvailable`、`getCodecWithFallback`（services.jar）和
> `AudioSystem.setDeviceConnectionState`（framework.jar，A2 门控）；原 `getDeclaredMethod` 精确签名
> 保留为 fallback，DexKit 加载失败或命中数 != 1 时自动回退。
> 编译通过，APK 含 `lib/arm64-v8a/libdexkit.so`，装机备份
> `.workbuddy/backups/ci_before_dexkit_hardening_20261212_1436.apk`。
> 最终重启日志（14:38）：
> ```
> stage=dexkit event=so_loaded
> stage=dexkit event=method_found target=inventory_unavailable name=makeA2dpDeviceUnavailableNow params=[java.lang.String, int, boolean]
> stage=dexkit event=method_found target=inventory_available name=makeA2dpDeviceAvailable params=[com.android.server.audio.AudioDeviceBroker$BtDeviceInfo, int, java.lang.String]
> stage=dexkit event=method_found target=codec_fallback name=getCodecWithFallback params=[android.bluetooth.BluetoothDevice, int, boolean, java.lang.String]
> stage=dexkit event=method_found target=apm_set_state name=setDeviceConnectionState params=[android.media.AudioDeviceAttributes, int, int, boolean] ret=int
> stage=outfix event=inventory_reflection_ok dex=true
> stage=outprobe event=probe_installed fullcycle=true inv=true trigger=true apm=true
> ```
> 快照：`.cache/post_dexkit_hardening_boot.log` / `.cache/post_dexkit_full_boot.log`。
>
> **14:42 DexKit 加固上机验证（通过）**：断连重连 2 次，坏路径 `Ignore calling startSession()`
> 2/2 命中；每次 A2 都完成 `unavailable(AAC)` → `set_apm_state(1, codec=0x7f000000)` →
> `available_l2hc` 闭环（2/2），DexKit 错误/歧义 0 次。播放态网易云新轨 piid:111
> `deviceIds:[79]`（非 `[3]`），`Active communication device: bt_a2dp`，`l2hc_frame_bytes=240B`
> 持续，用户耳朵确认声音正常。断连瞬间旧轨 piid:103 短暂 `deviceIds:[3]` 后即 paused/stopped/released，
> 不是活跃播放轨。快照：`.cache/post_dexkit_full_test.log` / `.cache/post_dexkit_full_dumpsys_audio.txt`。
>
> **14:54 DexKit 加固开销实测**：一次性启动成本约 31ms，运行时 0 增量。14:38 启动日志时间戳：
> `13.572 so_loaded` → `13.591 services.jar create + 3 次特征匹配（~19ms）` →
> `13.602 framework.jar create + 1 次特征匹配（~11ms）` → `13.603 probe_installed`。
> 其中含 4 条 `Log.w` 打印开销，纯计算略低；`System.loadLibrary("dexkit")` 在 `so_loaded` 之前，毫秒级。
> 关键结论：`DexKitBridge` 在 `onSystemServerStarting()` 用完即 `close()`，产出是普通
> `java.lang.reflect.Method`，后续 `getCodecWithFallback` hook 与 `fullCycle` 反射调用走的是和
> 硬编码签名完全相同的路径，所以耳机连接/播放/PCM 热路径无任何新增成本。
> 内存上 `libdexkit.so` 386 KB 常驻，扫描期临时对象随 `close()` 释放。
> 不做 `DexKitCacheBridge` 缓存优化：system_server 一个启动周期只跑一次，缓存文件反而多一次 IO。
>
> **13:48 上机验证（清理后）**：装机重启，断连重连 3 次，用户耳朵确认正常。
> 每次坏路径指纹 `Ignore calling startSession` 均命中，A2 随即介入：
> `outfix unavailable` → `[bluetooth] createAudioPatch` → `set_apm_state state=1 codec=0x7f000000`
> → `outfix available_l2hc`，Q6 `session_restart` 同步触发。
> player `deviceIds:[53]/[102]`（映射 bt_a2dp、codec=7f000000）非 `[3]` 扬声器，
> Active communication device = bt_a2dp。清理项 `session_probe`/`inject_tone` 日志为 0。
> 清理未引入回归，闭环保持。快照：`.cache/post_cleanup_boot.log` / `.cache/post_cleanup_test.log`。

## 0. 结论速览

fix 相对 main 共约 2090 行新增，分三层叠加：

| 层 | 内容 | 状态 |
|---|---|---|
| 提交 70000bf | 配对期 SDP 伪造 + msgid 35 触发链（移植老项目） | 有效，核心握手 |
| 提交 e16f385 | framework_select 默认 false（修扬声器回落） | **被 20f89ac 改回 true，见 B1** |
| 提交 20f89ac | 码流对齐 48 kHz / 320 kbps / 400 B | 有效，核心修复 |
| 工作区未提交 | route-fix 双 hook + A2 full cycle + Q6 + system_server 回调 | A2/Q6 有效；**route-fix 双 hook 已冗余，见 A1** |

判定结果：**证伪但还留着 4 处（A1–A4）、需拍板 1 处（B1）、可优化 5 处（C1–C5）**。

---

## A. 证伪但还留着（建议清理）

### A1. route-fix 双 hook（A2dpRouteFix + AudioBrokerRouteFix）——最大一块冗余

这是 A2 方案之前的抓手 1/2，把 AAC→L2HC 的同设备重配伪装成 connect。日志证据显示它**从未在成功闭环里生效**：

```
hookA_hit        10 次  时间集中在 12-11 22:47 ~ 12-12 00:31（调试期）
hookB_rewrite     4 次  同上，之后不再出现
broker_rewrite    0 次  ← system_server 侧 grab 2 全库从未命中
```

12:44 最终闭环靠的是 `outfix unavailable/available_l2hc` + `fullCycle` + `session_restart`，route-fix 的 hook 完全没有参与。

现状：两个开关仍默认开，每次 `codecConfigUpdated` 都跑 mark/clear + 两次 `SystemProperties.set`，是无效开销，也埋着"改错参数就走 state=0 断开"的历史风险（6.2 节那个 bug）。

涉及文件：
- `core/.../A2dpRouteFix.java`（`ROUTE_FIX_STACK_SIDE = true`）
- `core/.../AudioBrokerRouteFix.java`（`ROUTE_FIX_SYSTEM_SERVER = true`）
- `BluetoothHost.java` 内嵌的 hook A（mark/clear 段）、构造参数 `codecs` 与 `isOurs()`
- `PortRuntime.onSystemServerStarting()` 里的 `AudioBrokerRouteFix.install()`

建议：默认关掉两个开关（保留文件做历史），或直接删除这一套。A2 已经在 system_server 侧独立解决了同一问题。

### A2. `FORCE_L2HC_AVAILABLE = false`

`OutputRebuildProbe.java:31`。Phase 2「单独 AVAILABLE」已证伪，注释自己也写了 "disabled, superseded by A2. Kept for one-key history."。纯残留常量，无任何引用，可删。

### A3. `kInjectTone = false` + `fill_tone()` 整套

`l2hc_interface.cpp:118/125/320`，诊断期注入 1 kHz 正弦定位无声用的。开关已 false，注释写明"使命完成"，但 `fill_tone()`、`tone_phase`、`kToneAmplitude`、`inject_logs` 还留着。是死代码，可删。

### A4. `session_probe` 诊断打点

`stack.cpp:136`，把 4 个变量编码进 a/b 用来坐实"session_started 不是触发前置"。结论已写进文档（§Q6 trigger fix），打点本身可删，减少日志噪声。

---

## B. 需拍板确认（行为变更，未擅动）

### B1. `framework_select` 默认值与注释自相矛盾

这是审查中最值得你确认的一处：

- `e16f385`（12-11 00:57）专门把它设为 **false**，提交说明："默认不再写框架层偏好……解决连耳机却扬声器发声"，并写了 `frameworkSelect()` 为 `current != null && getBoolean(..., false)`。
- `20f89ac`（HEAD）把它改回 **true**：`current == null || getBoolean(..., true)`，但提交说明里只字未提这项改动。
- 当前 `L2hcFeature` 里的注释仍写着"默认路径：不动框架层偏好"、"置 false 可退回保守模式"，与代码默认值 **true** 直接冲突。即：注释描述的是关闭态，代码跑的是打开态。

两种可能：
1. **有意回退**：20f89ac 同时修了 `BluetoothHost.codecConfig()`（补 `setCodecType` + 槽位 priority 1200000），使 framework_select=true 不再触发扬声器回落，且能让 MIUI 显示 L2HC 徽标。其装机验证里 `mCodecConfig = L2HC/1200000/48000` 支持这一解释。
2. **无意改错**：合并/移植时带回旧默认值，等于悄悄撤销了 e16f385 的修复。

判断依据不足，不敢擅动。请你确认是否刻意如此。若是有意，建议至少把注释改对；若是无意，应回到 false。

---

## C. 可优化（非证伪，清理/简化）

### C1. OutputRebuildProbe 两个死字段

`sSetDeviceConnectionState`（第 48/146 行）、`sLastA2dpAda`（第 46/156 行）只有赋值、从未读取。fullCycle 用的是 `device.getAddress()`，不经这两个字段。可删，连带 `probeSetDeviceConnectionState` 里对 `AudioSystem` 的 method 查找也能精简（但 `set_apm_state` 日志是 A2 门控的重要观测点，若还要保留日志则只删字段）。

### C2. `session_restart` 的 `session_probe` 与 `frame_logs`

诊断期打点已完成使命。建议降级为低频或按开关输出。

### C3. 三套修复并存导致职责重叠

现在同时装了：route-fix 双 hook（冗余）、A2 full cycle（生效）、Q6 session_restart（生效）。三者都默认开。建议理顺为"只留有效的一套 + 诊断开关"，降低相互干扰和后续排查的认知负担。

### C4. `L2hcFeature` 一次性迁移标记

`PREF_RATE_96K_RESET` / `PREF_QUALITY_TIER_RESET` 是有效迁移，但语义永久保留。若确认用户群已完成迁移，未来可在大版本里清理；当前保留无害。

### C5. 文档散落

`docs/` 下有多份过程文档（auto-connect-race-fix-plan、codec-switch-fix-plan、datapath-patch-rootcause、direction-a-output-rebuild-plan、q6-pcm-liveness-plan、restore-a2dp-route-plan、route-fix-teardown-and-build）。建议归档到 `docs/archive/`，只把 A2 方案文档和总览留在顶层。非阻塞。

---

## D. 明确保留、不要动

- 配对期 SDP 伪造 + msgid 1/35/17/44/45 握手链（`l2c_sdp_forge.cpp` / `l2c_echo_rsp.cpp` / `l2c_echo_protocol.cpp`）：`kPairingFramesOn` 已按你指示拆除改为恒发送，是核心功能。
- G1/G1b 断连/建链时的 `reset_handshake()`：解决摘戴重连状态残留，有效。
- `make_config` 宣告对方掩码原样 + 48 kHz/320 kbps/400 B 帧对齐（20f89ac）：核心修复。
- A2 full cycle + Q6 `session_restart`（`kSessionRestartOn = true`）：当前生效的修复，已闭环。
- `onSystemServerStarting()` 回调：system_server hook 能装上的前提，有效。
- `scope.list` 用 `system`：本 LSPosed fork 的正确写法。

---

## E. 待你决策

1. **A1 route-fix 双 hook**：默认关 / 删除 / 保留？
2. **B1 framework_select 默认值**：有意 true 还是应回 false？
3. A3/A4 死代码是否现在清？
4. 是否需要我做一次关 `FORCE_FULL_CYCLE` 的阴性对照（需你配合手动复现）？

---

## F. 采样率 96k↔48k 运行时热切排查（2026-12-12 15:30–16:33）

### F.1 需求与背景

用户要求三件事：① 恢复 96k 上限并与开发者选项采样率联动（此前写死 48k 只是排障妥协）；② 开发者模式码率档位显示真实 kbps；③ 自适应码率按耳机声明掩码从高到低。

②③ 已完成并上机验证（码率阶梯 `{320,192,144}`、档位文案显示 kbps、mode0 自适应 320 kbps）。① 的 96k 联动也实现成功（dumpsys `mSampleRate:0x8(96000)`、UI 显示 96 kHz），**但引入新问题：96k↔48k 运行时互切后无声，且切回来、重新播放都不恢复，必须重连**。写死 48k 时和 main 都无此问题。

### F.2 main 是怎么"处理"采样率切换的

结论：**main 根本不处理运行时切换，它靠固定值回避**。

- main `route_codec_info()` 把 cfg rate 写死 `0x08`（96 kHz）；配合 `force96k()` 把非用户显式的 48k 纠偏回 96k → 运行中配置恒定，从不触发真实 rate reconfig。
- main `observe_setup_codec()` 的条件是：
  ```cpp
  if (session_started && configured_rate &&
      (new_registered_codec || session_rate != configured_rate)) { end/start }
  ```
  其中 `session_rate != configured_rate` 是为"旧场景：固定速率编码器 96k↔48k"设计的，main 自己的动态 rate 架构下几乎不触发。

- fix 在 `efaee20`（外放故障修复）里为解决"首次连 AAC 走硬件 offload、session_started=false"，把条件改成只剩 `new_registered_codec`，**误删了 main 的 rate-change 分支**。

### F.3 本轮尝试的方案、动作、结果（6 次实验，全部失败）

| # | 方案 | 代码动作 | 实测结果 |
|---|---|---|---|
| 1 | 恢复 main rate-change 分支 | `observe_setup_codec` 加回 `session_rate != configured_rate` | `session_restart a=48000 b=96000` 正常触发，但 `write_req` 仍归零 |
| 2 | 补 AVDT START | 新增 `force_avdt_start_on_rate_change()`，复用 live-SCB 句柄（`+0x1fe` 判据） | `force_start a=9 b=0`、`BTA_AV_START_EVT status=0`，START 成功但仍无声 |
| 3 | hook `stop_audio_req` 保活采集线程 | hook `BTA_AvReconfig` 置标志 + 吞 `stop_audio_req` | **符号解析失败**：用了 unmangled 名 |
| 4 | 修正符号名 | 改 mangled：`_Z14BTA_AvReconfighbhPhhPKh`、`_Z31btif_a2dp_source_stop_audio_reqv` | `reconfig_guard_resolve a=2 b=3`、hook 装上；但 stop 在 300ms 窗口外（滞后 400ms） |
| 5 | 去掉 HAL 会话 end/start | rate-change 时不做 `observe_end_session/start_session` | 分支命中了，仍无声；enqueue 还是停 |
| 6 | 修正分支优先级 | `rate_changed` 提到 `new_registered_codec` 之前 | `rate_change_no_session` 命中、不重建会话，仍无声 |

### F.4 真正的根因（协议栈全量日志坐实）

一次采样率切换（16:30:59）的真实时序：

```
.265  RECONFIGURE_REQ → BTA_AvReconfig(suspend=true) → AVDT_SuspendReq
.286  BTA_AV_SUSPEND_EVT → btif_a2dp_source_stop_audio_req
      → audio_tx_stop_event → PCM 采集线程 enqueue_callback 停止（100/s → 0）
.321  我们 force START → AVDT START 成功
.650  第二次 AVDT_SuspendReq + BTA_AV_SUSPEND_EVT(LOCAL_SUSPEND_PENDING)
      → 再次 stop_audio_req
```

链条：**切采样率 → framework `setCodecConfigPreference` → A2DP reconfig(suspend=true) → 两次 SUSPEND，每次都 `stop_audio_req` 停掉 PCM 采集线程；ROM reconfig 完成后只 "update codec to audio HAL" 并打印 `Ignore calling startSession()`，不恢复采集线程**。没有 PCM → `l2hc_frame_bytes`/`write_req` 归零 → 无声。

- 补 AVDT START 只解决空口层，解决不了"没 PCM 可读"。
- 去掉我们自己的 end/start 会话也无效——停采集的是 ROM 的 SUSPEND，不是我们的 hook。
- 二次 SUSPEND 带 `LOCAL_SUSPEND_PENDING`，是 framework 挂起的 suspend，对 START 的响应，形成 START↔SUSPEND 拉扯。

**这是 Android framework 与 stack 的状态机冲突，而非本项目单点 bug**。main 因固定 96k 从不触发 reconfig，天然回避。

### F.5 踩过的坑（避免重复）

1. **本地分析脚本 bug 误导**：最初用 `cat so > file`（Git Bash 把 `\n` 转 `\r\n`，二进制被污染 16.26MB→16.37MB），且 ELF section 解析偏移算错，导致误判"符号不在 so 里"。正确方式：`adb pull` 拉 so + 正确的 section header 解析。
2. **符号名必须 mangled**：`.gnu_debugdata`（MiniDebugInfo）里的符号全是 C++ mangled，`AVDT_StartReq` 当初用 `_Z13AVDT_StartReqPhh` 才解析成功；这次一度用裸名 `BTA_AvReconfig` 导致解析失败，误以为解析器能力不足。解析器（dynsym + gnu_debugdata、STT_FUNC）本身够用。
3. **分支优先级**：rate 切换时 encoder init 也先于 setup_codec → `new_registered_codec` 同样为 true，若不把 `rate_changed` 前置，永远走不到 rate-change 专属分支。
4. **LSPosed so 缓存**：重启后 so 一定重新加载，不要甩锅缓存（用户纠正）。实测 APK 里确实含新字符串，问题在分支逻辑。
5. **`bta_av_str_stopped` / `AVDT_SuspendReq` 是 reconfig 的正常前置**，不是我们的 hook 引起；`AHAL_BluetoothAudioPort state=DISABLED` 是 SUSPEND 的后果。

### F.6 结论与后续方向

native 层硬扳 reconfig 已连续 6 次失败，且每次下探都需要更激进的底层 hook（吞 stop、拦 SUSPEND、绕过 framework pending），风险递增、收敛无望。**决定止损回退**，改走 Java 层方案：切采样率时主动断开再重连 A2DP，让 96k/48k 在连接时生效，绕开整条 reconfig→SUSPEND 链。严格限定只操作当前 L2HC 设备，不影响其它蓝牙设备/codec。

**保留的功能**（本轮已验证，不回退）：96k 上限联动的 native 侧 (`g_preferred_rate` / `route_codec_info` / `note_preferred_rate`)、码率阶梯、实时码率文案、DexKit 加固、A2 full cycle。
**回退的**（本轮实验失败）：`force_avdt_start_on_rate_change`、`rate_change_no_session` 分支及其调用——即 stack.cpp 里所有为热切换新增的 native hook。

### F.7 Java 层"重协商 codec 配置"方案（16:33–16:42）：证伪

用户要求不物理断连，改走"切采样率后重新下发 codec preference"。实现：
`L2hcFeature.registerRateSwitchRenegotiate()` —— codec listener 里检测 L2HC 设备协商采样率从 48↔96 真变化（冷连接首次只记基线、断连清基线、每地址 4s 冷却、只认 `nativeLastRateRequest()` 的显式请求 2/8），命中后调 `renegotiateRate()` 用标准 `setCodecConfigPreference` 按偏好重下发。

实测结果（16:42:01）：
```
switch_detected from=2 to=8 request=8 want96=false   ← 检测逻辑正确命中
renegotiate reason=rate_switch want96=false
```
协议栈随后立刻又走了一遍：
```
16:42:01.203 RECONFIGURE_REQ → BTA_AvReconfig(suspend=true)
16:42:01.233 "Reconfig done - Ignore calling startSession()"
enqueue 100/s → 0，write_req 归零
```

**结论：路本身不通，不是代码写错。** 用 `setCodecConfigPreference` 重协商去修 `setCodecConfigPreference` 造成的 reconfig 缺陷，是同一个死循环——两者都必然触发 ROM 的 reconfig→SUSPEND→不停采集链。检测逻辑写对了（命中且打了日志），但任何"在当前连接上重协商"的动作都无法绕过 ROM 级缺陷。

（附带发现一个次要 bug：重协商目标速率用了持久偏好 `want96` 而非用户刚选的 `request`，会把用户刚选的 96k 改回旧偏好；但修了也无用，因为路不通。）

**唯一可能绕开的方向**：物理断连 A2DP 再回连——让采样率在**新连接的初始协商**阶段生效，根本不进入 reconfig 路径。但历史 `L2hcOutputFix` 强制重连曾破坏 AVDTP 链路（CID 0x0001 / 回落 AAC），需极其谨慎地限定"仅当前 L2HC 设备、仅用户切采样率时、单次"。在用户重新确认前不动。

**当前收口状态**：本轮所有热切实验代码已从 stack.cpp 回退干净（用 HEAD 覆盖后仅重新施加 `g_preferred_rate` 采样率联动）。Java 层 `registerRateSwitchRenegotiate` + `renegotiateRate` 仍在源码里（证伪状态，待用户决定保留/删除）。

### F.8 物理断连重连方案（16:46–17:10）：采样率场景成功，暴露统一 ROM 缺陷

用户要求：不对单一设备硬编码，而是所有通过注入 L2HC codec 连接的设备；只在**当前 active 的 L2HC 设备**、用户**显式切采样率**时单次触发；多设备不误杀、不震荡、不干扰自动选码。

实现（`L2hcFeature.registerRateSwitchReconnect` + `BluetoothHost.disconnectA2dp/connectA2dp`）：
- codec listener 检测 active L2HC 设备协商采样率真变化 + `nativeLastRateRequest()` 显式请求(2/8)；
- 触发前 `setRatePreference()` 把偏好同步到用户刚选的速率（否则重连按旧偏好建链，白断）；
- `disconnect` → 等 `STATE_DISCONNECTED` → 延迟 800ms `connect`；精确设备地址门控；
- 逐轮修复：① 重连前同步偏好；② 回连时预设目标速率 baseline + 静默期；③ 冷连接 CONNECTED 后 2s 主动建 baseline（解决"第一次切被当基线吞掉"）；④ 静默期/冷却期内有显式请求时仍处理（解决快速连切失败）。

实测：6 次连续切换成功率很高，采样率场景有声。**方案有效，保留**。

**暴露的统一 ROM 缺陷（17:10 未切采样率却"有的歌有声有的歌没声"）**：
- 日志显示换歌/暂停恢复时：`enqueue_callback` 100/s 正常、`lhc_frame_bytes` 正常编码，但 `write_req`（AVDT_WriteReqOpt）只有每 2s 一个孤立探活，不连续发包 → 无声。
- 场景序列：17:09:54 START→有声；17:09:59 SUSPEND；17:10:10 START（恢复）→ enqueue/frame 正常但 write_req 不连续→无声。
- 与采样率 reconfig 的 root cause **同源**：这个 ROM 在 `SUSPEND → START` 恢复时，bta_av_data_path 偶尔不恢复推包给 AVDT。采样率 reconfig、pause→resume、换歌都走这条 SUSPEND→START 路径。
- 物理重连之所以能解采样率场景，是因为它走"全新连接初始协商"，绕开 SUSPEND→START 恢复路径；但 pause→resume 不触发我们的重连（无采样率变化），所以仍偶发无声。
- 排除项：本地 `AHAL_StreamOut_QTI [TF-NOSOUND] ret:-22` 在有声时段同样每秒刷屏，是常态噪音，非原因；两次 START 时 `avdt_scb_verify p_scb->state=3` 相同，非差异点。

**结论**：采样率热切问题已由物理重连方案解决并在源码中保留。"暂停恢复偶发无声"是同一 ROM 缺陷的另一个触发面，需要独立决策是否处理（例如在 detect 到 START 后 write_req 不连续时触发同样的物理重连，但这会扩大 hook 面）。

### F.9 "有的歌有声有的歌没声"定量定位（17:13–17:17）：低频竞态，非数据链问题

用户反馈未切采样率时出现"有的歌有声有的歌没声"，重启蓝牙后恢复。量化统计（6 分钟窗口，15 次换歌）：
- `write_req` / `l2hc_frame_bytes` 日志因预算限制（前 32 条 + 每 200 条采样）在稳态下表现为每 2 秒一个探活，**有声/无声时段日志特征相同** → 之前据此判断"数据链停了"是误读。
- 用不受预算限制的 `enqueue_callback` 做判据：5 次 START 事件后 2s 内均为 198~199 次（满速 100/s），**每次 START 后数据链都恢复**，无一次失败。
- `STARTED, 1 track(s)` 30 次正常；`STARTED, 0 track(s)` 5 次（约 1/3 换歌出现 track 掉 0 的异常窗口）。
- 真正的无声根因链（17:14:55-56）：
  ```
  AHAL_BluetoothAudioPort: state=STARTED, 0 track(s)   ← App AudioTrack 换歌瞬间被拆
  System.err: IllegalStateException: No active audio device found  ← 网易云抛异常
  avrcp SendMediaUpdate: play_state false→true→false 抖动
  BTA_AV_SUSPEND_EVT (LOCAL_SUSPEND_PENDING)
  ```
  App 状态机在 track 重建窗口卡住，A2DP 数据链虽然后来 START 恢复，但 App 已不再往 track 写数据 → 无声。重启蓝牙强制重建整条链路，清零卡住的状态 → 恢复。

**定性**：约 1/3 换歌出现 0-track 异常窗口，其中少数演变成需重启蓝牙的无声 → **低频竞态，非必现**。与采样率热切修复无关；是 App + ROM audio HAL 交互问题，L2HC software encoding datapath 使其更易暴露；main/写死48k 大概率同样存在。修它需在 track 掉 0 + play_state 抖动时强制重连，侵入 App 播放状态，风险高于收益（低频 + 有手动恢复手段），**本轮不处理**。

### F.10 "进开发者设置页偶发断连"——未能复现，按偶发处理（17:20–17:25）

用户反馈：重启手机、耳机正常放歌后，进入开发者选项蓝牙设置页，出现过一次莫名的 A2DP 断开重连。

排查：
- 当时 logcat 显示 17:19:30 A2DP `DISCONNECTED→CONNECTING→CONNECTED`，看似发生在进设置页（17:19:47）之前，一度误判为"重启时蓝牙自身重连"——**这个判断被用户否定**：用户明确说当时已连接并正常出声，是进设置页之后才断的。向用户致歉并重新查。
- 检查我方 `registerRateSwitchReconnect` 触发日志：只有 `baseline rate=8` + `observe`，**没有 `switch_reconnect` / `reconnect_disconnect_sent`**，即采样率重连逻辑没有触发，不是我方主动断连。
- 发现一个**潜在误触发路径**（未证实）：`nativeLastRateRequest()` 返回的是 `prefer_96k_for()` 从 codec 对象 kUser+8 实时读到的值，可能残留上次用户选的 8/2；进设置页时 Settings 读 codec 配置会触发 codec callback 与协商瞬态，若恰好发生采样率差分，reader 拿到残留显式值可能被误判成"用户切换"。这是假设，无日志证据。
- 请用户从干净状态复现两次均未成功；用户决定**按偶发 bug 处理，不再深究**。

**结论**：未复现，无法定性。有日志证据表明我方重连逻辑未触发；潜在误触发路径记为假设。代码未改动（F.8 的物理重连方案已于 bd83ed5 提交）。若日后稳定复现，优先验证"进设置页时 `nativeLastRateRequest` 是否为残留值"，再决定是否在触发条件里加"pref 与 request 不一致且 request 刚变化"的门控。

### F.11 动态码率档位 + 超频档位（17:44–18:06）

用户需求：开发者档位显示改为动态——耳机声明的档位按位置命名（最低=偏重连接质量、最高=偏重音频质量、中间=兼顾），{320,640,960} 中耳机未声明的补成"超频档位"；去重；两档无"兼顾"、一档按连接质量；**选超频档位真跑该值**（用户确认 main 能跑 640/960，960 不稳但打通过）。

实现（跨 native + JNI + Java 三层）：
- native `l2hc_interface.cpp`：新增显示表 `g_display[][2]`（role+kbps）、`build_display()`（声明档位按位置定 role + 未声明固定档补超频 + 去重 + 码率升序）、`display_entries_snapshot()` / `bitrate_for_display_mode()`。mode 直接索引显示表，0=自适应（起点=声明最高档，不用超频）。
- JNI `nativeDisplayEntries()` 返回扁平 `[role,kbps,...]`；`L2hcFeature.broadcastState()` 广播该表代替旧 ladder。
- Settings `L2hcSettingsQualityBridge`：`entries()` 按 role+kbps 渲染；`refresh()` 动态 `setEntryValues(0..N-1)`（档位数可变，固定 5 个会错配）；空表兜底单项自适应。
- 截图实测（耳机报 144/192/320）：显示 6 项——自适应(320)/连接质量(144)/兼顾(192)/音频质量(320)/超频(640)/超频(960)，完全符合预期。选 144 实际 `l2hc_bitrate a=144`，选 640 实际 `a=640`，显示与生效一致。

**踩坑：960 被强制变自适应（mode 5→0）**。诊断日志坐实：`user_change selected=5` 后蓝牙进程 `applied=0`。根因是 `L2hcFeature.setQualityMode()` 里残留旧上限 `mode <= 4`（5 槽位时代），mode=5 被钳成 0；mode=4(640) 恰好在边界内所以正常。改为动态 `clampMode()`（上限 = `displayEntryCount()-1`）；偏好恢复处不能用它（未起流时表为空会清掉持久化的高档位），改为信任保存值靠 native 兜底。修复后实测 `user_change selected=5` → `l2hc_bitrate a=960`、`mode a=5`、`applied=5`，且连续 30s enqueue 满速 200/s、无崩溃/重连/SUSPEND——960 稳定在跑。之前"960 极不稳"很可能就是 mode 反复被钳制跳变的表现。

**另一个发现（非本 bug）**：开机后耳机会连两次。日志显示 18:02:17 首次连接、18:02:35 MIUI `BluetoothAfterCTAInitializer` 执行、18:02:38 蓝牙栈重启（PID 6210→14181）、A2DP 二次连接。是 MIUI 固件开机行为，非我方代码、非内存回收、非耳机问题。

本轮已装最终版（去掉诊断日志），BUILD SUCCESSFUL。代码改动尚未提交。

### F.12 A1/C3 收尾：关掉证伪的 route-fix 双 hook（18:13–18:16）

用户拍板：关掉但保留代码（便于回滚），C3 职责重叠一并理顺。改动：
- `A2dpRouteFix.ROUTE_FIX_STACK_SIDE`、`AudioBrokerRouteFix.ROUTE_FIX_SYSTEM_SERVER`：`true → false`，各加注释说明 2026-12-12 停用原因（从未参与成功闭环，A2 full cycle 独立解决）。开关为编译期常量，mark/clear/install 全部短路，无 property 写入、无 hook 安装。
- `PortRuntime.onSystemServerStarting()`：日志 `stage=routefix event=system_server_starting` 改为 `stage=outfix event=system_server_starting`（反映实际装的是 A2 probe），注释更新为"active fix = OutputRebuildProbe，route-fix kept for rollback but disabled"。
- `BluetoothHost` 两处注释标注 grab 1 已禁用。

验证（18:16 装机重启）：`hookA_hit=0`、`stage=routefix=0`（彻底静默）；A2 full cycle 独立闭环成功——
```
outprobe codec_fallback codec=0x7f000000 → set_apm_state state=0 codec=0x4000000
→ outfix unavailable → set_apm_state state=1 codec=0x7f000000 → outfix available_l2hc
```
坐实下午判断：route-fix 确实冗余，A2 不依赖它。BUILD SUCCESSFUL。

### F.13 fix vs 原作者（main@cc06385）静态对比：跨版本/跨机型能力审查（18:22，手机已拔纯静态）

对比基准：fix 从 main@cc06385 分出（merge-base 已确认），逐文件扫 `*.java/*.cpp/*.h/*.gradle`。源码净变化 33 文件 +2883/-292。

#### 1. ~~【跨机型能力缺失】V1 codec 0x4C36~~ —— 【已废弃·误判】并非能力缺失（18:25 用户指正）

> **状态：废弃，保留历史**。用户明确指正：V1（0x4C36）是早期误判，**真实根因是当时我们没发诱导包（Echo1 negAudioCap），耳机 L2HC 能力没出来**，于是 SEP 只暴露了 0x4C36 这个不完整能力；并非存在一种"只支持 V1 的标准版 FC2"。
> 证据：`docs/auto-connect-race-fix-plan.md:1202` 记录"negAudioCap 置位后，耳机才在 GET_CAP 里通告 L2HC SEP（4C36/4C37）"；18:29 实测握手链完整发出后 `l2hc_encoder_init 96000/960` 正常，0x4C37 全程稳定。诱导包发出后能力自然回 0x4C37，V1 场景不再存在。

- 历史：孤立支线 `1c9caf0` → `b255b3c` → `65525ed(wip)` 曾尝试"支持 V1/16-bit"（按 codec id 选 libl2hc.so + 24→16bit 降采样），基于上述误判。**该支线没有任何分支继承**，tag `backup/b255b3c-20261210` / `backup/wip-4c36-debug-20261210` 指向它。按用户决定：保留 git 历史与 tag 作考古，但标记为废弃，不合并、不参考。
- fix 现状：`kCodecL2hcV1 = 0x4c37` 占位符、`== 0x4c37 && 24bit` 硬检查、Java 硬编码 0x4c37 —— 这些**不是缺陷**，因为诱导包正常发出后耳机只会宣告 0x4C37。无能力缺口。

#### 2. 【跨版本·已增强】system_server hook 安装路径

fix 新增 `onSystemServerStarting()` 回调 + 多进程名兼容（`system` / `system_server` / `android`），并保留 defensive fallback 日志。原作者只靠 `onPackageReady(isFirstPackage())`，在 libxposed api-102 下 system_server 侧从不触发。此项 fix 更健壮。

#### 3. 【跨版本·已增强】native 符号解析与多传输回退

- `elf_symbols.cpp` 保留 `.gnu_debugdata`（MiniDebugInfo）解析，跨 stripping 差异。
- `install_session_restart()` 采用 **AIDL first → 通用 a2dp 回退**（两套 mangled 符号），兼容新旧 transport。
- `install_codec_info()` 同时挂 aidl / 非 aidl 两套 codec_info。

#### 4. 【跨版本·低风险】新增的反射与 DexKit 依赖

- `BluetoothHost.disconnectA2dp/connectA2dp` 用 `getDeclaredMethod("disconnect"/"connect", BluetoothDevice.class)` **硬编码方法名**——与项目"DexKit 特征定位抗改名"的方向不一致。仅在用户切采样率时调用，有 try-catch 保护（失败只记日志、不动作、不误伤），风险低但跨 ROM 可能静默失效（表现为采样率切换不触发重连）。
- 新增 `org.luckypray:dexkit:2.3.0` 依赖；`SystemServerDexKit` 对 services.jar / framework.jar 的 4 个目标做特征定位，且**保留 `getDeclaredMethod` 精确签名作 fallback**（加载失败或命中数 !=1 时回退），跨版本安全。

#### 5. 【行为·非退化】codec 优先级与注册

- `CodecInfo` 新增 `priority` 字段，`SettingsCodecBridge` 从写死 HIGHEST(1000000) 改为写槽位值（L2HC 1200000）——修"走 offload 退化 AAC"，是修复非退化；对 SSC/AELD 保持 `PRIORITY_DEFAULT` = HIGHEST，行为不变。
- SSC/AELD feature 注册（CodecInjectorModule 的 features 列表）与原作者一致，未删减。

#### 6. 【跨版本·潜在】码率档位动态化与超频档

- 档位表 `kBitrateKbps[] = {96,144,192,256,320,528,640,960}` 是硬编码的华为掩码位映射，与原作者固定 5 档相比扩展了范围；超频档 640/960 真跑值，依赖 SEP 容错（已实测本机 960 稳定）。第 1 条 V1 已判定为误判废弃，不构成风险。


### F.18 彻底删除 route-fix 双 hook（20:28，提交 59383ec）

用户确认测试稳定、不再需要回滚保留。F.14 曾将两个开关置 false 并保留代码，本轮进一步删除：
- 删除 A2dpRouteFix.java / AudioBrokerRouteFix.java（共 241 行）
- BluetoothHost 移除 codec callback 里的 mark/clearL2hcSwitch/install 调用，及不再使用的 isOurs()/sameFeeding
- PortRuntime 移除 AudioBrokerRouteFix.install 及回滚注释

实测：a2dp_callbacks installed=1、codec_type installed=3、L2HC 正常 init 96k/960 且持续出帧（frame_bytes=1200）、outprobe codec_fallback 正常、routefix/hookA 日志为 0。无回归。BUILD SUCCESSFUL。净删除 268 行。

**总判定**：跨版本健壮性整体是增强（system_server 回调、多进程名、AIDL 回退、DexKit+fallback）；**无实质能力缺口**——曾以为的 V1/0x4C36 缺口已确认是误判（没发诱导包导致，非真实机型差异），V1 支线标记为废弃保留历史。新增低风险点 disconnect/connect 硬编码方法名已于 F.14 改为动态解析。

### F.14 disconnect/connect 动态解析 + L2HC 采样率能力确认（19:03）

**改动**：`BluetoothHost.disconnectA2dp/connectA2dp` 从硬编码 `getDeclaredMethod("disconnect"/"connect", BluetoothDevice.class)` 改为动态解析 `resolveA2dpConnectMethod()`——精确签名优先，失败则遍历类继承树按特征匹配（方法名精确 + 单参 BluetoothDevice + 返回 void），解析结果打日志 `stage=a2dp_method event=resolved/not_found`，失败抛 NoSuchMethodException 由调用方兜底。消除 F.13 记录的"硬编码方法名跨 ROM 静默失效"风险。BUILD SUCCESSFUL（设备未连接，未装机）。

**L2HC 采样率能力 = 仅 48kHz / 96kHz 两档**：能力掩码 0x14（kRate48kMask=0x04 + kRate96kMask=0x10），`make_config` 单热二选一（0x04 或 0x10），绝无其它采样率。

**"只有 48↔96 互切才断线"是设计如此**：`registerRateSwitchReconnect` 触发需同时满足 ① `prev != rate`（协商采样率真变了）② `request==2||8`（用户显式选 48/96）③ active L2HC 设备 + 非静默/冷却期。切码率(320/640/960)时 rate 不变→不触发重连，走 reconfig + Q6 session_restart 恢复（实测 960→640 切换帧长 1200B→800B 连续无断流）；只有切采样率才物理重连，绕开 ROM reconfig 停 PCM 线程的 bug。

### F.15 L2HC 全采样率支持 + disconnect 返回类型 bug（19:30–19:56）

**编码器权威能力**（反汇编 p60p `libl2hcV2.patched.so`（=项目内 so，md5 dfcfe478）的 `CheckEncParam`，脚本模拟验证）：合法采样率精确 4 档 **44100/48000/88200/96000**；192000/32000/22050 全被拒。位定义（Linux clean-room `a2dp-codec-l2hc.c` + p60p 固件采样率表 @0xc7a48 一致）：44100=0x02、48000=0x04、88200=0x08、96000=0x10。

**发现并修复的隐藏 bug**：旧代码 `kRate96kLegacyMask=0x08` 把 88200 误标为「legacy 96k」；`make_capability` 写 0x08 = 错误地向栈宣告 88.2k 能力。`codec_rate()` 旧逻辑「96k 位→96000，否则 48000」也会把 88.2k 误判为 96k。

**改动（native 全链路，编译通过）**：
- `l2hc_codec_info.h/cpp`：新增 `kRate44100Mask`(0x02)/`kRate88200Mask`(0x08)，`kAnyUsableRate` 覆盖 4 档；新增 `rate_from_mask()`/`mask_from_rate()`；`make_capability` 改 48k；`make_config_for_rate(peer,out,want_hz)` 按显式 Hz 选 CIE（只在该档被耳机声明时采用；192k 等由 mask_from_rate 返回 0 自然忽略），保留 `make_config(peer,out,bool)` 兼容重载。
- `l2hc_codec_state.cpp`：`requested_rate_for()` 取代 `prefer_96k_for()`，读 kUser+8 的 AOSP SAMPLE_RATE 位（1/2/4/8）返回 Hz；`set_audio` 能力按 peer CIE 声明动态登记（只读编码器支持的档）；selected rates 翻译覆盖 4 档。
- `codec_object.h`：补 `kRate44100`=0x01/`kRate88200`=0x04 栈侧位。
- `l2hc_interface.cpp::codec_rate()` 用 `rate_from_mask()` 精确返回 4 档。
- Java：`L2hcFeature` observe 逻辑对 request=1/4（44.1/88.2）直接跳过 48/96 的纠偏/重连逻辑，避免误写偏好。
- **下拉策略**：按用户决定不做系统采样率下拉 hook（与 SSC 一致——SSC 也只认 48/96，不碰系统下拉）。实测选 44.1/88.2 时框架根本不往 kUser+8 写请求（rate_select 的 a 值只有 0/2/8），native 无从得知——这副耳机 selectable 只有 48/96（CIE=0x14），系统层已自然忽略不支持值。

**发现并修复的重连静默 bug（根因是我自己写错，非 ROM 差异）**：19:50 实测切 48/96 音乐断一下但不物理断连，日志 `reconnect_disconnect_error=NoSuchMethodException: A2dpService.disconnect(BluetoothDevice)`。**根因**：此前（F.14）把 disconnect/connect 从硬编码 `getDeclaredMethod("disconnect", BluetoothDevice.class)` 改成动态解析时，我**自己加了 `getReturnType() == void.class` 约束**——硬编码版本根本不检查返回类型、一直是工作的（下午验证过 6 次切换成功），手机也没换过。是我引入动态解析时的多余约束把本可命中的方法排除了。AOSP 的 `A2dpService.disconnect(BluetoothDevice)` 本来就返回 boolean（反编译 `a17/java/2-A2dpService.java:803`），这是从来如此的签名，不是 MIUI 差异。修复：`isConnectReturn()` 接受 void 或 boolean。**这同时说明 F.14「硬编码跨 ROM 可能静默失效」的担忧方向对、但修复引入了新 bug——动态解析的价值应限于方法名抗改名，不该叠加返回类型白名单。**

### F.16 reconfig 优先 + 失败才降级物理重连（20:00–20:06）

**动机**：F.15 实测确认 reconfig+session_restart 切 48/96 在 ~0.8s 内成功且采样率真实切到位，比物理重连（2-3s）更快。原设计"无条件物理重连绕开 reconfig"反而更慢、断连感更强。用户要求改为"reconfig 优先，失败才降级"。

**改动**：
- native（`l2hc_interface.cpp/.h`）：新增全局 `g_last_emit_us`，每成功 emit 一帧更新；外部函数 `ms_since_last_frame()` 返回距上帧毫秒数（从未出帧=0xffffffff）。JNI `nativeMsSinceLastFrame()` → Java `L2hcNative`。
- Java（`L2hcFeature.registerRateSwitchReconnect`）：显式切采样率后不再立即断连，改为 postDelayed poll（间隔 150ms，窗口 1800ms）。连续 3 次 `ms_since_last_frame<=120ms` 判定 reconfig 自愈成功 → 跳过物理重连 + 设静默期；窗口耗尽仍停滞 → 降级原物理断连重连（保留兜底）。新增 `reconfigObserving` set 防重复、断连时清理。`setRatePreference` 保留（两种路径都要按用户选型建链）。

**验证（4 次切换，20:05）**：`req=2→hz=48000`、`req=8→hz=96000` 交替，encoder_init 用真实 Hz 重新 init，`session_restart` 记录旧→新方向。`switch_reconfig_ok` 4/4（polls=7~8，约 1.1s 确认），`switch_reconfig_stalled`=0、物理断连=0、无 A2DP 断连。三层证据（配置/编码器/判定）一致，无"配 96 跑 48"假切换。音乐仍有 ~0.8s 断一下，属 reconfig 固有 suspend 开销，已比物理重连短。BUILD SUCCESSFUL。

**兜底路径端到端验证（20:12，临时诊断开关）**：因 reconfig 全自愈、降级路径无机会跑，临时加 `settings put global l2hc_force_physical_reconnect 1` 强制跳过观察走物理重连。4 次切换全部闭环：`switch_force_physical → reconnect_disconnect_sent → reconnect_disconnected → reconnect_baseline_set → reconnect_connect_sent`，A2DP 状态机 `CONNECTED→DISCONNECTING→DISCONNECTED→CONNECTING→CONNECTED` 完整。重连后 encoder_init 按新选型建链（48k→48000、96k→96000 交替），`disconnect_error=0`/`connect_error=0`。**坐实 F.15 的 boolean 修复真正生效**（`disconnect()` 找得到、调得通），兜底路径不是摆设。验证后已移除诊断开关、`settings delete` 清掉 global 值、代码零净变化（回到 HEAD `cb146d8`）。**已提交 `cb146d8`。**

### F.17 最近改动跨版本兼容性复审（20:16，静态）

范围：bd83ed5/e6b042e/4257720/cb146d8 四个提交。结论：**无新增跨版本兼容降级**，多处反而是增强。逐项：

1. **栈侧采样率常量**：新增 kRate44100=0x01/kRate88200=0x04 与 AOSP BluetoothCodecConfig.SAMPLE_RATE_* 位定义一致（API 26 起未变），无风险。Java 新增 API 仅 SAMPLE_RATE_48000/96000（API 26+）。minSdk/targetSdk 37 本就是隐藏 API 反射模块，按特定版本设计。
2. **kUser+8 偏移**：本轮扩展了解释的位（1/2/4/8），但机制是旧的（bd1c77d/751835d 引入），偏移未变，不新增风险。
3. **CIE rate 位定义**：kAnyUsableRate 从 3 位扩为 4 位（补 0x02=44.1k、把误标 legacy-96k 的 0x08 正名为 88.2k）。make_capability 从错告 0x08 改为 0x04（48k，有真机抓包）。这两处**扩大**了兼容范围而非收窄；对只声明 48/96 的耳机行为不变（0x04 仍可用、96k 由 set_audio 单独宣告）。make_config_for_rate 对未声明/不支持档位有兜底（回落 48k 链），192k/32k 自然忽略。
4. **disconnect/connect 动态解析**：从硬编码 getDeclaredMethod 改为精确签名 + 继承树特征匹配 + 返回类型接受 void/boolean。**抗改名能力比原来强**，无降级（F.15 的 bug 是我引入时的 void 约束写错，已修）。
5. **Settings 动态档位**：新增 setEntryValues 是 androidx.preference 标准 API，DROPDOWN（MIUI 专属类）本就在用，未新增类依赖；MIUI 专有限制是既有的，非本轮引入。
6. **native 帧活跃信号**（g_last_emit_us/ms_since_last_frame）：纯内部原子变量 + 单调时，无符号/偏移依赖，零兼容风险。

**唯一遗留的非兼容问题（逻辑一致性，非跨版本）**：make_config_for_rate 兜底优先级 48k>88.2k>44.1k>96k 与 rate_from_mask 多位置取值 96k>88.2k>48k>44.1k 不一致；正常掩码单热不受影响，仅异常多热掩码时两函数选择不同。可日后统一，非阻塞。

**后续（20:19，已处理）**：用户拍板按 rate_from_mask 统一，make_config_for_rate 兜底顺序改为 96k>88.2k>48k>44.1k（取声明最高档），提交 84d098d。装机验证：回连后默认 48k 被既有纠偏逻辑（Java PREF_RATE_96K 持久化偏好，L2hcFeature:571-610，本轮未动）拉到 96k，96k 下 frame_bytes=1200/write_req 持续、音频链正常，无回归。该 96k 行为是持久化偏好驱动，与本次兜底优先级改动无关。


### F.19 采样率偏好 Hz 全档 + 切换竞态修复（21:00–21:20，提交 f875fb1）

**需求**：PREF_RATE_96K 写死 boolean（只能表达 48/96），改为按耳机声明全档；首次无偏好取耳机最高声明档，用户设定后一直沿用。

**改动**：
- Java PREF_RATE_96K(bool) → PREF_RATE_HZ(int: 44100/48000/88200/96000)，旧 bool 一次性迁移；0=未设置。
- native prefer_96k(bool) → preferred_rate_hz(uint32_t)；JNI nativeSetRate96k(boolean) → nativeSetRateHz(int)。
- trySelect 首次无偏好时按 peerMaxRateHz()（selectable L2HC candidate 最高档）设默认；显式请求 1/2/4/8 全档写回偏好。删 PREF_RATE_96K_RESET 强制 48k 逻辑。
- volatile rateHzCache 堵住 SharedPreferences.apply() 异步落盘窗口。

**竞态修复（多轮迭代，最终职责收敛）**：切48k被写回96k，applied_hz 48→96 反复。先后试过 wantHz 取实际 rate、volatile 缓存、1200ms 时间戳门控、lambda 重读缓存均无效（root: trySelect 与 switch listener 都写采样率、codec callback 中间态）。最终方案：**autoSelect 只负责选 L2HC codec，不再写采样率**；采样率由 switch/纠偏/首次默认三套有门控逻辑管理。一次解决。

**验证（干净日志 logcat_fresh，两次 48↔96）**：偏好写对(48000/96000)、rate_select 采用、session_restart 重建 HAL、OnSessionStarted 正确采样率、reconfig_ok，无写回竞态、无 datapath is not ready。断音 ~0.2-0.3s = AVDTP reconfig 固有时延（stop_audio→OnSessionStarted），非故障。

**旁证（21:36 整机重启后抓到根因）**：开机首次连接+播放音乐时蓝牙进程 SIGTERM(psvc PER) 重启导致白噪音。整机重启 + `adb logcat -b all` 极早期挂载抓到完整证据链：`umms_stat scene=pressure rsn=low_memory free=221M avail=7520M` → 无 am_kill（UMMS 用 kill syscall 直接杀进程组，不走 ActivityManager）→ `kill: send 9 to pid -6148` → `signal 15` → Watchdog 自动拉起 → audio HAL `client has died`。根因 = MIUI UMMS 用 free(221M) 而非 avail(7.5G) 判 low_memory，开机自启风暴触发内存清理，拿 persistent 蓝牙进程开刀（重启成本低）。与模块、采样率切换、符号解析均无关，CrashCatcher 也捕不到（非 crash）。缓解：关不必要开机自启 / 等开机 1-2 分钟。BUILD SUCCESSFUL。
