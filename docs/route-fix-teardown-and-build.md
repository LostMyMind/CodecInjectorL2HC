# 拆除错误修复 + 双 hook/扩 scope 实现清单

> 2026-12-11 22:26 落盘。用户拍板：① 用双 hook（§7.3）② 扩 scope 到 system_server ③ 写码前先拆掉所有"为修扬声器加的、已证伪的实验"。
> 备份：`.workbuddy/backups/20261211_2226-route-fix-pre/`（改前的 5 个文件全在）。
> 方案 3 永久屏蔽，与本文无关。**本清单过目后才动代码。**

---

## 1. 拆除清单（只拆已证伪实验，核心注入功能一律保留）

### 1.1 `codec-l2hc/.../l2c_echo_hook.cpp`

| 项 | 位置 | 处置 | 理由 |
|---|---|---|---|
| **B 实验** `hook_ci_setconfig`（拒耳机 AAC SET_CONFIG） | 函数 496-505；符号 49/607/619；install 块 660-671；`original_ci_setconfig` 97；`CiSetConfig` typedef 35；开关 68-71 | **全拆** | §32 已证伪：拒成功但手机仍选 AAC |
| **只读探测** `probe_codec_indices` + `hook_find_peer_sink_probe` 的 LR/probe_select_gate 打点 | 511-544、555-596；符号 50-57；install 块 673-705；`SourceCodecIndexFn`/`FindPeerSinkFn` typedef 40-42；全局 99-105；开关 73-81 | **全拆** | 使命完成（探明 L2HC index=29、LR 可用），结论已落盘，无需常驻 |
| **P3 强选** `kForceL2hcSelect` 分支 | 579-591；开关 83-86 | **全拆** | §35.9.7 反证：命中时握手已完成（a=16 b=101），是事后追认，无效 |

### 1.2 `codec-l2hc/.../l2c_echo_hook.h`
- `negotiated_recent()` 声明：仅被上面 B/P3 实验消费。全拆后若无引用则一并删（保留 `set_enabled`/`is_enabled`/`install`，它们是核心）。

### 1.3 `core/.../stack.cpp`（Q6 会话重建）
- 拆：`observe_start_session`/`observe_end_session`/`observe_setup_codec`（110-143）、`install_session_restart`（292-352）、调用点 674。
- 拆：`SessionCall`/`SetupCodec` typedef 99-100；`setup_codec_backup`/`start_session_backup`/`end_session_backup` 101-103；`configured_rate`/`session_rate`/`session_started` 106-108。
- **保留**：`encoder_rate`/`encoder_rate_pending`（104-105）+ `note_encoder_rate()`（701-703）——核心路径 `l2hc_interface.cpp:257` 在 codec encoder init 时上报，删了会断核心。Q6 拆除后这俩变成只写不读，无害，不追删以免动跨模块 API。

### 1.4 `kPairingFramesOn` → 恒发送（用户 22:30 明确指示）
用户纠正：`kPairingFramesOn` 不是错误修复实验，而是**握手包本体开关**（SDP 0xFE35 注入 + msgid 1/35/17/44/45 触发链）。要求拆掉开关、改为恒发送。
- 删除 `constexpr bool kPairingFramesOn = false;` 定义（原 62-66 行注释一并清理）。
- 8 处使用点全部改为无条件执行：
  - `cap_send` / `desc_send` / `audio_cap_req_send` 开头的 `if (!kPairingFramesOn) return;`（3 处）→ 删除；
  - `if (lk->req == 1 && kPairingFramesOn) sdp_forge_trigger();` → `if (lk->req == 1) sdp_forge_trigger();`；
  - AVDTP 建链兜底 `if (kPairingFramesOn) sdp_forge_trigger();` → 去掉条件；
  - install 里 `if (kPairingFramesOn) sdp_forge_start_early();` → `sdp_forge_start_early();`。
- 语义：握手包无条件发送（等效原开关恒 true），恢复被 15:12 实验关掉的完整握手链。

