# Q6 验证方案：会话重建会不会掐断 PCM 链路

> 2026-12-11 21:2x 落盘，待用户过目后执行。**本方案不改代码、不装机、不设 prop。**
> 目的：判定方向 B2（我们自己 `end_session + start_session` 重建 HAL 会话）是否可行。
> 方案 3 永久屏蔽，与本方案无关。

---

## 1. 要回答的问题

Q6（codec-switch-fix-plan.md §5）：

> 会话重建后，AudioFlinger → HAL 的 PCM FMQ 链路还活着吗？

- **活着** → B2 可用：配置走「缓存 → 新会话补发 pcmConfig」被 HAL 接受，且开流可由我们补齐。
- **饿死** → B2 作废：新 FMQ 无人喂，PCM 永久 underflow，只能走 B1（hook `is_aidl_enabled()` 让 ROM 自己走 AOSP 恢复链）。

这是整个方向 B 的分水岭，必须先答掉，再决定写哪种修复代码。

---

## 2. 已核准事实（2026-12-11 21:2x 实测）

| # | 事实 | 证据 |
|---|---|---|
| 1 | 设备在线，装的包 = 本地诊断版 | `adb devices` → `ed35afed device`；设备 base.apk md5 `66b7c46f6eed501fd1e162657c53b666`，本地 `app-debug.apk` md5 完全相同 |
| 2 | HAL 进程 pid 仍是 25077 | `adb shell pidof audiohalservice.qti` → `25077` |
| 3 | logcat buffer 仅 2 MiB | `adb logcat -g` → main/system 各 2 MiB；**必须边跑边抓到文件**，不能事后翻 buffer |
| 4 | 广播入口仍在 | `PortRuntime.java:28,104` 注册 `SELECT_CODEC`，action = `io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC` |
| 5 | ★ 当前代码就是 mode 1 形态 | `stack.cpp:136-141`：`observe_setup_codec()` 在 `session_started && configured_rate && (new_registered_codec \|\| rate 变)` 时硬编码 `observe_end_session(); observe_start_session();`，即「结束时立即重建」= mode 1 |
| 6 | ★ `debug.codecinjector.restart` prop 在源码**零命中** | 全仓 grep 无结果；文档 §6.1/§11 里的 `setprop debug.codecinjector.restart 5` 是**过期指示**，本次不设、也无效 |
| 7 | session_restart 已挂 AIDL 三件套 | `stack.cpp:310-313` 优先 `_ZN9bluetooth5audio4aidl4a2dp...`；装成功会打 `session_restart_installed 3 2` |
| 8 | 诊断版 P3 门控不干扰 | §35.9.7 实测 `force_l2hc_select=0`，探测代码只打点不改行为；广播切 codec 仍走框架正常路径 |

**结论：Q6 实验在现有包上直接可跑，无需改代码、换包、设 prop。**

---

## 3. 单变量设计（遵守项目约定④）

- **唯一变量**：触发一次 `setup_codec`，让现有 hook 做 `end_session → start_session`。
- **触发方式**：广播强制 `AAC(index 1) → L2HC(index 16)`，可控可复现，**不依赖耳机抢跑时序**，也不需要用户手动合盖/开盖。
- **观察量**：`audiohalservice.qti` 的 `BTAudioSessionAidl: Data 0/2880 overflow` 是否持续出现。
- **回退**：本实验不改任何文件、不装机，无回退动作；若中途要切包，用已有备份（`66b7c46f…` / `1ee3b5db…` / `90fb36a7…` 均在 `device_backup/`）。

---

## 4. 判据矩阵（含守卫，避免假阴性）

PCM overflow 只有在「流真的在跑」时才有意义。若输出已回落 speaker，蓝牙 FMQ 本来就没数据，overflow 是必然的，**不能判成饿死**。所以先过守卫：

| 守卫 G（必须全成立，否则实验无效） | 观测点 |
|---|---|
| G1：session_restart 真触发 | logcat 有 `session_restart <old> <new>` |
| G2：切换后流进入 Started | `bta_av_start_ok` / `BTA_AV_START_EVT status=0` / `OnEnter: state=Started` |
| G3：写路径在跑 | `write_req a=<handle> b=0` 持续出现，`write_req_ok` 计数增长 |
| G4：输出设备仍是 A2DP | `dumpsys audio` 的 active device 不是 `AUDIO_DEVICE_OUT_SPEAKER` |

