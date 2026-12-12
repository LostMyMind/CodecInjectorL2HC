# 决定性诊断：无声的真正卡点是 A2DP audio patch 从未建立

> 2026-12-11 落盘。数据源：`.cache/q6trigger.log`（66 MB，23:00:25–23:04:54），
> 配合实时 `adb shell dumpsys audio`。本文只做诊断，**不改代码**，等拍板。

## 0. 先纠正我前几轮的错误判断

我此前两次宣布"接近修好"，现在用数据自我推翻：

1. **"deviceIds 保持蓝牙 = 路由修好"** —— 只是 framework 的连接状态（果），
   不是 AudioFlinger 真正把 player 接到了蓝牙 output。
2. **"Q6 session_restart + OnSessionStarted = datapath 重建成功"** —— 只是
   HAL 层的 session 起来了，AudioFlinger 侧根本没接上。
3. **"切换后无 write_req 所以无声"** —— 错。`write_req` 是状态变化时才打点
   （健康期 23:00:31 仅 1 次，坏路径切换前 23:01:27 有 32 次），不能当持续 PCM 判据。

用户此前那句质疑是对的："state=2 是果不是因"。我一直在修果。

## 1. 决定性对比日志（同一份 logcat，健康 vs 坏路径）

### 健康冷启动 23:00:34（`直接 L2HC 握手`）

```
23:00:34.155  hookA_hit
23:00:34.395  setBluetoothActiveDevice state=2 supprNoisy=true volume=140
23:00:34.361  setup_codec: Switching BluetoothAudio HAL to Software
23:00:34.361  startSession A2DP_SOFTWARE_ENCODING_DATAPATH
23:00:34.361  OnSessionStarted pcmConfig 96000/24bit
23:00:34.461  AHAL_BluetoothAudioPort: registerPort cookie=0x100     ← 关键①
23:00:34.471  openOutputWithProfileAndDevice [io:5045, a2dp output]  ← 关键②
23:00:34.479  updateOffloaded() => offload 1 on audio io 5045
23:00:34.472  [bluetooth] createAudioPatch sources:1 sinks:1         ← 关键③
23:00:31.405  stopOutput output 21 (player 从 deep_buffer 迁走)
```

### 坏路径 23:01:33–38（`AAC→L2HC`）

```
23:01:33.546  setBluetoothActiveDevice state=0 (先断)
23:01:33.552  updateSourceMetadata state=DISABLED cookie=0x100
23:01:36.275  首次 setup_codec → AAC hardware offload
23:01:36.277  OnSessionStarted HARDWARE_OFFLOAD codecType: AAC 44100
23:01:36.326  setBluetoothActiveDevice state=2 supprNoisy=true volume=140
23:01:36.340  openOutput [io:5061, compress_offload_out]  ← AAC 那套
23:01:36.347  openOutput [io:5069, direct_pcm_out]
23:01:36.355  openOutput [io:5077, spatial_out]
              （以上全部 [default] createAudioPatch，不是 [bluetooth]）
23:01:36.951  Reconfig done - Ignore calling startSession()
23:01:36.953  setup_codec: Switching HAL to Software
23:01:36.954  startSession A2DP_SOFTWARE_ENCODING_DATAPATH (Q6 强行触发)
23:01:36.954  OnSessionStarted pcmConfig 96000/24bit
23:01:36.955  hookA_hit / hookB_rewrite → state=2 volume=-1
23:01:38.327  startOutput output 21 (deep_buffer_out) ← player 还在 deep buffer
              ✗ 全程第二次 registerPort：无
              ✗ open a2dp output io 5045：无
              ✗ [bluetooth] createAudioPatch：无
```

### 全程统计（铁证）

| 事件 | 健康期 | 坏路径 |
|---|---|---|
| `registerPort cookie=0x100` | 23:00:34 共 2 次 | **0 次** |
| `openOutputWithProfileAndDevice [io:5045, a2dp output]` | 1 次 | **0 次** |
| `[bluetooth] createAudioPatch` | 1 次（23:00:34.472） | **0 次** |
| `[default] createAudioPatch` | — | 6 次（全是 AAC 的 output 拓扑） |

实时 `dumpsys audio`：`Bluetooth A2DP suspended, requested ext:false, applied:false`。

## 2. 因果链（这才是完整答案）

用户反复问"为什么 L2HC 直接握手可以，AAC→L2HC 不行"：

- **直接 L2HC**：栈第一次 setup_codec 就是软件 codec → 走 `SOFTWARE_ENCODING_DATAPATH`
  → HAL `registerPort` → APM 打开专用的 `a2dp output (io 5045)` → 建 `[bluetooth] patch`
  → player 从 deep_buffer 迁到 a2dp output → PCM 进 L2HC encoder → 有声。

- **AAC→L2HC**：第一次 setup_codec 是 AAC → 走 `HARDWARE_OFFLOAD`
  → APM 为 AAC 建的是 `compress_offload_out/direct_pcm_out/spatial_out` + `[default] patch`
  → AudioFlinger 的 output 拓扑被固定在 AAC 这套。后续切 L2HC，尽管：
    - framework 路由（state=2、deviceIds）我们修对了（果）
    - HAL session（Q6）我们起对了（果）
    - L2HC encoder init 正确（果）
  → **但 APM 从未为 L2HC 重新 `registerPort` + 打开 `a2dp output` + 建 `[bluetooth] patch`**
  → player 仍挂 deep_buffer_out，PCM 从未进 bluetooth software port → 无声。

## 3. Q6 的致命缺陷（我的实现问题）

Q6 的 `observe_start_session()` 调的是 **`client_interface_aidl.cc` 的 `StartSession()`**
（`start_session_backup`），这是栈侧的底层 C++ 调用。健康路径里 `startSession` 前面还有
`droid.bluetooth a2dp_encoding.cc start_session` 这一整套上层流程，才会连带触发 HAL
`registerPort`。Q6 从底层硬调 `StartSession()`，**绕过了上层**，所以 session started
但没有 port/output/patch。这解释了为什么日志现象"session 有了但没声"。

（机制细节为推断，`registerPort` 的触发条件未反编译 AHAL_BluetoothAudioPort 坐实；
但"坏路径缺 registerPort / a2dp output / bluetooth patch"是日志铁证。）

## 4. 候选方向（**均未实施，等拍板**）

按用户约定：方案 3（接受 AAC 降级）永久屏蔽；门控用运行时状态；单变量 + 开关；先落盘。

- **方向 A（framework 层，最对症）**：切换瞬间强制 AudioFlinger 重建 output 拓扑——
  让 APM 对 L2HC 重新走一次干净的 `registerPort + open a2dp output + bluetooth patch`。
  难点：要找到 system_server/audioserver 侧能触发 `registerPort` 的入口；风险是撞
  `Ignore calling startSession()` 与 BTA 线程锁。
- **方向 B（回到源头）**：让断连重连首次就别落 AAC hardware offload，即首次 SET_CONFIG
  直接是 L2HC（P3 思路）。但 P3 已实测被证伪（L2HC 比 AAC 迟到 ~376ms，强选失败）。
- **方向 C（诚实评估）**：这一层在 BT audio HAL / AudioFlinger 内部，native hook 能否
  触及尚无把握。用户此前"root 都改不好链路，模块里恐怕也难"的担忧是合理的，需要正视。

## 5. 下一步

- 先请用户过目本诊断，确认是否认可"卡点是 bluetooth patch 从未建立"这个结论。
- 若认可，再选方向（A/B/C）单独落盘方案，不一次上多个变量。
- 全程保留 `kSessionRestartOn` / `ROUTE_FIX_*` 开关可回退。
