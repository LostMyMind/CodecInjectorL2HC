# "A2DP 软重连"能否替代 A2 fullCycle — 评估

> 2026-12-14，分支 `fix` @ `9b49bdd`。回答「a2dp软重连」。纯分析，未改产品代码。
> 基于本轮真机反编译 `services.jar`（`AudioDeviceBroker` / `AudioDeviceInventory`）+
> 历史记录（`a2dp-route-fix-plan.md`、`restore-a2dp-route-plan.md`）。

## 0. 结论先行

"A2DP 软重连"有两个具体含义，都不成立：
- **`setActiveDevice(device)` 单设一次**：因 framework 的 `isConnected` 门控 = no-op，**无效**。
- **`setActiveDevice(null) → setActiveDevice(device)`（先撤再设）**：中间的 `setActiveDevice(null)`
  会断 native A2DP datapath（`removeActiveDevice(false)`，用户明令禁止），**等于物理重连**，不软。

⇒ 不存在"既不断物理链路、又能重建 L2HC output"的 A2DP 软重连 API。
唯一能做到的是 framework inventory 层的 unavailable→available（=当前 fullCycle），它已经是"软"的极限。

## 1. 反编译铁证（本轮 `services.jar`）

### 1.1 `setActiveDevice(device)` 单设为什么无效

`AudioDeviceInventory.onSetBtActiveDevice()`（:823）：
```java
DeviceInfo di = mConnectedDevices.get(key);
boolean isConnected = di != null;              // 坏路径：AAC 已在集合里 → true
boolean switchToAvailable = true;
if (isConnected || btInfo.mState != 2) switchToAvailable = false;   // → false
...
case 2:  // A2DP
  if (switchToUnavailable) makeA2dpDeviceUnavailableNow(...);
  else if (switchToAvailable) makeA2dpDeviceAvailable(btInfo, codec, ...);  // 都不进
```
坏路径设备已 AVAILABLE(AAC) → `isConnected=true` → 两个分支都不进 → 什么都不做。
这和"阶段 2 只补 AVAILABLE 是 no-op"是**同一个门控**，已证伪（`direction-a2-full-cycle-plan.md` §1）。

### 1.2 `setActiveDevice(null)` 为什么不允许

`a2dp-route-fix-plan.md:153`（反编译确认）：
> `removeActiveDevice(false)` 在 `A2dpService.java:984` 调 `mNativeInterface.setActiveDevice(null)`，
> 真断 native datapath，等于重启链路（用户明令禁止）。

`setActiveDevice(null) → setActiveDevice(device)` 要先走这一步 → 断 datapath → 退回物理重连级别。
与"软"矛盾，且违反 `restore-a2dp-route-plan.md` / `q6-pcm-liveness-plan.md` 的"不重启蓝牙"约束。

### 1.3 历史上 setActiveDevice 从没真正验证过

`a2dp-route-fix-plan.md:110`：三次 root 实验全失败在"工具路径不通"
（拿不到 `bluetooth_a2dp` binder / 接口类型错 / 掩码地址非法），**从未调到 API**，
不能作为"软重连无效"或"有效"的证据——但反编译门控（1.1/1.2）已足够定论。

## 2. 和已有方案的关系

| 方案 | 是否碰物理链路 | 能否重建 L2HC output | 结论 |
|---|---|---|---|
| `setActiveDevice(device)` 单设 | 否 | 否（isConnected no-op） | 无效 |
| `setActiveDevice(null→device)` | **是**（断 datapath） | 能（connect 路径） | 等于物理重连，禁止 |
| 采样率切换用的 `disconnectA2dp/connectA2dp` | **是**（真 A2DP 断连） | 能 | 已实现但仅采样率兜底用，2-3s |
| 只补 AVAILABLE | 否 | 否（no-op） | 已证伪 |
| **fullCycle（inventory unavailable→available）** | **否** | **能** | ✅ 当前唯一闭环，已是"软"的极限 |

## 3. 为什么 fullCycle 就是"A2DP 软重连"的正确答案

它绕开 `onSetBtActiveDevice` 的 isConnected 门控，**直接调** inventory 的两个方法：
```
makeA2dpDeviceUnavailableNow(address, AAC, false)  // 强行清 mConnectedDevices → isConnected 变 false
makeA2dpDeviceAvailable(btInfo, L2HC, ...)         // 此时 available 走通，用 L2HC 建 output
```
这正是"软重连"想达到的效果——framework 状态机层面断开再连，**但物理链路、配对、其它设备全不动**。
所谓"A2DP 软重连"如果能实现，代码长得就和 fullCycle 一模一样。

## 4. 建议

1. 不引入任何新的 `setActiveDevice` 软重连——无效或违规，二选一。
2. 若目标是"比 fullCycle 更轻"，唯一方向仍是骗 connect 上报
   （`docs/a2-fullcycle-lighter-alternatives.md` §4 方案 A），不是软重连。
3. 维持 fullCycle 为已验证基线。