| 判定 | 条件 |
|---|---|
| **PCM 活着 → B2 可用** | G1–G4 全成立，且 `audiohalservice.qti` 无持续 `Data 0/2880 overflow`、栈侧 `ReadAudioData want=2880 got=0` 归零 |
| **PCM 饿死 → B2 作废，走 B1** | G1–G4 全成立，但 `Data 0/2880 overflow 1000 ms` 持续刷、`ReadAudioData got=0` 持续 |
| **实验无效** | G 任一不成立 → 先修触发条件或换触发方式，不据此下结论 |

---

## 5. 执行步骤（用户过目批准后）

### 5.1 前置只读检查（已完成，见 §2）

设备、包、pid、buffer、广播入口均已确认。

### 5.2 起双路后台抓取

**注意**：用工具的后台任务直接跑前台 `adb logcat`，**不要用 shell `&`**（历史教训：shell 后台进程随主 shell 回收，抓不到完整数据）。buffer 只有 2 MiB，抓取必须先于触发。

**日志 tag 已核准**：`stack.cpp:686-688` 里 `port::info()` 统一用 `__android_log_print(..., "CodecInjector", "stage=module event=%s pid=%d a=%d b=%d", ...)`。所以**我们自己的打点全在 `CodecInjector` tag**（`session_restart` / `session_restart_installed` / `probe_*` 等），grep 用 `CodecInjector` + `event=`。蓝牙栈和 HAL 的 tag 各不同且随 ROM 版本变化，因此栈侧采用**全量抓取**而不是按 tag 过滤，避免漏抓。

```sh
# 任务 A：全量抓取（蓝牙栈日志 tag 不固定，全量最保险）
adb -s ed35afed logcat -v threadtime \
  > G:/CodecInjector/.cache/q6_stack_log.txt

# 任务 B：HAL 进程全量（pid 25077，用于 Data 0/2880 overflow）
adb -s ed35afed logcat -v threadtime --pid=25077 \
  > G:/CodecInjector/.cache/q6_hal_log.txt
```

### 5.3 清缓冲 + 重启蓝牙

```sh
adb -s ed35afed logcat -c
adb -s ed35afed shell cmd bluetooth_manager disable
adb -s ed35afed shell cmd bluetooth_manager enable
```

重启后重新取 HAL pid（可能变），若与 25077 不同，重起任务 B。

### 5.4 连接耳机 + 放音乐（基线）

- 用户在设置里连接耳机，等首次协商稳定，**确认当前出声状态**并记下来。
- 播放音乐保持运行（播放态是 PCM 泵的前提）。
- 若基线就已经是 bug 态（speaker 出声），先记入日志，再继续——G4 会不成立，届时按「实验无效」处理并换触发方式（见 §6）。

### 5.5 触发切换

```sh
adb -s ed35afed shell am broadcast -p com.android.bluetooth \
  -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 1
# 等 3-5 秒，确认 AAC 稳定
adb -s ed35afed shell am broadcast -p com.android.bluetooth \
  -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 16
```

### 5.6 观察 30–60 秒后停抓取，按 §4 判据判读

取证命令：

```sh
# 守卫 G1-G3
grep -E 'session_restart|bta_av_start_ok|BTA_AV_START_EVT|state=Started|write_req' \
  G:/CodecInjector/.cache/q6_stack_log.txt | head -80
# 观测 O
grep -E 'Data 0/2880 overflow|ReadAudioData want=2880 got=0|ReportAudioConfigChanged' \
  G:/CodecInjector/.cache/q6_hal_log.txt G:/CodecInjector/.cache/q6_stack_log.txt | head -80
# 守卫 G4
adb -s ed35afed dumpsys audio | grep -i -A2 'active device\|AUDIO_DEVICE_OUT'
```

---

## 6. 风险与应对

| 风险 | 表现 | 应对 |
|---|---|---|
| 广播切 codec 不走 native 重配 | 无 `session_restart` 打点 → G1 不成立 | 换用坏路径（取消连接→重连）触发，需用户配合手动操作 |
| 切换后输出回落 speaker | G4 不成立 → overflow 判据失真 | 换「直连 L2HC 后强制 rate 96k↔48k」做同 codec reconfig，保证输出设备不变 |
| `session_restart` 因 rate 相同不触发 | `configured_rate == session_rate` 且 `new_registered_codec=false` | 广播先切 AAC 再切 L2HC，`encoder_rate_pending` 由 L2HC encoder init 置位，触发条件应成立；若不成立，查 `l2hc_encoder_init` 是否有打点 |
| HAL pid 变化 | 任务 B 抓错进程 | 每次重启蓝牙后重新 `pidof audiohalservice.qti` |
| logcat buffer 冲掉关键打点 | 事后翻不到 | 严格先起抓取再触发；不玩游戏、不做无关操作 |

