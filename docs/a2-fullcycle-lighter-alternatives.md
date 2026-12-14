# A2 full cycle 的更轻替代方案评估

> 2026-12-14，分支 `fix` @ `9b49bdd`。回答「插拔有没有更轻的方法替代」。
> 基于真机反编译 `services.jar`（jadx 1.5.6，本轮拉 `/system/framework/services.jar` 40MB 反编译
> `AudioDeviceInventory` / `AudioDeviceBroker` / `BtHelper`）与历史失败日志。纯分析，未改产品代码。

## 0. 一句话结论

**framework 确实有"原地更新 codec、不摘设备"的轻量 API（`handleDeviceConfigChange`），
但它对 L2HC 返回 -38 失败 → 这条路已被实测堵死，这正是当年被迫做完整 unavailable→available 的原因。**
更轻的替代只剩一条方向：骗 framework 走 connect 路径（抓手 1，栈侧），
但它**同样要动 system_server 或栈侧上报**，只是把"反射改 APM 状态机"换成"改一个上报参数"——
风险更低但并非零，且需要重新真机验证。

## 1. 现状：fullCycle 为什么重

`OutputRebuildProbe.fullCycle()` 反射调两个 private 方法：
```
makeA2dpDeviceUnavailableNow(address, AAC, false)  // APM DISCONNECT + 清 inventory 两集合
makeA2dpDeviceAvailable(btInfo, L2HC, "...")       // APM AVAILABLE + 重建 a2dp output/patch
```
重在一个**完整的设备摘除→重建周期**，动的是全局 APM 状态机（详见
`docs/a2-fullcycle-impact-analysis.md`）。

## 2. framework 已提供的轻量入口（新发现，本轮反编译确认）

`AudioDeviceInventory.java:899 onBluetoothDeviceConfigChange(btInfo, codec, codecChanged, event)`
是 framework 处理"同一设备 codec 变化"的官方路径，其中：
- `:941` 原地改 `di.mDeviceCodecFormat = codec`（inventory 集合更新，**不摘设备**）
- `:963` 调 `mAudioSystem.handleDeviceConfigChange(device, address, name, codec)`
  —— **APM 侧原地更新 codec，不重建 output**
- 成功则 `delayMs=500`（`:974`）；失败则 `:986` 兜底 `setBluetoothActiveDevice(state=0)` → 扬声器

这正是理想中的"轻量替代"——**但坏路径里它失败了**。

## 3. 为什么轻量路走不通（已证伪，非未验证）

日志铁证（`docs/a2dp-route-fix-plan.md` §1）：
```
21:13:08  codec=L2HC  state=2  直接握手(connect 路径)      ✓ 有声
21:14:12  codec=L2HC  state=2  直接握手(connect 路径)      ✓ 有声
21:14:53  codec=L2HC  handleDeviceConfigChange FAILED      ✗ state=0 → 扬声器
```
`route-fix-teardown-and-build.md:101` 复现：`APM handleDeviceConfigChange failed codec=AUDIO_FORMAT_(2130706432) -38`。

分派点（`AudioDeviceBroker.java:903-913`）：
```
previousDevice == newDevice（AAC→L2HC 就是同一设备）
  → isBtDeviceConnected=true（AAC 已在 mConnectedDevices）
  → msg11 config-change 路径 → handleDeviceConfigChange(L2HC) 失败 -38
冷启动时设备未连 → msg46 connect 路径 → makeA2dpDeviceAvailable(L2HC) 成功
```
**同一个 L2HC codec：connect API 成功、config API 失败。** -38 是 APM 对 vendor codec
config change 的拒绝（`AUDIO_FORMAT_(2130706432)` = 0x7f000000 = L2HC framework codec），
MIUI 的 APM 不支持对已 AVAILABLE 设备原地改 vendor codec。这是 ROM 限制，不是我们参数传错。

⇒ 结论：**直接调 `handleDeviceConfigChange` 或 hook 它放行，都救不了**——APM 根本不认。
（`a2dp-route-fix-plan.md:59` 曾提过 hook 它跳过兜底，但那只能避免 state=0，
  无法让 output 用 L2HC 重建，torch 没验证有效。）

