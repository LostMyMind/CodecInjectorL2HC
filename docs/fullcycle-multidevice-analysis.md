# fullCycle 的触发范围与多设备影响分析

> 2026-12-14，分支 `fix` @ `9b49bdd`。回答「fullCycle 针对新连接/切采样率的 L2HC 吗，会影响其他耳机吗，多连接怎样」。
> 基于 `OutputRebuildProbe.java` 代码逐行分析。纯分析，未改代码。

## 0. 结论先行

- **触发对象**：fullCycle 只针对"codec 身份从 AAC→L2HC 切换的那一次 A2DP fallback"，
  即坏路径的首次 L2HC 建链。它**不是**给"新连接的 L2HC 耳机"普遍触发的（健康冷连走 connect 路径，
  codec 从一开始就是 L2HC，没有 AAC→L2HC 跳变，不触发）。
- **采样率切换**：48↔96 本身**不触发** fullCycle（触发条件与 rate 无关）。只有采样率切换降级到
  **物理重连**、且重连后首次协商落 AAC→L2HC 时才借道触发。
- **会不会影响其他耳机**：正常情况下不会——目标设备取触发那台（`chain.getArg(0)`），门控窄。
  **但多设备并发时有一个真实隐患**：门控状态 `sLastA2dpCodec` 是**全局单例、不带设备地址**，
  多设备 A2DP AVAILABLE 事件会互相覆盖，理论上可导致串台误触发。当前单设备无法复现，需回归验证。

## 1. fullCycle 触发条件（逐行）

`probeCodecFallback`（`:197-221`）hook `BtHelper.getCodecWithFallback`，命中条件全部满足才触发（`:212-215`）：
1. `profile == A2DP(2)`（`:202`）——其它 profile 直接 return
2. `codec == CODEC_L2HC(0x7f000000)`（`:212`）——本次 fallback 解析出 L2HC
3. `sLastA2dpCodec == CODEC_AAC(0x4000000)`（`:213`）——上一次 A2DP AVAILABLE 是 AAC
4. `!sInForce`（`:214`）——非自身重入

→ 语义 = "上一次 A2DP 设备是 AAC，这次要切到 L2HC"。这正是坏路径的 AAC→L2HC 身份跳变。

**fullCycle 作用的目标设备**：`chain.getArg(0)`（`:215`）= 本次 fallback 的 BluetoothDevice，
即触发切换的那台 L2HC 耳机。`fullCycle()` 内部用 `device.getAddress()`（`:307`）做 unavailable/available，
不会动别的地址。

## 2. 针对哪些场景（回答"新连接 / 切采样率"）

| 场景 | 是否触发 fullCycle | 原因 |
|---|---|---|
| **健康冷连 L2HC**（首次协商就是 L2HC） | ❌ 不触发 | 没有 AAC→L2HC 跳变；`getCodecWithFallback` 首次直接返回 L2HC，`sLastA2dpCodec` 不是 AAC |
| **坏路径**：断连重连首次落 AAC→切 L2HC | ✅ 触发 | 正是 `Ignore calling startSession()` 场景，A2 修复目标 |
| **48↔96 采样率切换**（reconfig 自愈，占多数） | ❌ 不触发 | 走 `L2hcFeature.registerRateSwitchReconnect` 的 reconfig 路径，codec 身份不变、rate 变，触发条件与 rate 无关 |
| **48↔96 降级物理重连后首次协商落 AAC→L2HC** | ✅ 借道触发 | 物理重连后走新连接协商，若首次落 AAC 再切 L2HC，命中同样条件 |
| 其它 codec（SSC/AAC-ELD/LDAC/aptX/SBC） | ❌ 不触发 | `codec == L2HC` 门控挡掉 |

## 3. 多设备并发的风险（重点）

### 3.1 门控状态 `sLastA2dpCodec` 是全局单例（`:51`）
```java
private static int sLastA2dpCodec;   // 无设备地址维度
```
它在 `probeSetDeviceConnectionState`（`:278-280`）里被更新：
```java
if (state == 1 && dev.contains("bt_a2dp")) {
    sLastA2dpCodec = codec;          // 任何 A2DP 设备的 AVAILABLE 都写，不区分是哪台
}
```
fullCycle 成功后也写它（`:317` `sLastA2dpCodec = CODEC_L2HC`，去重）。

### 3.2 串台场景（理论，需实测确认）
假设两台 A2DP 设备 A(L2HC) 和 B(AAC) 同时连接：
1. B 的 AAC AVAILABLE → `sLastA2dpCodec = AAC`
2. A 发生一次 `getCodecWithFallback` 返回 L2HC（可能只是常规查询，非真正的身份切换）
3. 门控 `codec==L2HC && sLastA2dpCodec==AAC` 满足 → 对 A 触发 fullCycle

问题在于：第 2 步的 fallback 未必是"AAC→L2HC 身份跳变"，可能只是 B 的 AAC 事件把全局状态改成了 AAC，
而 A 的任何 L2HC fallback 都被误判。后果是对 A 做一次多余的 unavailable(AAC)+available(L2HC)——
A 本来就是 L2HC，unavailable 传的却是 AAC，可能短暂断音/路由抖动。

### 3.3 缓解现状
- `fullCycle` 用触发设备的 address（`:307`），不会错误操作到 B 的地址——**误伤的是 A（触发设备）自己被多切一次**，
  不是把 B 的音频切走。
- 有 `sInForce` 防重入、`PROTECTIVE` 异常模式、try-catch 兜底，最坏是一次多余 cycle + 瞬断，不会崩。
- 当前设备只有一台连接（实测 `Connected count: 1`），该场景未复现。

### 3.4 若要修（待决策，不在本次改动）
把 `sLastA2dpCodec` 从全局 int 改成 **按设备地址映射**（`Map<String,Integer>`），
AVAILABLE 更新时按地址存，fallback 门控按触发设备的地址读。这样多设备互不串台。
这是独立单变量改动，带开关，需多设备实测验证。

## 4. 回答汇总

- **针对新连接的 L2HC 耳机？** 只针对"坏路径首次协商落 AAC→切 L2HC"的那台，健康冷连不触发。
- **针对切采样率的 L2HC？** 直接切不触发；只有降级物理重连后复现 AAC→L2HC 才借道触发。
- **影响其他耳机？** 目标设备正确，不主动操作其它地址；SSC/AAC-ELD/LDAC 的 codec 门控挡掉。
- **多连接风险？** 有一个真实隐患——`sLastA2dpCodec` 全局无地址维度，多 A2DP 设备 AVAILABLE 事件可能串台，
  导致对触发设备多余触发一次 cycle（瞬断）。当前单设备未复现，需多设备回归；根治是按地址区分门控状态。
