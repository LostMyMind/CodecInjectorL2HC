# 恢复 Q6 session_restart（路由已修，datapath 成最后卡点）

> 2026-12-11 22:53 落盘。基于 22:52 实测新证据，方向反转需用户过目。
> 备份：拆之前的完整版在 `.workbuddy/backups/20261211_2226-route-fix-pre/core/stack.cpp`。

## 1. 22:52 实测：路由问题已解决，但暴露 datapath 卡点

修复 hook B 参数顺序（`set(1,null)`）后，用户复现坏路径：
```
22:52:19.472  Ignore calling startSession()
22:52:19.479  hookA_hit
22:52:19.482  hookB_rewrite
22:52:19.482  AudioService: device update null -> device     ← 方向正确
22:52:19.511  setBluetoothActiveDevice state=2               ← connect，不再是 state=0
22:52:21.392  deviceIds:[2299] 并保持                        ← 路由成功，不再掉回 [3]
```
**结论：抓手1 成功把 AAC→L2HC 从 config-change 扭到 connect，framework 路由层修好了。**
但用户反馈"耳机和扬声器都没声音"。栈侧日志给出原因：
```
22:52:19.313  encoder_user_config_update codec:Unknown prio:1200000 96k/24bit restart_output=true  ← 切 L2HC
22:52:19.472  Ignore calling startSession()
22:52:19.472  setup_codec state=STATE_RUNNING
22:52:19.477  setup_codec: Switching BluetoothAudio HAL to Software
22:52:19.477  endSession HARDWARE_OFFLOAD → OnSessionEnded    ← 旧 AAC offload session 被关
22:52:19.479  setAllowedLatencyModes SOFTWARE ... will be sent at StartSession
（此后无任何 startSession SOFTWARE / OnSessionStarted for L2HC）
22:52:23      UpdateSourceMetadata HARDWARE_OFFLOAD has NO session
```
**最后卡点**：切 L2HC 时 HAL 从 hardware offload 切到 software encoding，旧 offload session 被 end，但 MIUI 的 `Ignore calling startSession()` 导致**新的 software encoding session 从未 start**。没有 session 接收 PCM → 两边都没声音。

## 2. 方向反转说明：为什么现在要装回 Q6 session_restart

22:1x 拆掉 Q6 的理由是"现场日志无 session_restart 触发、判无效"。但现在看清了：
- 当时 Q6 被判无效的真正背景是**路由层同时是坏的**（deviceIds 掉 [3] 到扬声器），即使 session 重建了也听不到，所以误判 Q6 无效。
- 现在路由已修好（deviceIds 保持 [2299]），session 成为**唯一**卡点，必须补上。
- 22:52 日志证明 `a2dp_encoding_aidl.cc:295 setup_codec` 这条路径是活的（有 endSession 日志），所以 hook setup_codec 后补 end/start 有机会触发。

## 3. 实施方案（单变量，可回退）

从备份恢复 `core/src/main/cpp/stack.cpp` 的 Q6 三件套（observe_start_session/end_session/setup_codec + install_session_restart + install() 调用点），**保留当前已改好的其它部分**（encoder_rate 等）。
- 用 backup 版本里的 AIDL 优先符号（`_ZN9bluetooth5audio4aidl4a2dp11setup_codecE...` + start/end_session）——本机确实是 aidl 传输（日志 `bluetooth-a2dp-aidl` 确证）。
- 加独立开关 `constexpr bool kSessionRestartOn = true;` 控制 install_session_restart 调用，可一键回退。
- 触发条件沿用备份版：`session_started && configured_rate && (new_registered_codec || session_rate != configured_rate)`。

## 4. 验证判据（唯一可信）
- 日志出现 `session_restart`（hook 触发）+ 新的 `startSession - SessionType=A2DP_SOFTWARE_ENCODING_DATAPATH` + `OnSessionStarted ... codecType` 为 L2HC。
- **且** 用户耳朵确认耳机有声（deviceIds 已保持 [2299]，这条已达标）。
- 若仍无声或崩栈 → `kSessionRestartOn=false` 回退，重编。

## 5. 待用户过目后执行
确认后：恢复 Q6 → 编译 → 备份设备包 → 装机 → 用户复现验证。抓手1/2 保持已修状态不动。
