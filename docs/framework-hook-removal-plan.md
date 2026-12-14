# 系统框架 Hook 全量盘点与移除/移植可行性

> 2026-12-14 13:05，用户问："现在对 hook 系统框架实现的功能还有哪些，能否全拿掉或者移植。"
> 前置状态：第一轮 `kRespectPeerCodec=true`（停强切）真机 PASS；
> 采样率 bug 已定位为实验自伤并回退（`kSessionRestartOn=true`，§5.19 验证 PASS）。
> **13:10 用户拍板「先删 A2 + system scope」，已实施 + 真机回归 PASS（见文末 §6 验证）。**

## 6. 真机回归结果（2026-12-14 13:17，✅ 4 项全 PASS）

新 APK md5 `9318378e`（删 A2 + scope 缩到 5 项），刷入 `ed35afed` + 整机 reboot（boot 13:15:03）。采集 `/tmp/exp_remove_a2.log`。

| 回归项 | 结果 | 铁证 |
|---|---|---|
| **1. system 作用域消失 + 注入正常** | ✅ | `outfix`/`system_server_starting`/`outprobe` 打点 **全 0**；蓝牙进程(pid 9989) codec_type/status_type/echo/sdp/l2hc vendor/encoder 全装、`control registered=1` |
| **2. L2HC 首连/重连有声** | ✅ | 耳机 13:16:10 回连，priority 协商 L2HC；`Ignore calling startSession` 出现 1 次但**无 A2 也恢复**：`StartRequest`→`BTA_AvStart`→`STARTED 1 track`→播放 `2 track`；player `piid:95/111 deviceIds:[54]` 蓝牙、`state:started`；全程 `outfix=0` |
| **3. 采样率 48↔96 自愈** | ✅ | 4 次切换 port rate 全跟随（48→96→48→96）；每次 `session_restart` 触发、track 掉 0 后 ~27ms 自愈回 1→`StartRequest`→`BTA_AvStart`→`BTA_AV_START_EVT`→`STARTED`；`switch_reconfig_stalled=0`、`reconnect_disconnect_sent=0`（纯 session_restart 自愈，物理重连兜底没用）；`outfix=0` |
| **4. SSC/AAC-ELD 无回归** | ✅（静态） | 三 codec 全注册 `codec_bound b=16/17/18`；设置进程(pid 16984) bridge 全注入（settings_codec/quality/l2hc/airpods、`inserted order=60`）；全程 `outfix=0`，不依赖 A2 |

**硬红线核验（用户不接受 AAC 降级）**：采样率切换后 `ReportSourceCodecState priority=1000000`（HIGHEST，非 L2HC 槽位 1200000）一度疑似退化，实查证伪——
- `session_type=A2DP_SOFTWARE_ENCODING`、`BTAudioProviderStub streamStarted`、`AHAL start` → **软件编码，非 offload**（`is_hal_offload` 探测后回落）；
- 我方 `l2hc_encoder_init a=96000` + `l2hc_encoder_bitrate a=640` 正常 → vendor 编码器在跑，未退化 AAC；
- `A2DP_CodecEquals: unsupported codec id 0x4c37027dff` → 协商的正是 L2HC（`0x4c37`）。
priority=1000000 是 `setCodecConfigPreference` 写偏好时规格化到 HIGHEST 的既定行为，历史 8/8 成功样本一致，非降级。

**验收缺口**：SSC(Buds4 Pro)/AAC-ELD(AirPods) 真机连接未做（手边无耳机），仅静态验证 hook 注册正常。按用户约定，这不算完整回归，合 main 前需补。

**设备当前状态**：删 A2 版 `9318378e`，已 reboot，L2HC/96k/有声，scope 5 项无 `system`。

## 1. 作用域（scope.list）全量盘点

`app/src/main/resources/META-INF/xposed/scope.list` 共 6 项，按"是否 hook 系统框架"分三类：

| scope | hook 实现 | 功能 | 是否 system_server / framework |
|---|---|---|---|
| **`system`** | `OutputRebuildProbe` + `SystemServerDexKit` | **A2 fullCycle**：codec 身份 AAC→L2HC 时 `unavailable(AAC)→available(L2HC)` 重建 a2dp output/patch | ✅ **唯一**真正注入 system_server、反射 framework 私有 `AudioDeviceInventory`/`AudioSystem` |
| `com.android.settings` | `SettingsCodecBridge` + `SettingsQualityBridge` + `feature.onSettings` | 让设置/开发者选项识别并显示注入的 vendor codec（L2HC/SSC/AAC-ELD）与空间音频选项 | ❌ 系统 App，非 framework；hook 的是 Preference UI 类 |
| `com.samsung.accessory.budsunitemgr` / `paranmgr` | `BudsSettingsBridge`（SscFeature） | 三星 Buds 空间音频设置页开关 | ❌ 第三方厂商 App |
| `com.android.bluetooth` / `com.xiaomi.bluetooth` | `CodecTypes`/`BluetoothHost`/各 CodecFeature/`PoseLink` + 全部 native | 核心：codec 注入、协商、采样率、空间音频数据 | ❌ 蓝牙进程（其中 `CodecTypes` hook 平台类 `android.bluetooth.BluetoothCodecType.createFromType`，但运行在蓝牙进程内，不算注入 framework） |

