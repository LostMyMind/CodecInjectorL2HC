# 方向 A2：完整 unavailable→available 周期，状态一致地重建 L2HC output

> 2026-12-12 落盘。承接 `direction-a-output-rebuild-plan.md`：阶段 2「补一次 AVAILABLE」
> 实测失败（APM 在设备已 AVAILABLE 下视为 no-op，deviceIds 仍掉 [3]）。
> 本文是 A2 方案，**待用户过目**，不改代码。C 方向已永久拉黑。

## 1. 为什么补一次 AVAILABLE 不够（已证伪）

阶段 2 只调 `AudioSystem.setDeviceConnectionState(ada, AVAILABLE, L2HC, false)`，
APM 收到（`set_apm_state state=1 codec=0x7f000000`）但：
- 设备当时仍在 `AudioDeviceInventory.mConnectedDevices` / `mApmConnectedDevices`（AAC 那次连的），
- APM 视角设备已 AVAILABLE，重复 AVAILABLE 是 no-op（第二次返回 1），
- 不会拆旧 AAC output、不会用 L2HC 重开 a2dp output → 无 registerPort/patch → deviceIds 掉 [3]。

要重建，必须先让 inventory + APM 一致地「断开」，再一致地「连接」，且新连接用 L2HC codec。

## 2. 反编译确认的状态机（HyperOS 4 / jadx_svc AudioDeviceInventory）

### makeA2dpDeviceUnavailableNow(address, codec, deviceSwitch)  — 2395 行
```
setDeviceConnectionState(ada(128,address), 0=DISCONNECT, codec, deviceSwitch)  // APM 拆设备
removeTrackedConnectedDevice(key, true)   // 同时清 mConnectedDevices + mApmConnectedDevices
clearAvrcpAbsoluteVolumeSupported / checkIsNeedMute / isA2dpDeviceConnected=false
```
→ 状态一致地把 A2DP 设备从 inventory 和 APM 一起移除。

### makeA2dpDeviceAvailable(btInfo, codec, eventSource)  — 2177 行
```
setParameters("bluetoothlowlatencystatus=...")
setBluetoothA2dpOnInt(true,...)
res = setApmDeviceConnectionAvailable(ada, codec, false)
    → AudioSystem.setDeviceConnectionState(ada, 1=AVAILABLE, codec, false)  // APM 建设备
if res==1 → 失败返回
trackDeviceApmAvailable(res, di, ...) → trackConnectedDevice(di,true) // 加回 mConnectedDevices + mApmConnectedDevices
isA2dpDeviceConnected=true / clearA2dpSuspended / postAccessoryPlugMediaUnmute
```
→ 状态一致地加回，且用传入 codec（我们用 L2HC）经 APM 建 a2dp output / registerPort / bluetooth patch。

## 3. 方案（单变量 + 编译期开关）

新增开关 `FORCE_FULL_CYCLE`（默认 false，确认后 true）。复用 `FORCE_L2HC_AVAILABLE=false`
（关掉阶段 2 的半吊子补调用）。门控仍是运行时 codec：上次 A2DP AVAILABLE 是 AAC、
本次 `getCodecWithFallback` 返回 L2HC。不写设备白名单，不碰物理链路。

### 3.1 hook 点：保持 `BtHelper.getCodecWithFallback`

它在坏路径每次 AAC→L2HC 切换时被调用（阶段 1/2 均已证），且运行在
**BrokerHandler 线程**（AudioDeviceBroker msg7 处理链），正好是操作 inventory 的安全线程。

### 3.2 反射拿实例

```
AudioDeviceBroker.mDeviceInventory          -> AudioDeviceInventory 实例   (private final)
AudioDeviceInventory.makeA2dpDeviceUnavailableNow(String,int,boolean)     (private)
AudioDeviceInventory.makeA2dpDeviceAvailable(BtDeviceInfo,int,String)     (private)
BtDeviceInfo(BluetoothDevice,int,int,int,int) = (device, profile=2, state=2, musicDevice=0, audioSystemDevice=128)
```
`AudioDeviceInventory` 实例怎么从 hook 拿到：`getCodecWithFallback` 是 BtHelper 的方法，
但 BtHelper 与 AudioDeviceBroker 无直接引用。方案：另 hook `AudioDeviceBroker` 的某个实例
方法（如 `queueOnBluetoothActiveDeviceChanged`，我们已有 hook）缓存 `chain.getThisObject()`
为静态 `sBroker`，再从 sBroker 反射取 mDeviceInventory。AudioBrokerRouteFix 已经在
system_server 装了 queue hook，可在那里顺带缓存 broker 实例。