---

## 7. 判定后的走向

- **B2 可用** → 落盘方向 B 修复方案：`observe_setup_codec()` 重排为「先 end → 再 setup_codec → 延迟 start」，配置走缓存补发，HAL 接受；再补开流。
- **B2 作废** → 落盘 B1 方案：hook `is_aidl_enabled()`，仅当 LR == 基址 + `0x6ada30` 时返回 false，让 ROM 走 AOSP 完整恢复链（`btif_a2dp_source_start_session()` → 会话重建 + StartRequest + 开流 + 通知框架，全部由 ROM 完成）。

两种走向都**不是方案 3**；目标始终是 reconfig 到 L2HC 后耳机真正有声。

---

## 8. 实测执行记录（21:26–21:28）

> 用户现场指令：**不重启蓝牙**，直接发重建语句。已遵守——全程未 disable/enable 蓝牙。

### 8.1 执行前置
- 设备 `ed35afed`，包 md5 `66b7c46f…` = 本地诊断版，未换包、未设 prop。
- 实时状态：A2DP active 设备 `5D:32` 在连，`Current Codec: L2HC`，但用户报告「连接还是炸的」（codec 显示对、没声）——即坏路径终点。
- 网易云音乐 `state=PLAYING`，AudioTrack 96000Hz `state:started`（与 L2HC 96k 匹配）→ 有 PCM 源。
- HAL pid `25077`；抓取 `G:/CodecInjector/.cache/q6_stack_log.txt`（全量，实时写）。

### 8.2 触发
```
am broadcast -p com.android.bluetooth -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 1   # AAC
am broadcast -p com.android.bluetooth -a io.github.wxxsfxyzm.codecinjector.action.SELECT_CODEC --ei index 16  # L2HC
```
两发均 `Broadcast completed: result=0`。

### 8.3 抓到的关键时间线（全部来自实抓）
```
21:27:17.982  CodecInjector  l2hc_vendor_open / config 96000,192 / encoder_init 96000,960
21:27:17.985  BTAudioProviderStub startSession A2DP_SOFTWARE_ENCODING_DATAPATH
              BTAudioSessionAidl OnSessionStarted pcmConfig 96000/24bit  ← 新会话起来了
21:27:18.175  CodecInjector  codec_select requested=16
21:27:18.327  btif_av.cc:2990 Reconfig done - Ignore calling startSession()  ← MIUI 私有分支仍在
21:27:18.333  BTAudioSessionAidl ReportAudioConfigChanged invalid non-a2dpConfig type  ← 就地更新被 HAL 拒（1 次）
21:27:18.334  CodecInjector  session_restart 96000 96000  ← 我们的 end+start 命中（G1 ✅）
21:27:18.334  BTAudioProviderStub endSession → startSession → OnSessionStarted  ← 会话真重建了
```

### 8.4 判据逐条核对（诚实标注）
| 判据 | 结果 | 说明 |
|---|---|---|
| G1 session_restart | ✅ 命中 | `session_restart 96000 96000` |
| G2 流 Started | ⚠️ 未直接抓到 | 见 8.5 打点缺口 |
| G3 写路径在跑 | ❌ 无法判定 | `write_req`/`raw_fmq_read` 打点在当前诊断版**未启用**（事件名清单无此项），不是"跑=0"，是"没打点" |
| G4 输出仍是 A2DP | ✅ | audio active device 未切 speaker |
| O `Data 0/2880 overflow` | **0 次** | 重建后未见饿死签名 |
| `DATAPATH is not ready` | **0 次** | 对比 §35.9.7 坏路径必现，这次没有 |
| `Ignore calling startSession` | 1 次 | ROM 私有分支仍走，但被我们的重建兜住 |

### 8.5 ★ 判据缺口（下一轮必须先补）
当前诊断版只有 `probe_*` / `l2hc_*` / `session_restart` 打点，**没有** `write_req` / `raw_fmq_read` / `ReadAudioData`。所以"PCM 没饿死"目前只能从 `overflow=0` + `DATAPATH-not-ready=0` 反推，**属于间接证据，不是铁证**。
- 后果：不能据此宣布 B2 可用，也不能宣布作废。
- 下一轮：加一行 `raw_fmq_read got/want` 打点（`l2hc_interface.cpp` 已有 `raw_read_logs` 变量可复用），重建后看是否 `got==want==2880` 持续——这是 §4.5 要的唯一硬判据。