### 1.5 明确保留（绝不动）
- Echo 握手核心：`hook_data_cb`/`hook_conn_cb`/`send_peer_req`/`echo_response`/`find_lcb_by_bd`、`State` 状态机、`note_negotiated` 等。
- vendor codec 注册、CodecTypes、SSC/AELD/l2hc 各 feature。

### 1.5 拆除后验收
- `git diff --stat` 只涉及上述文件；`grep session_restart\|probe_\|force_l2hc\|reject_aac\|kCodecIndexProbe\|kForceL2hc\|kRejectPeer` 在工作区无命中（backup 除外）。
- 编译通过；`l2c_echo_data_cb` / `bta_av_conn_cback` / vendor codec 9 个 hook 安装日志仍在。

---

## 2. 实现清单

### 2.1 scope 扩 system_server
- `app/src/main/resources/META-INF/xposed/scope.list` 加一行 `system_server`。
- `module.prop` 的 `staticScope=true` 保持不变。

### 2.2 抓手 1（栈侧双 hook，Java 层，com.android.bluetooth）
新文件 `core/src/main/java/io/github/wxxsfxyzm/codecinjector/core/A2dpRouteFix.java`，由 `PortRuntime` 在 BLUETOOTH 分支调用：
- **hook A**：`com.android.bluetooth.a2dp.A2dpService.codecConfigUpdated(BluetoothDevice, BluetoothCodecStatus, boolean)`。
  - 读 `status.getCodecConfig().getCodecType()`，用反射比对 vendor codec type（L2HC 的 codec type；**不用设备白名单**，用运行时协商状态：codec 是否为我方注入的 vendor codec）。
  - 命中且 `sameAudioFeedingParameters==false`（=codec 真变了）→ 置 `AtomicBoolean s_l2hcSwitching=true`；`chain.proceed()` 后 `finally` 清零。
  - 打点：`routefix_hookA_hit`。
- **hook B**：`android.media.AudioManager.handleBluetoothActiveDeviceChanged(BluetoothDevice, BluetoothDevice, BluetoothProfileConnectionInfo)`。
  - 判 `s_l2hcSwitching` && `arg0(prev)!=null && arg0.equals(arg1(new))` && `arg2.getProfile()==A2DP` → 用 `chain.setArg(0, null)` 把 prev 改成 null → framework 走 `postBluetoothDeviceConnectionChange`（connect 路径）。
  - 打点：`routefix_hookB_rewrite`。
- 两 hook 都 `.setExceptionMode(PROTECTIVE)`，任何异常不能崩蓝牙栈。
- 门控常量：`static final boolean ROUTE_FIX_STACK_SIDE = true;`（本次开，可一键回退）。

### 2.3 抓手 2（system_server，Java 层）
新文件 `core/src/main/java/io/github/wxxsfxyzm/codecinjector/core/AudioBrokerRouteFix.java`，由 `PortRuntime` 在 `process=system_server` 分支调用：
- hook `com.android.server.audio.AudioDeviceBroker.queueOnBluetoothActiveDeviceChanged(BtDeviceChangedData)`。
  - 判 `mPreviousDevice != null && mPreviousDevice.equals(mNewDevice)`（same-device）→ 改走 connect：调 `postBluetoothDeviceConnectionChange(new BtDeviceChangedData(mNewDevice, null, mInfo, "codecinjector"))`。
  - **门控**：只对 A2DP profile（`mInfo.getProfile()==A2DP`）生效；且需确认这是 codec 切换而非普通同设备更新。最稳妥的门控是读栈侧写的 system property `persist.codecinjector.l2hc_switch`（抓手 1 hook A 命中时 `SystemProperties.set(...,"1")`，短暂窗口后清），system_server 侧读到才改。这样满足"运行时协商状态门控、无白名单"。
  - 打点：`routefix_broker_rewrite`。
- `static final boolean ROUTE_FIX_SYSTEM_SERVER = true;`（本次开，可回退）。
- 反射访问 hidden 类/字段，全部 try-catch + PROTECTIVE，绝不崩 system_server。