### 3.3 执行序列（在 getCodecWithFallback hook 内，AAC→L2HC 命中时）

```
1. sInForce=true（防重入，避免 setDeviceConnectionState 的嵌套 hook 再次触发）
2. address = device.getAddress()
3. makeA2dpDeviceUnavailableNow.invoke(inventory, address, CODEC_AAC, false)
   —— 摘掉 AAC：APM DISCONNECT + inventory 两集合清除
4. btInfo = new BtDeviceInfo(device, 2, 2, 0, 128)
5. makeA2dpDeviceAvailable.invoke(inventory, btInfo, CODEC_L2HC, "codecinjector_a2")
   —— 用 L2HC 重建：APM AVAILABLE + inventory 两集合加回 + 建 a2dp output/patch
6. sLastA2dpCodec = CODEC_L2HC（去重）
7. sInForce=false
```

## 4. 风险与对策

- **framework 后续仍会走 msg7/onSetBtActiveDevice**：我们在 getCodecWithFallback（msg7 内部、
  onSetBtActiveDevice 之前）做完 cycle 后，framework 的 onSetBtActiveDevice 因
  `isConnected`（我们已 remove 又 add 回去，state 仍连）可能 no-op 或重复。需在日志确认
  没有二次 makeA2dpDeviceAvailable 冲突。若冲突，改为 hook onSetBtActiveDevice 拦截后续调用。
- **短暂中断**：unavailable→available 会动音量/焦点/suspend/绝对音量，可能瞬断，目标是持续有声。
- **线程**：必须在 BrokerHandler 线程（getCodecWithFallback 所在线程）同步调用，满足。
- **重入**：setDeviceConnectionState hook 会看到我们的 DISCONNECT(L2HC后是AAC) 和
  AVAILABLE(L2HC)，用 sInForce 屏蔽其打点与触发；注意别污染 sLastA2dpCodec 判断——
  cycle 内 AVAILABLE(L2HC) 会把它设成 L2HC，正好去重。
- **回退**：FORCE_FULL_CYCLE=false + FORCE_L2HC_AVAILABLE=false 全关。

## 5. 验证判据（唯一可信）

- 用户耳朵确认耳机有声；
- `dumpsys audio` 音乐 player `deviceIds` 指向蓝牙设备（非 [3]）；
- 日志：`makeA2dpDeviceUnavailableNow` → `set_apm_state state=0` →
  `set_apm_state state=1 codec=0x7f000000` → `registerPort` → `openOutput [a2dp output]` →
  `[bluetooth] createAudioPatch`。
- 单看 `outfix`/`set_apm_state`/`session_restart` 不算成功。

## 6. 实测结果（00:10，用户复现）—— 首次成功，残留路由时序问题

实现完成（反射签名修过一次 bug：`makeA2dpDeviceAvailable` 第2参数是 int.class 非 String.class）。
`inventory_reflection_ok` + `inv=true` 确认反射链打通。开关 `FORCE_FULL_CYCLE=true`。

**决定性成功证据**（坏路径两次 cycle，00:10:48 / 00:11:05）：
```
00:10:48.289  codec_fallback L2HC
00:10:48.295  set_apm_state state=0 codec=0x4000000   ← unavailable(AAC)
00:10:48.296  outfix event=unavailable
00:10:48.301  registerPort cookie=0x100 (SOFTWARE)     ← 健康冷启动才有
00:10:48.312  openOutput [io:341, a2dp output]         ← 健康冷启动才有
00:10:48.314  [bluetooth] createAudioPatch             ← 决定性！坏路径此前从未有
00:10:48.327  set_apm_state state=1 codec=0x7f000000   ← available(L2HC)
00:10:48.328  outfix event=available_l2hc
00:10:49.637  startOutput io:341 a2dp output (player 迁过去)
00:11:05.x   第二次 cycle 同样完整，io:413
当前 dumpsys: player piid:95 deviceIds:[135]（蓝牙，非 [3]）
```
**用户耳朵首次确认"有声"**（第一次连接，播放几秒后出声）。这是整个排查以来 A2DP
bad path 第一次真正出声。framework+APM+AudioFlinger 全链路打通。

**残留问题（原分析已作废，见 §7）**：00:10 那段"第一次几秒有声、第二次没声、第三次扬声器"
当时归因为 1.3s player 迁移竞争。**该判断已作废**——用户明确指出那 20s 是手动乱按复现、
未确认进入坏路径，无 `Ignore calling startSession()` 指纹，不能当依据。

## 7. 证据纠偏与收敛（2026-12-12 00:25-00:34，单变量复现）