## 4. 唯一更轻的方向：骗 framework 走 connect 路径（抓手 1）

既然 connect 路径对 L2HC 已证成功，更轻的做法是让 AAC→L2HC 被上报成"新连接"，
走 framework 原生的 `makeA2dpDeviceAvailable(L2HC)`，而不是我们反射调用。

### 方案 A（栈侧 hook，推荐优先评估）
- hook `A2dpService.codecConfigUpdated(device, status, boolean)`：读 `status.getCodecConfig()`，
  用现有 `CodecInfo.matches()` 判断 L2HC（运行时状态、无白名单），命中置 `g_l2hcSwitching`。
- hook `AudioManager.handleBluetoothActiveDeviceChanged(prev, new, info)`：
  若 `g_l2hcSwitching` 且 `prev == new`，把 arg1 prev 改成 `null` → broker 判 previous=null
  → 走 msg46 connect 路径 → framework 自己用 L2HC 建 output/patch。
- **只改一个 Java 参数**，不碰 APM 私有方法、不碰物理链路、不动 inventory 状态机。
- 门控放 `finally` 复位；hook 限定 A2DP profile。

**相比 fullCycle 更轻的理由**：不反射 private 方法、不手动维护 inventory 集合一致性、
不自己拼 BtDeviceInfo。framework 走的是它自己的健康路径，副作用（音量/焦点/suspend）
由 framework 按原生流程处理。

**代价/风险**：
- 仍在 system_server hook（`AudioManager`），scope 不变；但 hook 是"改参数"而非"调私有方法"，异常面小。
- 需要重新真机验证：骗成 connect 后是否真有声、`deviceIds` 是否蓝牙、有无二次上报冲突。
- `A2dpService` 与 `AudioManager` 跨进程（一个在 com.android.bluetooth、一个在 system_server），
  门控标志跨进程传递是个工程难点（历史方案用 system property 联动，需评估时序）。

### 方案 B（system_server 单点 hook）
hook `AudioDeviceBroker.queueOnBluetoothActiveDeviceChanged`，same-device 分支强制走 connect。
门控难点：该方法的 `BtDeviceChangedData` 无 codec 字段，需跨进程传协商状态。
代价同 system_server hook（崩溃=framework 重启）。

## 5. 方案对比表

| 方案 | 做法 | 改 APM 私有方法? | 跨进程门控 | 已验证 | 风险 |
|---|---|---|---|---|---|
| 现状 fullCycle | 反射 unavailable+available | 是 | 否（同线程） | ✅ 有声闭环 | 中（动全局状态机） |
| handleDeviceConfigChange | 原地更新 codec | 否 | 否 | ❌ -38 失败 | 堵死 |
| 方案 A 栈侧骗 connect | 改上报参数 prev→null | 否 | **是**（难点） | 未验证 | 低-中 |
| 方案 B system_server 骗 connect | hook broker 改路径 | 否 | **是** | 未验证 | 中 |

## 6. 建议

1. **不要直接换掉当前 fullCycle**——它是唯一已闭环的修复。先把方案 A 作为
   `FORCE_CONNECT_PATH` 独立开关 + 单变量实验，与 fullCycle 互斥（二选一），
   在坏路径上验证能否同样达成"有声 + deviceIds 蓝牙 + STARTED"。
2. 验证通过再考虑替换；验证不过保留 fullCycle。
3. 方案 A 的跨进程门控是主要工程点：可用 `Settings.Global` / system property 由栈侧写协商状态、
   system_server hook 读，但要处理时序（写入早于上报）。
4. 无论哪种，都要补 SSC/AAC-ELD/SCO/多设备回归（见 `a2-fullcycle-impact-analysis.md` §4）。

## 7. 待落 TODO（若用户认可方向）

- [ ] 方案 A 可行性验证：反编译确认 `AudioManager.handleBluetoothActiveDeviceChanged` 可被 hook、
      prev→null 是否真走 msg46；跨进程门控时序设计。
- [ ] 单变量实验：`FORCE_CONNECT_PATH` 开关，与 fullCycle 互斥，坏路径验证判据同 §6。