### 2.4 单变量验证纪律（约定④）
- 本次两开关都开是用户明确选择（"双hook扩scope"），但**先装机验证抓手 1 的日志**（`routefix_hookA_hit`/`routefix_hookB_rewrite`），再看抓手 2（`routefix_broker_rewrite`），判据分离。
- 若任一 hook 崩进程 → 立即把对应开关改 false 重编。

---

## 3. 验证判据（唯一可信）
- 成功 = 网易云 player `deviceIds` `[3]` → `[2095]` **且用户耳朵确认耳机有声**。
- 不重启蓝牙（用户现场约束）；失败立即回退，不重试。
- 辅助日志：`routefix_*` 打点 + broker 出现 `postBluetoothDeviceConnectionChange`、无 `APM handleDeviceConfigChange failed`。
- 严禁拿栈侧/HAL/Q6 日志单独宣布成功（Q6 教训）。

## 4. 执行状态（2026-12-11 22:36）
- **用户 22:30 追加**：kPairingFramesOn 改为恒发送（§1.4 已并入）。
- ✅ 拆除(§1) 完成：l2c_echo_hook.cpp/.h 的 B实验/探测/P3 全拆、kPairingFramesOn 恒发送；stack.cpp 的 Q6 session_restart 全拆，encoder_rate 保留；hook 层 negotiated_recent 转发删除（State 核心保留）。`reset_handshake` 是活的核心握手代码（386/394 调用），保留。
- ✅ 编译验证拆除后基线：BUILD SUCCESSFUL。
- ✅ 实现(§2) 完成：
  - scope.list 加 `system_server`；
  - 抓手1：`A2dpRouteFix.java`（ThreadLocal 标志 + hook B 用 `chain.proceed(args[])` 把 prev 改 null；prop 跨进程通道）+ `BluetoothHost` 的 codec hook 内嵌 hook A（proceed 前 mark / finally clear）+ 构造加 codecs 判据；
  - 抓手2：`AudioBrokerRouteFix.java`（hook `queueOnBluetoothActiveDeviceChanged`，same-device + prop 门控 → 反射调 `postBluetoothDeviceConnectionChange(new, null, info, ...)`，返回 null 不走 config-change）+ `PortRuntime.onPackageReady` 加 system_server 分支。
  - 两处开关 `ROUTE_FIX_STACK_SIDE` / `ROUTE_FIX_SYSTEM_SERVER` 均为 true（用户选双开）。
- ✅ 全量编译：BUILD SUCCESSFUL，APK `app/build/outputs/apk/debug/app-debug.apk`。
- ⏳ 待装机：备份设备当前包 → 装机 → 按 §3 判据验证（耳朵 + deviceIds [3]→[2095]，不重启蓝牙）。

## 5. 第一次装机实测（22:42-22:47）—— hook B 包名错误已修

### 5.1 22:42 首轮：hook A 命中但无改写（失败）
- 用户手动复现坏路径：`codecConfigUpdated sameAudioFeedingParameters:false` → `hookA_hit` 命中，但**无 hookB_rewrite / broker_rewrite**，仍 `APM handleDeviceConfigChange failed codec=AUDIO_FORMAT_(2130706432) -38` → deviceIds 保持 [3]。
- **根因**：`BluetoothProfileConnectionInfo` 真实包名是 **`android.media`** 不是 `android.bluetooth`（反编译本机 framework.jar：AudioManager.java:4106、BluetoothProfileConnectionInfo.java:9 确证）。我原代码两处写错包名 → 反射找不到类 → hook B 方法查找失败、根本没安装；抓手2 的构造/getProfile 同样写错。

### 5.2 修复：A2dpRouteFix + AudioBrokerRouteFix 全部改 `android.media.BluetoothProfileConnectionInfo`，hook B 改用 `getDeclaredMethod` 精确找签名。重新编译装机（备份 `.workbuddy/backups/ci_before_fixsig_20261211_2246.apk`）。