**结论：真正"hook 系统框架"（system_server + framework 私有 API）的只有 A2 一处**，其余都是系统/厂商 App 的 UI 层 hook 或蓝牙进程内 hook。

## 2. A2（system scope）：能全拿掉，无需移植

### 2.1 当前已是死代码（铁证）
- A2 触发门控（`OutputRebuildProbe.java:258`）：`FORCE_FULL_CYCLE && codec==L2HC(0x7f000000) && last==AAC(0x4000000)`。
- 当前验证日志 `/tmp/exp_restore_session.log` 里 4 次 `codec_fallback` **全部是 `codec=0x7f000000 last=0x7f000000`**（L2HC→L2HC），`last=AAC` **一次都没有**。
- 原因：第一轮 `kRespectPeerCodec=true` 停掉强切后，codec 身份不再发生 AAC→L2HC 切换 → A2 的输入源已断流。
- 采样率 bug 也已澄清（§5.18-5.19）：靠蓝牙进程 native `session_restart` 自愈，与 A2 无关。
- ⇒ A2 现在**永远不会触发**，是纯死代码。

### 2.2 能否移植到蓝牙进程：不能，也不需要
- A2 的能力本质是调用 `AudioDeviceInventory.makeA2dpDeviceUnavailableNow/Available` 和 `AudioSystem.setDeviceConnectionState`——**这些私有 API 只存在于 system_server 进程**，蓝牙进程里根本没有这些类，无法移植。
- 它修的场景（AAC→L2HC 强切撞 ROM `Ignore calling startSession()` → player 卡 `[3]` → 需 `unavailable→available` 重路由）在"尊重耳机"范式下不再发生，所以也**不需要移植**。
- 历史上所有"更轻替代方案"（`a2-fullcycle-lighter-alternatives.md`）已证伪：framework 两道门控（`isA2dpConnected && state==2` 跳过 + Inventory `isConnected→switchToAvailable=false`）把蓝牙进程侧的重路由全挡住，必须以 system_server 身份才能做。

### 2.3 移除清单（一个独立提交）
1. `CodecInjectorModule` 删 `onSystemServerStarting` override；
2. `PortRuntime` 删 `onSystemServerStarting()`、`SYSTEM_SERVER` 常量、`systemServerProcess` 字段及 `onModuleLoaded`/`onPackageReady` 里的相关判断（onPackageReady 的 system 分支本来就是 no-op）；
3. 删 `OutputRebuildProbe.java`、`SystemServerDexKit.java`（全库仅 A2 用，已确认无其他调用）；
4. `scope.list` 删 `system` 一项；
5. HANDOVER / TODO 的 R3(fullCycle 去留)、作用域说明同步更新。

### 2.4 收益
砍掉 reviewer 最不放心的整块：整机 system_server 注入、私有 `AudioDeviceInventory` 反射、DexKit 搜 framework 方法、按地址门控 `sCodecByAddress`、双设备串台风险——全部消失。模块退化为纯蓝牙进程 + 系统/厂商 App UI 层注入，攻击面与 ROM 兼容性风险断崖式下降。

## 3. Settings / 三星 mgr scope：不是 framework，拿掉=丢功能展示，且无法移植

- **Settings scope**：`SettingsCodecBridge`/`SettingsQualityBridge` hook 设置 App 的 Preference 类（`getListValues`/`getCurrentIndex`/`onPreferenceChange` 等），让开发者选项能看到并切换注入的 codec。拿掉后**音频功能不受影响**，但设置页不再显示这些 codec 选项。它必须 hook 设置 App 的 UI，无法移植到蓝牙进程。
- **三星 mgr scope**：`BudsSettingsBridge` hook 三星 Buds 管理器 App 的空间音频开关。拿掉后失去设置页的空间音频开关（调试 broadcast `SPATIAL_ON/OFF` 仍可用）。同样无法移植。
- 这两类是**产品展示取舍**，不是 bug 修复，也不是"碰 framework"。是否保留由用户按 PR 精简目标决定，与"拆 system scope"是两件事。

## 4. 推荐动作（待用户拍板，未动手）

1. **先删 A2 + 缩 `system` scope**（§2.3）——死代码、零功能损失、收益最大，且直接服务"移除 A2 拆 framework hook"的初衷。
2. **Settings / 三星 scope 保留**——它们不是 framework hook，拿掉会丢功能展示；若追求极致精简再单独评估。
3. 删除后真机回归：关/开 L2HC 开关各 ×3、SSC/AAC-ELD 各一轮、采样率 48↔96 一轮，确认无隐藏依赖（尤其确认没有别的地方偷偷依赖 system_server hook——已确认没有）。

## 5. 待验证 / 边界（诚实标注）
- **已证实（代码 + 日志）**：system_server hook 唯一=A2；A2 门控 `last=AAC` 当前零命中；采样率自愈只依赖蓝牙进程 native `session_restart`；framework 私有 API 依赖仅 `OutputRebuildProbe`/`SystemServerDexKit` 两文件。
- **需真机回归**：删 A2 后蓝牙首连/重连、双设备、SSC/AAC-ELD 无回归。
- **未做**：本方案未改任何代码，等待用户确认后作为独立提交实施。
