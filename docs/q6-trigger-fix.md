# Q6 触发条件修正 + 诊断打点

> 2026-12-11 23:00 落盘。Q6 hook 已装上(layer=2 AIDL)但 session_restart 未触发。

## 1. 实测对比（决定性）

**冷启动健康（22:57:38）**：
```
droid.bluetooth: a2dp_encoding.cc:183 start_session   ← 栈调用，经过我们 hook
setup_codec → Switching HAL to Software
BTAudioProviderStub: startSession A2DP_SOFTWARE_ENCODING_DATAPATH
OnSessionStarted pcmConfig 96000/24bit                ← software session 起来
```

**坏路径无声（22:58:52）**：
```
setup_codec → Switching HAL to Software
endSession HARDWARE_OFFLOAD → OnSessionEnded
（无 droid.bluetooth start_session；无 startSession SOFTWARE）
```

## 2. 根因判断

Q6 触发条件 `session_started && configured_rate && (new_registered_codec || session_rate != configured_rate)`。
坏路径里首次连的是 AAC hardware offload（22:58:51 HAL 自己 startSession HARDWARE_OFFLOAD，栈侧不一定经过 start_session hook）→ `session_started` 很可能为 false → 条件被 `session_started &&` 挡掉 → 不重建。

## 3. 修正（单变量，kSessionRestartOn 已控制）

- **放宽触发**：去掉 `session_started` 前置。当 `configured_rate != 0 && new_registered_codec`（即我们的 L2HC codec 刚完成 encoder init、这是切到我方 codec）时，直接重建：
  ```
  if (kSessionRestartOn && configured_rate && new_registered_codec) {
      info("session_restart", ...);
      if (session_started) observe_end_session();   // 有旧 session 才 end
      observe_start_session();                       // 无条件 start software session
  }
  ```
  `new_registered_codec` 把关保证只碰我们的 codec 切换，不动 AAC/LDAC。
- **诊断打点**：在 observe_setup_codec 入口无条件打印 `(session_started, configured_rate, new_registered_codec, session_rate)` 编码值，location=`session_probe`，便于下次复现坐实变量状态。

## 4. 判据
- 日志 `session_restart` + `startSession A2DP_SOFTWARE_ENCODING_DATAPATH` + `OnSessionStarted`（L2HC/96000）。
- 且用户耳朵确认耳机有声；deviceIds 已保持蓝牙（本轮 [2335]）。
- 失败/崩栈 → kSessionRestartOn=false 回退。

## 5. 待过目后执行
确认后改 stack.cpp → 编译 → 备份 → 装机 → 用户复现。抓手1/2 保持不动。方案3永久屏蔽。