### 5.3 22:47 二轮（force-stop 蓝牙后冷重连）：hook 装上了，冷路径正常
- `hookB_installed` + `a2dp_callbacks installed=1` 出现 → hook B 这次成功安装。
- `hookA_hit` 命中，但无 hookB_rewrite（冷连接 previous=null，same-device 前置条件不成立，正确放行）；无 `Ignore calling startSession` / `handleDeviceConfigChange failed`。
- deviceIds [3]→[2257] 并保持 → 冷重连健康（这是预期，非抓手成效）。
- **结论**：此轮只证明 hook 可安装、冷路径未破坏。真正验证仍需用户手动复现坏路径（连 AAC 后切 L2HC），看 hookB_rewrite / broker_rewrite 是否出现 + deviceIds 是否不再掉回 [3]。

## 6. 第二次实测（22:49）—— 参数顺序搞反，已修

### 6.1 现象
用户复现坏路径：`hookA_hit` + `hookB_rewrite` **都出现**（改写执行了），但仍是扬声器。
```
22:49:24.279  hookB_rewrite
22:49:24.279  AudioService: handleBluetoothActiveDeviceChanged ... device update device -> null
22:49:24.284  setBluetoothActiveDevice state=0  ← 断开！
22:49:24.287  APM setDeviceConnectionState 0x80 state 0 format 0x4000000(AAC)
22:49:25.841  getNewOutputDevices → SPEAKER
```

### 6.2 根因：`AudioManager.handleBluetoothActiveDeviceChanged` 参数是 `(newDevice, previousDevice)`，**new 在前**
反编译本机 framework.jar：AudioService.java:8005：
```java
handleBluetoothActiveDeviceChanged(BluetoothDevice newDevice, BluetoothDevice previousDevice, info)
  → queueOnBluetoothActiveDeviceChanged(new BtDeviceChangedData(newDevice, previousDevice, ...))
```
日志 `device update " + previousDevice + " -> " + newDevice`。
我原 hook B 把 `chain.getArg(0)` 当 previous、`getArg(1)` 当 new，并 `set(0, null)` → 实际把 **newDevice 改成 null** → `(null, device)` → AudioService 打印 `device -> null` → broker 走 state=0 断开。完全搞反。

### 6.3 修复
hook B 改 `set(1, null)`（把 previousDevice 改 null），保留 arg0=newDevice → `(device, null)` → broker msg46 → state=2 connect。变量重命名 newDevice/previousDevice 防再错。
- **抓手2（AudioBrokerRouteFix）参数顺序是对的**：`BtDeviceChangedData(new, prev, info, source)` 构造我传 `(mNewDevice, null, ...)`，符合反编译 780-791，无需改。
- 备份 `.workbuddy/backups/`（fixarg 前），编译通过，待装机复验。

### 关键 API 事实（实现时核实，记此备查）
- libxposed 102 的 `XposedInterface.Chain` **无 setArg**，用 `chain.proceed(Object[] args)` 传改后的参数数组。
- `XposedModule extends XposedInterface`，可直接把 module 传给 install(XposedInterface)。
- `BtDeviceChangedData(BluetoothDevice new, BluetoothDevice prev, BluetoothProfileConnectionInfo info, String eventSource)`，字段 mNewDevice/mPreviousDevice/mInfo/mEventSource（反编译 780-791 确证）。
- `postBluetoothDeviceConnectionChange(BtDeviceChangedData)` = msg46（反编译 1222-1224 确证）。
- **`BluetoothProfileConnectionInfo` 包名 = `android.media`（不是 android.bluetooth）**；`AudioManager.handleBluetoothActiveDeviceChanged(BluetoothDevice newDevice, BluetoothDevice previousDevice, android.media.BluetoothProfileConnectionInfo)` public（framework.jar AudioManager.java:4106 确证），**参数 new 在前、previous 在后**（AudioService.java:8005 确证）；`getProfile()` 返回 int（BPCI.java:90 确证）。
- `BtDeviceChangedData(newDevice, previousDevice, info, eventSource)`，构建 connect 上报传 `(device, null, info, ...)`。
- `msg46` 处理：`if(mPreviousDevice!=null) state=0`（断开）；`if(mNewDevice!=null) state=2`（连接）（broker 2212-2223 确证）。