### 7.1 A2 建的流健壮，不需续命（闭环成立）
- 用户质疑：是否像老项目 AAC-ELD `feeding_reset`（`codec-aeld/aeld_codec.cpp:93`，预测编码
  suspend 后必须重开 encoder）那样脆弱、每播一次要脚本续命。
- **区分两层**：老项目续 codec 层 encoder/source（数据源断了）；A2 走 framework 原生状态机
  （反射 `makeA2dpDeviceUnavailableNow`+`makeA2dpDeviceAvailable`，栈 `fullCycle:192`），
  产出 AudioFlinger 原生 a2dp output + patch，生命周期归系统，无自定义 feeding。
- **决定性闭环**：00:15:40 停播 → 00:15:42 standby（`suspendedFrames:0`，patch 未拆）→
  00:24:18 用户再播 → `started` 直接 `deviceIds:[135]`，patch 复用（最后 create 仍
  00:11:05.009，无重建），`Suspend count` 全 0。停播 8.5 分钟后再播一次就位，无需续命。

### 7.2 有效复现样本（00:25:33，指纹齐全）
```
codec_fallback AAC → Ignore calling startSession() → codec_fallback L2HC
→ outfix unavailable(AAC) → [bluetooth] createAudioPatch → outfix available_l2hc
→ startOutput io:485 → deviceIds:[158]（蓝牙），迁移窗口 0.7s
```
A2 在真复现上把链路拉回蓝牙。

### 7.3 关键结论：手动切 codec ≠ 坏路径复现
用户问"手动切回 AAC 再切 L2HC 是否等价复现"——**不等价**：
- **00:27 纯手动来回切**：无 `Ignore calling startSession()`、无 outprobe/outfix 指纹 →
  走另一条路，不产生坏路径。当时"没声"实为用户在音量条滑动
  （`note track volume change 0.9→0.0`）+ 暂停，非 codec bug。
- **坏路径充分条件** = 物理重连新建 session + 首次配置落 AAC + L2HC 迟到。单纯 codec
  身份切换不充分。00:31:44 带物理重连那次指纹齐全，Q6 `session_restart` + A2 cycle
  均命中，00:31:47.947 `state=STARTED 1track` + write_req 持续 → L2HC 通了有声。
- 旁证：`session_probe a=96000 b=10`（00:31:46）中 `session_started=false`（a 无 1000 位），
  坐实坏路径首次 AAC 走 hardware offload 不经过 start_session hook——这正是
  `stack.cpp:145` 不把 `session_started` 当触发前置的原因，该逻辑正确，勿回退。

### 7.4 00:32:03"没声"= 耳机物理断连，非模块问题
```
00:32:03.405 HCI_DISCONNECT_CMPL_EVT handle 9
00:32:03.406 REMOTE_USER_TERMINATED_CONNECTION(0x13)  ← 耳机侧主动断开
             echo_reset_on_disconnect → bta_av STR_CLOSE OPEN→INIT
00:32:03.410 OnSessionEnded → state=DISABLED → deviceIds:[3]
```
待用户确认是手动合盖/摘下还是耳机自断；若自断属连接稳定性问题，与 codec bug 无关。

### 7.6 00:10-00:11"三次重连"逐次复盘（用户 00:40-00:41 纠正后定稿）
用户明确：当时系统**已初始化完成**（00:09:40 Settings 界面已开着），这些是真实复现操作，
且**耳朵确认「手机响几秒」**。此前"开机初始化震荡"的定性错误，已作废。

**三次 fullCycle 精确定位**（`fullCycle:192` 调用栈，全 buffer 共 5 次，00:10 段 3 次）：
```
00:10:15.283 / 00:10:48.327 / 00:11:05.022
```

**起点 = 00:10:08 摘 A2DP，此时 A2 尚未激活 → 扬声器响几秒（与耳朵对齐）**：
```
00:10:08.337  A2DP made unavailable（无 fullCycle，纯 framework）
00:10:08.416  player deviceIds:[3]        ← 掉扬声器
00:10:13.099  started + deviceIds:[3]      ← 扬声器响几秒（用户确认）
00:10:14.815  [84] → 15.282 [3] → 15.310 [91]  ← 路由反复横跳
00:10:15.226  A2DP unavailable → 15.283 A2 cycle 首次激活
```
→ **关键因果：扬声器响的那几秒（08-15.226）A2 没激活；A2 一激活（15.283）路由就回蓝牙。**
这正是 bug 表现与 A2 修复作用的一次干净对照。

