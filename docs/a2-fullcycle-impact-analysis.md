# A2 full cycle（system_server 插拔 A2DP）影响面分析

> 2026-12-14，分支 `fix` @ `9b49bdd`。回答 reviewer「system_server 里拔插 A2DP 设备那段，我也不太敢合」。
> 对应 TODO R3。纯代码分析，未改产品代码。

## 1. 这段代码是什么、注入在哪

`core/src/main/java/.../core/OutputRebuildProbe.java`，通过
`PortRuntime.onSystemServerStarting()`（`PortRuntime.java:70-73`）注入 **system_server 进程**
（`scope.list` 的 `system` 项）。三个 hook：

| hook | 目标方法（所在类） | 行为 | 是否改系统状态 |
|---|---|---|---|
| `probeCodecFallback` | `BtHelper.getCodecWithFallback`（services.jar） | 记录 codec；命中 AAC→L2HC 时调 `fullCycle()` | **是**（间接触发 fullCycle） |
| `probeSetDeviceConnectionState` | `AudioSystem.setDeviceConnectionState`（framework.jar APM） | 只记录 `sLastA2dpCodec`，打日志 | 否（只读观察） |
| `fullCycle()`（被上面调用） | 反射 `AudioDeviceInventory.makeA2dpDeviceUnavailableNow` + `makeA2dpDeviceAvailable` | 移除 A2DP(AAC) → 重加 A2DP(L2HC) | **是**（改 APM 状态机 + 音频路由） |

`fullCycle()` 的实际动作（`OutputRebuildProbe.java:301-324`）：
```
makeA2dpDeviceUnavailableNow(address, CODEC_AAC, false)   // APM DISCONNECT，清 inventory 集合
makeA2dpDeviceAvailable(btInfo(L2HC), CODEC_L2HC, "codecinjector_a2")  // APM AVAILABLE，重建 a2dp output/patch
```
目的：修复断连重连首次落 AAC 后切 L2HC 时，MIUI `Ignore calling startSession()` 导致 a2dp output/patch
没用 L2HC 重建、player 落到扬声器（`deviceIds [3]`）的问题。这是当前唯一有效的修复（12-12 闭环）。

## 2. 影响哪些功能（逐项）

### 2.1 触发条件决定了"平时不碰别的 codec"

`fullCycle()` 只在同时满足时触发（`:212-215`）：
- `profile == A2DP`
- `codec == CODEC_L2HC`（0x7f000000）
- `sLastA2dpCodec == CODEC_AAC`（0x4000000）
- `!sInForce`（Handler 线程重入保护）

→ **SSC / AAC-ELD / LDAC / aptX / SBC 的 getCodecWithFallback 都不会触发 fullCycle**，
只有"上一次 A2DP AVAILABLE 是 AAC，这次 fallback 解析出 L2HC"这一狭窄窗口。
门控是运行时状态（codec 身份），不是白名单。

### 2.2 受影响的功能面（真正需要担心的）

虽然触发窄，但 `fullCycle()` 动的是 **system_server 全局音频设备状态机**，影响面是全系统的：

| 功能 | 影响 | 说明 |
|---|---|---|
| A2DP 音乐播放 | **正面**（修复目标） | 坏路径下重建 L2HC output/patch，恢复有声 |
| 蓝牙 SCO / 通话 | 潜在风险 | `makeA2dpDeviceUnavailableNow` 会走 inventory 的 A2DP 移除逻辑；通话切 SCO 时若撞上 fullCycle 时序，可能干扰。hook 里 `state==1 && bt_a2dp` 才记 codec，SCO 不记，但 fullCycle 的 DISCONNECT 不区分当前是否在通话 |
| 多设备 A2DP | 潜在风险 | `fullCycle` 用触发那台设备的 address，但 APM 的 a2dp output 是全局单例；两台 A2DP 设备同时连接时，移除/重加其中一台可能影响另一台的路由 |
| 其它音频输出（扬声器/USB/听筒） | 低风险 | 只针对 bt_a2dp 设备，但 APM 重建 output 会触发全系统 `setForceUse(FOR_MEDIA)` 重算，瞬时可能抖动 |
| 媒体音量/焦点 | 低风险 | output 重建会导致该 player 短暂重路由（实测断音约一个 reconfig 周期） |
| 系统稳定性 | **reviewer 的核心顾虑** | 反射调用的是 **private** 方法（`setAccessible(true)`），签名来自 DexKit 特征匹配 + 精确签名兜底；ROM 升级若改了这些私有方法语义/签名，DexKit 可能匹配错或调用抛异常（有 try-catch 兜底，最坏是该次修复失效，不会崩 system_server） |

### 2.3 安全边界（已有的防护）

- `PROTECTIVE` 异常模式 + hook 内 try-catch：`getCodecWithFallback` / `setDeviceConnectionState` 的 hook 绝不影响原调用方。
- `sInForce` ThreadLocal 防重入：fullCycle 自己触发的 `setDeviceConnectionState` 回调不会再次 fullCycle。
- 只读 hook（setDeviceConnectionState）不改返回值。
- DexKit 无方法名依赖 + 精确签名兜底，ROM 兼容性已有加固。

## 3. 结论：reviewer 不敢合的合理点

**它不是采样率切换的代码**（采样率切换走 `L2hcFeature.registerRateSwitchReconnect`，纯 framework preference API），
**也不碰 SSC/AAC-ELD 的选择逻辑**。真正让 reviewer 犹豫的是两点：

1. **在 system_server 里反射调用 AudioDeviceInventory 的 private 方法改 APM 状态机** —— 这是系统核心音频路由，
   不是模块自己的进程；虽然门控窄 + 有异常兜底，但一旦 ROM 行为差异导致时序问题，影响的是全系统音频。
2. **触发链不止一条**：断连重连会走它；采样率切换的物理重连（reconfig 失败降级）也会借道它——
   一次改动被多条路径触发，回归面比表面大。

## 4. 三条处置路径（待用户/maintainer 决策，不自顾动手）

1. **默认关**：`FORCE_FULL_CYCLE=false`，作为可选实验开关，默认不合入生效路径。
2. **拆独立 PR**：主 PR 只合 R1（so）+ R2（隔离），A2 fullCycle 单独评审。
3. **补证据再合**：做 SSC/AAC-ELD + SCO 通话 + 多设备 + 冷启的完整回归，证明无副作用。

## 5. 现有实测证据（12-12 闭环）

坏路径（`Ignore calling startSession()` 指纹）下：
`outfix unavailable/available_l2hc` → `createAudioPatch` → `deviceIds` 蓝牙 + `STARTED 1track` → 有声。
12-14 隔离改动后 L2HC 复测有声、`session_restart` 正常、无回归（见工作日志）。
但 SSC/AAC-ELD/SCO/多设备场景下 fullCycle **未做专项回归**——这正是需要补的证据。
