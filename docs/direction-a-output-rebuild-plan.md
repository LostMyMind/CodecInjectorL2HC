# 方向 A：强制 APM 为 L2HC 重建 a2dp output / bluetooth patch

> 2026-12-11 落盘。承接 `docs/datapath-patch-rootcause.md` 的结论：
> 无声真因是 AudioFlinger 侧从未为 L2HC 建立 `[bluetooth] audio patch`。
> 本文是**方案，待用户过目**，不改代码。方案3永久屏蔽。

## 1. 反编译坐实的机制（小米 HyperOS 4 / Android 17）

来源：`.cache/jadx_svc/sources/com/android/server/audio/`，配合 logcat。

### 1.1 健康冷启动为什么有 patch

```
AudioDeviceBroker.handleMessage case 7
  → mBtHelper.getCodecWithFallback(device, A2DP, ...)        // codec = 我方 L2HC format
  → AudioDeviceInventory.onSetBtActiveDevice(btInfo, codec, stream)
      switchToAvailable = true（设备首次连接，不在 mConnectedDevices）
  → makeA2dpDeviceAvailable(btInfo, codec, ...)
      → setApmDeviceConnectionAvailable(ada, codec, false)
          → AudioSystem.setDeviceConnectionState(ada, 1=AVAILABLE, codec, deviceSwitch)
              → (native APM) registerPort + open [io:5045,a2dp output] + [bluetooth] createAudioPatch
```
日志：23:00:34.395 state=2 → .461 registerPort → .471 open a2dp output → .472 `[bluetooth] patch`。

### 1.2 坏路径为什么没有 patch（两道门控 + 一次失败）

```
AAC 先连上（codec=AAC / hardware offload）→ 设备进 mConnectedDevices。
切 L2HC 时 framework 走两条路都不建 output：
  (a) config-change 路：AudioDeviceInventory.onBluetoothA2dpDeviceConfigChange
        → AudioSystem.handleDeviceConfigChange(device, address, name, codec=L2HC)
        → APM 不认 vendor format → res != 0 → 仅 disconnectDevice，不重建 output。
  (b) 我们 hookB 伪造的 connect 路：setBluetoothActiveDevice(state=2)
        → Broker case 7 门控：if (isA2dpConnected && state==2 && profile==2) 跳过 onSetBtActiveDevice
        → 即便进了 onSetBtActiveDevice，isConnected=true → switchToAvailable=false → no-op。
```
日志：23:01:36.993 state=2 之后**无任何** makeA2dpDeviceAvailable/registerPort/open a2dp output。

### 1.3 结论

APM 从未收到一次 **带 L2HC codec 的 `setDeviceConnectionState(AVAILABLE)`**，
所以 a2dp output / registerPort / `[bluetooth]` patch 从未建立。Q6 只解决了 HAL session，
触不到 APM 这一层。

## 2. 方案（单变量 + 编译期开关）

新增开关 `FORCE_OUTPUT_REBUILD`（默认先 false 用于探测，确认后再 true），门控依旧是
运行时的 L2HC 协商状态（`A2dpRouteFix.L2HC_SWITCH_PROP`），不写设备白名单。
hook 点仍在 system_server，复用 `AudioBrokerRouteFix`，scope 已含 system_server。

### 2.1 抓手：hook `AudioDeviceInventory.onSetBtActiveDevice(BtDeviceInfo, int codec, int streamType)`

当 L2HC prop 命中且 `codec == 我方 L2HC format`（运行时判据，见下）时，
**不走原方法**，改为强制一次完整的设备连接周期：

1. `makeA2dpDeviceUnavailableNow(address, oldCodec, false)`
   —— 把设备从 `mConnectedDevices` 移除，让 APM 关掉 AAC 那套 compress_offload output / `[default]` patch。
2. `makeA2dpDeviceAvailable(btInfo, codec /* =L2HC */, "codecinjector_rebuild")`
   —— 用 L2HC codec 重新 `setDeviceConnectionState(AVAILABLE, L2HC)`，复刻冷启动 L2HC connect，
      触发 registerPort + open a2dp output + `[bluetooth] patch`。
3. `return null`（void 方法，不调用原始 onSetBtActiveDevice，避免 no-op 分支）。

反射所需成员（均已反编译确认存在）：
```
AudioDeviceInventory.makeA2dpDeviceAvailable(BtDeviceInfo, int, String)          private
AudioDeviceInventory.makeA2dpDeviceUnavailableNow(String, int, boolean)          private
AudioDeviceInventory.mConnectedDevices : Map<String, DeviceInfo>                  field
DeviceInfo.mDeviceCodecFormat : int                                              field
DeviceInfo.makeDeviceListKey(int, String) : String                               static
```

### 2.2 关键前提：codec 参数必须真的是 L2HC

坏路径里 hookB 伪造的 state=2（日志 23:01:36.993，特征 `supprNoisy=false volume=-1`）
对应的 `onSetBtActiveDevice` 调用被 Broker 门控跳过，但其 `getCodecWithFallback` 在切换时
读到的应是当前 stack codec = 我方 L2HC（config-change 日志 `codec=AUDIO_FORMAT_(2130706432)`）。
探测阶段必须先坐实这一点，否则步骤 2 会用 AAC codec 重建，白忙。

## 3. 分两阶段执行（遵守单变量约定）

### 阶段 1：探测版（`FORCE_OUTPUT_REBUILD=false` 也能跑，只打点不改状态）

hook 同一点，仅打印：`codec` 入参、`isConnected`、`mConnectedDevices` 中旧 codec、
`btInfo.mState/profile/mVolume`。目的：确认切换瞬间该 hook 被调用、且 codec==L2HC。
不上 unavailable/available，零风险。