**重连 1（00:10:45 断→47 连）A2 激活**：framework 47.549 available → A2 unavailable 48.296 /
available 48.327（fullCycle）→ 49.630 started → `[113]` 蓝牙。
**重连 2（00:11:01 断→04 连）A2 激活**：framework 04.166 → A2 unavailable 04.990 /
available 05.022（fullCycle）→ 06.181 started → `[135]` 蓝牙。

**三次 A2 全部激活，player 落点均为蓝牙（[91]/[113]/[135]），非 `[3]`。**
限制：这段样本无 `Ignore calling startSession()`、无 outprobe/outfix 打点（当时模块日志
等级未开全），不能证明是坏路径；但"扬声器窗口=A2 未激活期、A2 激活即回蓝牙"的对照成立，
且与用户耳朵一致。带完整指纹的有效样本仍是 00:25:33 / 00:31:44。

旁注：00:09:59 确有 `com.android.bluetooth` died→started（pid 6186→15392）、00:10:05
冷启动 5754ms，属复现操作引发，不是开机（系统早已初始化）；不作为"初始化震荡"解释这段。

## 8. 为什么 00:10:08 扬声器窗口 A2 没激活 + 降窗口方案（待用户过目，未改代码）

### 8.1 根因：门控条件不满足（有据）
`OutputRebuildProbe.java:122-124` 的激活门控：
```java
FORCE_FULL_CYCLE && codec == CODEC_L2HC          // 本次 getCodecWithFallback 返回 L2HC
    && sLastA2dpCodec == CODEC_AAC               // 上次 AVAILABLE 是 AAC
    && !sInForce
```
00:10:08.337 那次 A2DP unavailable → 15.283 A2 激活之间，**全程无任何 codec 身份切换**：
`setup_codec` / `Ignore calling startSession()` / `l2hc_vendor_*` 一条都没有。
→ 说明这是 **codec 未变的设备断开重连**（framework 直接 unavailable/available 同一个 codec），
`getCodecWithFallback` 根本没被以 L2HC 结果调用，或 `sLastA2dpCodec` 不是 AAC → 门控不命中，
A2 不激活。A2 只在「AAC→L2HC 身份切换」时激活，不管「无 codec 变化的设备掉线」。
而扬声器在那 7 秒里响，是因为设备 unavailable 时路由掉 [3]、available 后 framework
用当时的 codec 建 output，没有任何东西强制用 L2HC 重建。

**这不是 A2 的 bug，是它的设计边界**：门控是运行时 codec 切换（约定③），不能写设备白名单。
要把"设备掉线但 codec 没变"也纳入，必须新增一条门控维度。

### 8.2 降窗口方案（三选一，均带开关可回退）

**方案 A（最小改动，推荐先试）：available 时补一次 L2HC 对齐**
- 触发点：`setDeviceConnectionState` hook 里，当 `state==1 && dev.contains("bt_a2dp")`
  且 `codec != L2HC`（即 framework 用 AAC/其他建了 AVAILABLE）时，若协商状态已知为 L2HC，
  调用一次 fullCycle。
- 难点：需要"协商状态已知 L2HC"的可靠来源；00:10 段无 codec 切换即无此信号 → 可能仍不触发。
- 风险：可能在正常 AAC 连接上也触发（若协商状态判断错），违背只碰我方 codec 的约定。

**方案 B（对准现象）：A2DP unavailable 时立刻 active 回蓝牙，不等 codec 切换**
- 触发点：hook `makeA2dpDeviceUnavailableNow` 或 setDeviceConnectionState(state=0)，
  若当前 player 在 [3] 且耳机物理仍连着，立即主动 setActiveDevice / 触发一次 A2DP available。
- 优点：直接砍掉"设备 available 但路由还在 [3]"的窗口。
- 风险：unavailable 常是物理断连的前奏，强行 available 可能和断连竞争；需判物理 ACL 是否还在。

**方案 C（兜底，最后手段）：短周期巡检路由**
- 定时（如 500ms）检查 media player deviceIds 是否在 [3] 而耳机 A2DP 显示 connected，
  是则触发一次 fullCycle。
- 缺点：轮询、非事件驱动，且需要 dumpsys 级数据，进程内拿不到 deviceIds → 实现重。
- 仅当 A/B 都不奏效时考虑。

### 8.4 前置条件复核（12:52 补查快照）——场景定性变了，方案降级
用户 12:51「先做扬声器短窗」，动手前复核 00:10:08 的物理链路，得出决定性事实：

```
00:09:59.124  Process com.android.bluetooth (pid 6186) has died: psvc PER
00:09:59.127  Watchdog: ... bluetooth died
00:09:59.611  Watchdog: ... bluetooth started. Pid 15392
00:10:05.334  Cold start com.android.bluetooth use 5754ms
00:10:08.337  libbinder.BpBinder: binderTransact time=5552ms
              interface=android.media.IAudioPolicyService code=2   ← setDeviceConnectionState 阻塞5.5s
00:10:08.337  A2DP device made unavailable → 08.416 deviceIds:[3]
```