### 8.6 阶段结论
- **观察窗口充足**：抓取文件覆盖到 `21:28:35.503`（40 MB），重建在 `21:27:18.334`，**有效观察 77 秒**。`overflow=0` / `DATAPATH-not-ready=0` 不是"抓太短没看到"，而是 77 秒内确实没出现——结论可信度从"疑似"抬到"可信"。（注：后台抓取 task `EXqnVI` 于 21:28 因 adb 连接中断终止，但文件已完整落盘覆盖全窗口。）
- **推翻了一个旧假设**：文档曾担心"end+start 会把 PCM 掐死"（§4.5 推论）。本次实测重建后 77 秒无饿死签名，**至少没有立刻饿死**，B2 没有被证伪。
- **仍未坐实**：缺 `raw_fmq_read` 硬打点，写路径是否在跑是间接推断。
- **还暴露顺序问题**：`invalid non-a2dpConfig`（18.333）发生在 `session_restart`（18.334）**之前**——配置先被 HAL 拒、再重建会话，正是 §4 说的"顺序反了"。即使 PCM 活着，配置仍是旧的；这要靠 B 方案重排顺序解决（先 end → 再 setup_codec → 再 start）。
- **下一步（待用户拍板）**：先补 `raw_fmq_read` 打点做一次铁证实验，还是直接按"顺序反了"的已知结论落盘 B 方案（先 end 后 setup，B1/B2 择一）。**不自动改代码。**

---

## 9. ★★ 21:32 用户纠错：Q6 判据完全选错层（本次实验判定无效）

> 用户指出：**从开始到现在一直是耳机连接、扬声器出声，Q6 广播后毫无变化。**
> 复核确认用户是对的。这是本方案最严重的判据错误，必须留存。

### 9.1 硬事实（AudioService 路由，才是决定出声的层）
```
网易云 player piid:942399  state:started  deviceIds:[3]   ← device 3 = 扬声器
device 2095 = 蓝牙 A2DP 的内部 device id
21:14:46.691  player → deviceIds:[2095]      （蓝牙连上，短暂路由到耳机）
21:14:53.052  datapath not ready
21:14:53.060  player → deviceIds:[3]         （同一秒全掉回扬声器）
21:27:18      我们广播重建 → 无任何 player 切回 2095
```
**⇒ Q6 广播重建后，音乐仍在扬声器。用户从头到尾听到的都是扬声器，完全一致。**

### 9.2 我错在哪
1. **选错层**：用栈/HAL 侧信号（`overflow` / `DATAPATH-not-ready`）推断出声，但它们不决定路由。决定"耳机有没有声"的是 **AudioService 把媒体流路由到 device 3 还是 2095**。
2. **假阴性陷阱自己踩了**：`overflow=0` 不是 PCM 活着，而是**流根本没进蓝牙 FMQ、没人读**。§4 明明写了这条陷阱，判读时没执行。
3. **G4 守卫判断错**：§4 要求"输出仍是 A2DP"，我实际查的是 `bluetooth_manager.active_a2dp_devices`（蓝牙栈自认为 active），不是 AudioService 实际路由。二者不一致**就是 bug 本身**，我却当成守卫成立。

### 9.3 结论改写
- ❌ 原结论"PCM 没饿死、B2 可用" **作废**。
- ✅ 新结论：**重建 HAL 会话对出声无影响，因为音频流从未被路由回蓝牙**。问题指向更前面一层——**AudioService 路由没切过去**（或切过去又立刻掉回 speaker），不是 datapath 死活。§8 的"三层重建"推演第三层找错了对象。

### 9.4 唯一可信判据（后续实验必须遵守）
以**用户耳朵** + **`dumpsys audio` 里该 player 的 `deviceIds`** 为准：`2095`=耳机、`3`=扬声器。
栈侧/HAL 日志只能作辅助，**不得单独用来宣布修复**。

### 9.5 下一步方向（待重新定位，未落盘）
病根重定为"路由没切到蓝牙/切了立刻掉回 speaker"。需在 AudioService 侧查：为何 `handleBluetoothActiveDeviceChanged A2DP → 5D:32` 之后媒体流仍停在 speaker，以及 21:14:53 掉回 speaker 是谁触发的。**先定位路由，再谈重建流。** 不自动改代码。
