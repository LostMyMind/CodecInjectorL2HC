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