**定性：这不是"正常断连重连"，是蓝牙进程崩溃重启（died→started）引发的 framework
状态收敛。** code=2 (setDeviceConnectionState) 卡 5552ms 坐实 Binder 在进程重启期的阻塞。
00:10:00-16 窗口无任何 HCI/ACL 物理断连记录 → 链路层没断，是 framework 逻辑摘除。

**因此重新评估（诚实结论：不建议为此改代码）**：
1. **与核心 bug 不同源**：12:44 那种用户日常复现的坏路径是物理重连 + AAC→L2HC 切换，
   A2 已能修且经耳朵闭环验证。00:10 这个是**蓝牙进程崩溃**，属罕见异常路径，
   日常使用不会反复触发；为一个异常路径新增门控维度，收益低。
2. **方案 A/B 风险大于收益**：
   - A 依赖"协商状态已知 L2HC"，而进程重启恰恰丢失了协商状态 → 大概率不触发，白改。
   - B 在 `setDeviceConnectionState(state=0)` 时强行 active，而 state=0 在进程重启期是
     **正确的收敛动作**，对抗它可能与 framework 重启序列竞争，风险高。
   - C 轮询实现重、非事件驱动，更不值。
3. **窗口本身短且自愈**：00:10:08 掉 [3] → 15.283 A2 cycle 命中 → 恢复蓝牙，约 7 秒，
   且随后 48.327 / 05.022 两次重连 A2 均正常激活。进程重启这种一次性异常，7 秒自愈可接受。

**结论：扬声器短窗这件事判定为「不修」——不是修不了，是它属蓝牙进程被系统内存清理杀掉的
异常路径，非用户日常场景；为一个罕见异常新增高风险的门控维度，违背"收益大于风险"的工程判据。**

### 8.5 蓝牙进程为什么死（12:57-13:04 用户纠正后定稿：开机阶段 churn，非内存不足）
用户 12:57 问"为什么会蓝牙崩溃"，我第一次查成"MIUI UMMS 内存清理"。用户 13:04 纠正：
**当时是开机，开机不会内存不足，蓝牙是核心进程不该被杀**——查证后用户完全正确，我两次定性都错。

**决定性证据：00:09:43 BOOT_COMPLETED 广播刚开始投递**：
```
12:09:43.275  BOOT_COMPLETED → com.xiaomi.mi_connect_service (reasonCode:BOOT_COMPLETED)
12:09:45.492  BOOT_COMPLETED → HyperCeiler HomeConfigRootReceiver
12:09:48.514  BOOT_COMPLETED 广播结束（mfashiongallery）
12:09:52.956  Start proc BootCompletedReceiver (com.android.updater)
12:09:55.953  AdExtBootCompletedReceiver / Camera PreloadReceiver
12:09:57.841  BOOT_COMPLETED → devicediagnostics（not permitted auto start）
12:09:59.124  com.android.bluetooth has died: psvc PER (isCrashing=false fromBinderDied=true)
12:10:04      仍在启动开机广播接收器
```
→ 这是**开机最初几十秒**，BOOT_COMPLETED 广播正在批量投递，system_server 忙着拉起
几十个接收器。进程批量 died/killing 是**开机阶段正常 churn**，不是内存压力。

**修正两次错误定性**：
1. ~~"系统已初始化完成"~~（我 00:41 的判断，只看 Settings 界面开着）——错，
   Settings 是开机自启恢复的，BOOT_COMPLETED 才刚发。
2. ~~"MIUI UMMS 内存不足杀进程"~~（我 12:57 的判断）——错，开机阶段 `umms_selfcheck`
   是例行自我检查清理，`ProcessKillerForUMMS killCore` 在开机期属于常规资源收敛，
   不是内存不足；蓝牙作为 persistent 核心进程，是**开机期 Binder 对等端死亡连带**
   （`fromBinderDied=true`：它依赖的某个刚被清理的进程死了，把它带退），随后立即重启。

**最终定性**：这是**开机阶段的正常进程重建序列**，与 codec bug、模块 hook、内存不足都无关。
`isCrashing=false` 坐实非崩溃；无 tombstone/native 异常；蓝牙 5884ms 后冷启动恢复属开机常态。
进一步支持 §8.4「不修」：真因是开机 churn，非常规断连重连，模块改不了也不该改。

默认不改任何开关。C 方向永久拉黑、方案3永久屏蔽不变。