### 阶段 2：执行版（`FORCE_OUTPUT_REBUILD=true`）

在探测确认后，启用 2.1 的 unavailable→available 循环。这是唯一的 runtime 改动。

## 4. 风险与回退

- **短暂中断/爆音**：unavailable→available 会动音量、媒体焦点、A2DP suspend 标志；
  目标是换取持续有声，若失败可能短暂更糟。
- **竞态**：unavailable/available 必须在同一线程连续调用，中间不被其它消息插入；
  在 BrokerHandler 线程内同步反射调用，理论上满足，需日志验证。
- **与 Q6 时序**：必须在 Q6 起 software session 之后（hookA 命中时已满足）。
- **回退**：`FORCE_OUTPUT_REBUILD=false` 一键关闭，回退到当前状态。
- **不碰物理链路**：不重启蓝牙、不重发 SET_CONFIG，只动 framework audio device 节点。

## 5. 验证判据（唯一可信标准）

- 用户耳朵确认耳机有声；
- `dumpsys audio` player `deviceIds` 指向蓝牙设备；
- **新增**：日志出现 `makeA2dpDeviceAvailable` + `registerPort cookie=0x100` +
  `openOutput [a2dp output]` + `[bluetooth] createAudioPatch`（坏路径当前 0 次）。

`session_restart` / `OnSessionStarted` / `state=2` 单独出现**不算成功**。

## 6. 阶段 1 探测结果（23:55 实测，用户复现坏路径）

probe 注入成功后（`onSystemServerStarting`，见下）抓到的决定性打点：

```
23:55:40.859  codec_fallback codec=0x4000000 (AAC)   ← 首次连 AAC
23:55:40.889  set_apm_state state=1 codec=0x4000000   ← APM AVAILABLE with AAC（建 AAC output）
23:55:41.715  codec_fallback codec=0x7f000000 (L2HC)  ← 切 L2HC
23:55:56.983  codec_fallback codec=0x7f000000 (L2HC)
23:55:57.262  set_apm_state state=0 codec=0x4000000   ← A2DP DISCONNECT
23:55:59.245  codec_fallback codec=0x4000000 (AAC)   ← 重连 AAC
23:55:59.273  set_apm_state state=1 codec=0x4000000   ← APM AVAILABLE with AAC
23:56:00.038  codec_fallback codec=0x7f000000 (L2HC)  ← 切 L2HC
              ✗ 之后无 set_apm_state state=1 codec=0x7f000000
```

**结论（与 §1 反编译推断完全一致）：**
- `codec_fallback` 每次切换都返回正确 codec，L2HC = `0x7f000000`（阶段 2 重建入参正确）。
- 冷启动/首次 AAC 都有对应 `set_apm_state state=1`（AVAILABLE）→ APM 建 output。
- **但每次切到 L2HC 后，都没有对应的 `set_apm_state state=1 codec=0x7f000000`** → APM 从未收到带 L2HC codec 的 AVAILABLE → 不打开 a2dp output / 不 registerPort / 不建 bluetooth patch → 无声。
- 这就是方向 A 阶段 2 要补的那一步。

## 7. 附带修复：hook 一直没装的真正原因

阶段 1 之前反复"probe 注入不进 system_server"，根因是**我自己的代码 bug**，与 scope/LSPosed 无关：
libxposed api-102 对 system_server 走专用回调 `onSystemServerStarting(SystemServerStartingParam)`，
javadoc 明确 `onPackageReady` 里 `isFirstPackage()` 在 system_server 永远 false。
原代码把 framework hook 装在 `onPackageReady` 且开头 `if(!isFirstPackage()) return`，把 system_server 全拦掉。
已改为 override `onSystemServerStarting` 装 hook。修复后 probe 立即出现（pid=system_server）。
（scope.list 的 `system_server`→`system` 关键字修正也是必要的，两者缺一不可。）

## 8. 阶段 2 实测：失败（00:00–00:01，用户复现"没声"）

实现改为更精准单点：hook `getCodecWithFallback`，AAC→L2HC 时补一次
`AudioSystem.setDeviceConnectionState(cached_bt_a2dp_ada, AVAILABLE, 0x7f000000, false)`，
开关 `FORCE_L2HC_AVAILABLE=true`。日志：
```
00:00:52.030  stage=outfix force_l2hc_available result=0   ← 补调用成功发出
00:00:52.030  set_apm_state state=1 codec=0x7f000000        ← APM 确实收到
00:01:15.247  stage=outfix force_l2hc_available result=1   ← 第二次切换(result=1)
00:00:51.843  registerPort + [bluetooth] patch              ← 出现在 outfix 之前187ms
                                                            ← 是栈自身健康路径,非outfix功劳
00:01:14 第二次切换附近：无 registerPort / 无 a2dp output   ← 补调用没触发重建
```

**判据失败**：`dumpsys audio` 音乐 player piid:447 `state:started deviceIds:[3]`（扬声器），
00:00:52 / 00:00:53 / 00:01:18 三次更新全部掉回 [3]。用户耳朵无声。

**结论**：单纯"补一次 AVAILABLE with L2HC"无效。APM 收到调用，但设备已 AVAILABLE 状态下
这个调用是 no-op（返回 1 = 已连接），不足以触发 output 重建。第一次那串成功 patch 是栈
自身健康路径的果，不是补调用的因——再次印证"过程日志≠成功"。

**教训**：方向 A 的"补 APM 调用"路线已被实测反证。要真正重建 output，可能需要完整的
unavailable→available（先 state=0 拆掉 AAC output 再 state=1 L2HC），但那要动
AudioDeviceInventory 的 mConnectedDevices，绕过它会状态不一致。需重新评估，
不再盲目加层。回退开关 `FORCE_L2HC_AVAILABLE=false` 可用。
