# CodecInjector 换设备交接指南（详细版）

> 最后更新：2026-12-11 20:05 GMT+8。目标是换设备/换新会话后**自包含接手**，不必翻聊天记录。
> 本文件随项目走。更细的逐条推演见 `docs/codec-switch-fix-plan.md`、`docs/auto-connect-race-fix-plan.md`
> （§1–§34，1458 行）和 `.workbuddy/memory/2026-12-1{0,1}.md`；待办见 `TODO.md`。

---

## 0. 一句话现状

项目是给小米/MIUI 蓝牙栈注入 **L2HC（vendor codec `0x4c37`，vendor_id `0x27d`）** 的 LSPosed 模块。
**核心 bug 未解决**：断连重连时首次 `SET_CONFIG` 落 AAC，之后切 L2HC 撞 MIUI
`btif_av.cc:2990 Ignore calling startSession()` → software datapath 不启动 → **扬声器出声**。
冷启动正常，只有「取消连接→再点连接」复现。
当前在 **fix 分支的 B 实验版**（拒绝耳机抢跑的 AAC SET_CONFIG），实测仍失败、扬声器。

---

## 1. 用户约定（必须遵守，血泪教训）

- **方案 3 永久屏蔽**：「接受 AAC 降级 / `framework_select=false` 一直 AAC」不作为任何候选或回退，即使有声也不行——用户不接受 AAC 音质降级。
- **先落盘、不自顾动手**：改代码/装机前先把方案写进文档给用户过目，得到确认再动手。
- **不要白名单**：门控只能用运行时协商状态（如 Echo1 的 `negAudioCap` / `negotiated_recent()`），不写死设备地址。
- **单变量实验**：每次只加一个改动，带编译期 `constexpr bool` 开关便于一键回退；归因要干净。
- **证据优先**：先量再改；结论要带 logcat/btsnoop/反汇编字节证据，明确区分「已证伪」与「待验证」。
- **区分抓包时间**：不要混用「昨晚新抓包」与「前几天老抓包」的因果结论。

---

## 2. 环境与工具链（换设备后逐项重新核对）

| 项 | 值 / 说明 |
|---|---|
| 项目路径 | `G:/CodecInjector`；参考老项目 `G:/L2HC`（`l2hc-android17`、`l2hc-mbb`），工具 `G:/L2HC/work/tools` |
| JDK | **21**：`G:/L2HC/work/tools/jdk21/jdk-21.0.13.1+2`。AGP 要求 ≥21，只有 17 会触发 toolchain 自动下载 → 卡在 GitHub 超时。曾手动把完整 JDK21 zip（205MB，Temp/jdk21.zip）解压到该目录 |
| Gradle | **9.9.2**：`G:/L2HC/work/tools/gradle-9.9.2-extract/gradle-9.9.2/bin/gradle`；wrapper 不可用（缓存 dist hash 不符，会重新下载超时） |
| 代理 | 端口**每次可能变**，绝不写死。**统一走 `build-g.sh`**：脚本从 `$HTTP_PROXY` 动态解析 host/port，每次运行覆盖生成 `.cache/proxy-init-build-g.gradle`。旧 `work/gradle-proxy.init.gradle`（写死 13680）与 `.cache/proxy-init-current.gradle`（写死 49174）均已作废，勿用 |
| NDK/CMake | NDK `30.0.16138531`、CMake `4.1.2`、SDK platform 37（`G:/L2HC/work/tools/android-sdk`） |
| 设备（原） | `ed35afed` / 小米 17 Pro Max (2509FPN0BC) / Android 17 (API 37)；蓝牙耳机 FreeClip 2 `C0:E5:79:96:5D:32`。口述称已离线需换设备，但 20:00 实测 `adb devices` 仍显示在线、状态 `device`——**以实测为准，换设备后重核序列号与 LSPosed 作用域** |
| Git Bash 坑 | `adb push`/`adb shell` 绝对路径要 `export MSYS_NO_PATHCONV=1` + `cygpath -w`；远端路径用 `//data/local/tmp/xxx`；**拉二进制必须 `adb exec-out cat`**，用 shell `>` 重定向会被 CRLF 破坏 |
| 模块包名 | `io.github.wxxsfxyzm.codecinjector`（LSPosed 作用域勾 `com.android.bluetooth` / `com.xiaomi.bluetooth`） |
| host 测试 | 无 host clang++，`scripts/host-tests.sh` 跑不了；夹具修复不影响 APK（test 不进 CMake 目标） |
| **本机临时目录** | 系统 `TEMP/TMP` = `C:\Users\Polar\AppData\Local\Temp`（**不改全局**）。Gradle 侧通过 `build-g.sh` 把 JVM tmpdir / 缓存全部重定向到 G 盘，见下 |

**编译命令（唯一入口：`build-g.sh`，已干跑验证）**：
```bash
# 常规构建（默认 task = :app:assembleDebug）
bash G:/CodecInjector/build-g.sh
# 指定 task
bash G:/CodecInjector/build-g.sh :app:assembleDebug
# 只核对解析出的路径/端口、不编译
BUILD_G_DRY_RUN=1 bash G:/CodecInjector/build-g.sh
# 产物 app/build/outputs/apk/debug/app-debug.apk
```
脚本做的事（全部**进程级**，不动系统全局）：
1. `GRADLE_USER_HOME=G:/CodecInjector/.gradle-home` → caches/daemon/native 全落 G 盘，不再写 `~/.gradle`；
2. `-Dorg.gradle.jvmargs=... -Djava.io.tmpdir=G:/CodecInjector/.cache/tmp` → Gradle/JVM 临时文件落 G 盘；
3. 从 `$HTTP_PROXY` 动态解析端口 → 覆盖生成 `.cache/proxy-init-build-g.gradle`，不写死端口；
4. 强制 `--no-daemon` → 避免旧 daemon 持有旧 `GRADLE_USER_HOME`/jvmargs 导致改动不生效。

**首次切到新 `GRADLE_USER_HOME`**：依赖需重下一次（走动态代理）。想跳过可把 `~/.gradle/caches` 复制到 `.gradle-home/caches`（**别复制 `daemon/`**，PID 锁会冲突）。
核对产物：`python -c 'import zipfile; z=zipfile.ZipFile("...apk"); so=z.read("lib/arm64-v8a/libcodecinjector.so"); ...'`
查 native 日志标记判断是哪一版（`echo_reset_on_connect` / `echo_cap_sent` / 等）。

**装机 + 重载作用域**：
```bash
adb -s <序列号> install -r app/build/outputs/apk/debug/app-debug.apk
adb -s <序列号> logcat -c
adb -s <序列号> shell 'svc bluetooth disable'; sleep 3
adb -s <序列号> shell 'svc bluetooth enable';  sleep 9
adb -s <序列号> shell 'pidof com.android.bluetooth' || adb -s <序列号> shell 'pidof com.xiaomi.bluetooth'
adb -s <序列号> logcat -d -v threadtime -s CodecInjector:W | tail -n 40
```
（重启蓝牙让 LSPosed 用新 so 重新注入；看 `echo_installed` / `*_installed` 确认 hook 装上。安装会换 app 路径，用 `pm path` 取新路径后 md5 核对。）

---

## 3. 当前工作区 / git 状态（换设备前快照）

- 分支：`fix` @ `20f89ac`；**stash 已清空**（main 对比时的 stash 已 pop）。
- 工作区改动（tracked，3 个）：`l2c_echo_hook.cpp`、`l2c_echo_state.cpp`、`l2c_echo_state.h`。
- 未跟踪：`TODO.md`、`docs/HANDOVER.md`、`docs/auto-connect-race-fix-plan.md`、`docs/codec-switch-fix-plan.md`、`.cache/`、`.workbuddy/`。
- **代码开关当前值**（`codec-l2hc/src/main/cpp/l2c_echo_hook.cpp`）：
  - `kPairingFramesOn = false`（昨晚那批配对诱导帧关闭：cap_send/msgid1、desc_send/msgid35、audio_cap_req_send/msgid45、SDP 0xFE35 注入）
  - `kRejectPeerAacSetConfig = true`（B 实验：拒绝耳机抢跑 AAC SET_CONFIG，hook `_Z19bta_av_ci_setconfighhhbh` 改 err_code=1）
  - Echo1 主动探测（AVDTP connect event 0x10）+ G1b reset（断连 0x11/建链 0x10 清握手状态）保留
- Java `L2hcFeature.java`：`conn+{500,1500,3500}` 三次 trySelect 保留；F' 的 300ms settle 已回退（备份 `.cache/fprime_settle_revert_20261211_1435.patch`）。
- **设备上是 B 实验版 APK**（扬声器状态），不是干净 main。

---

## 4. 协议背景：L2HC 是怎么被"发现"的

理解 bug 前必须懂这条链（作者注释在 `l2c_echo_hook.cpp:331-332`）：

> **耳机只有在收到手机发出的 Echo1 之后，才会启动 codec 发现。**

```
ACL 建链
  → 手机 SDP 插入 0xFE35 记录（+0.8s，已成功）   ← 让耳机"愿意"通告 L2HC
  → 手机发主动 Echo1（[3F][05][01][09]...）      ← 让耳机"开始" codec 发现
  → 耳机通过 Hiecho 交换能力（msgid 35 设备描述 / msgid 45 音频能力 / negAudioCap）
  → 耳机 GET_CAPABILITIES 通告 L2HC（SEID 25 / codec 0x4C37，显示为 vendor）
  → 栈 selectable 出现 L2HC → 首次协商选中 L2HC
```

**关键协议事实**：
- Echo1/Hiecho：SDP service `0xFE35`，AVDTP 层 msgid 35（SID 9）、`echo_rx_req`、proactive Echo1、`echo_cap_acked`。
- 老项目 `G:/L2HC/l2hc-android17/src/bt/hiecho.c`：连接期 Echo1 设 `negAudioCap=1`；其 conf `advertise_l2hc=0`，native 不做配对期宣告。
- B3/MBB 帧 `37 01 01`（`HUAWEI_B3_L2HC_HEX`）：能力宣告，老项目 `G:/L2HC/l2hc-mbb/.../MbbCore.java` 有定义但**零调用点**，未验证可写耳机档案。这是"能力持久化"路线的潜在抓手。
- AVDTP 事件码（已按 AOSP+真机校正）：`0x10=AVDT_CONNECT_IND_EVT`（建链）、`0x11=AVDT_DISCONNECT_IND_EVT`（断连）；**`0x16` 不是断连**（早期误判已纠正）。
- btsnoop 方向判定：**HCI flag=0 是 host→ctrl（机→耳），flag=1 是 ctrl→host（耳→机）**。不要靠 CID 猜方向（BR/EDR L2CAP 面向连接模式，CID 动态、无 PSM，信令负载直接从 AVDTP 头开始，按 PSM 过滤会一条都找不到）。

---

## 5. 核心结论（别再重复走过的弯路）

### 5.1 AAC→L2HC 切换无声的根因（`codec-switch-fix-plan.md`）
写 preference → `codec_select requested` → `BTA_AvReconfig` → ROM `btif_av.cc:2990`
`Ignore calling startSession()` → `A2DP_SOFTWARE_ENCODING_DATAPATH is not ready` → 路由回扬声器。
- ROM 与 AOSP 分叉是决定性差异：AOSP 会 `Reconfig done - calling startSession() to audio HAL`
  → `btif_a2dp_source_start_session()`；本 ROM 跳过。
- 坏的是 **AVDTP 流生命周期**（流停在 Opened，`AVDT_WriteReq` 不再被调用），不是 L2HC 编码本身：
  切换前后 `l2hc_vendor_config 48000/320`、`l2hc_encoder_init 48000/480`、`l2hc_encoder_bitrate 320/0x0160`、CIE 字节逐项相同。
- 已排除：`end_session`+重建 HAL 会话（transport 随之销毁）、只重建不结束（`start_session()` 有 `session_==provider` 短路）、强制 `start_session_internal()`（provider 收不到）。mode 4 补发 START 有效但对端回 start_ok 后又被 6 次 SUSPEND 挂起。
- 修复方案 A+B（未实施）：A 把 HAL 会话重建挪到 ROM `setup_codec` 之前；B 恢复开流（优先 `btif_a2dp_source_start_session()`，兜底补发 `AVDT_StartReq`）。调试开关 `setprop debug.codecinjector.restart 0..4`，定案后删、改为 mode 5。

### 5.2 断连重连落 AAC 的根因（`auto-connect-race-fix-plan.md` §30 决定性反证）
- **main 干净包也完整复现**，bug 与 fix 握手代码（配对帧/Echo1/G1b）**无关**。四组对照：main/fix × 冷启动/断连重连 = 冷启动都健康、断连重连都坏。
- **「切换早晚」不是主因**：fix 0.5s 切、main 3.5s 切 L2HC 都扬声器。早晚都失败。
- **病根一句话**：只要首次 AAC `SET_CONFIG` 被接受，再走 `reconfig→L2HC` 就撞 MIUI `Ignore calling startSession()`，datapath 永远起不来。
- 故障会话有**两条 AVDTP 连接**，耳机侧那条先发 AAC，手机侧后发 L2HC（字节铁证见 §5.4）。冷启动健康会话只有手机侧一条 L2HC 连接。

### 5.3 华为基准（§21）—— 证明"首次即 L2HC"是可能的
华为抓包 `G:/L2HC/work/logs/huawei/bt_log/btsnoop_hci_*.log`，地址 c0:e5:00:00:00:32：
```
01:41:30.435  Hiecho 握手（手机主动）           ← 在 discover 之前
01:41:31.239  AVDTP DISCOVER CMD
01:41:31.281~327 GET_CAP seid=1(SBC)/9(AAC)/17(0x4C36)/25(0x4C37)
01:41:31.329  ★ SET_CFG CMD ... ff 7d 02 00 00 37 4c ...  ← 首次即 L2HC
              SET_CFG ACP → OPEN → START。全程无 RECONFIG。
```
多份抓包（20261108_201424、20261210_223346、20261210_224232）交叉验证全部首次 SET_CFG = `37 4c`。
**对照**：小米修复后能力已可见，但时序倒置（先 SET_CFG(AAC) 后 discover/getcap），L2HC 晚约 209–376ms 才进 selectable → 必然走 reconfig 坏路。华为从不 reconfig。

### 5.4 btsnoop 字节铁证（§25/§26）—— 谁抢跑了
```
@125.009 flag=1 耳→机 SET_CFG CMD
raw = 08 24 01 00 07 08 00 02 80 01 04 83 82 70
      media_codec: codec_type=0x02 = AAC   ← 耳机抢跑 AAC
@125.687 flag=0 机→耳 SET_CFG CMD
raw = 64 24 01 00 07 0c 00 ff 7d 02 00 00 37 4c 02 04 01 60
      vendor_id=0x0000027d codec_id=0x4c37 = L2HC  ← 手机随后 L2HC
```
§26 交叉验证：耳机 GET_CAP 时**手机应答里已带完整 L2HC 能力块，但耳机仍选 AAC** → 瓶颈不在手机暴露能力，而在耳机侧"按档案选 SEP"的逻辑。

### 5.5 已证伪 / 排除的方向（别再试）
| 方向 | 结论 |
|---|---|
| Echo1 提前、G1b reset、关配对帧、F' settle | 全部无效——都在「加速切换」轴上，病根在首次配置协商 |
| 同步 barrier（§20） | `setCodecOtaConfig` 与 `ProcessSourceGetConfig` 同 BTA 线程 tid=32404，同步等待死锁；且 `bta_av_ci_setconfig` 不携带 codec content，只有接受/拒绝开关 |
| **B 实验：拒绝耳机 AAC SET_CONFIG** | hook 生效、耳机退回标准协商，但手机自己又选 AAC → 老坏路，失败（§32） |
| 「L2HC 掉出 selectable」前提 | 错误（§33）：L2HC 其实进了 selectable（显示为 `Unknown`），只是晚约 376ms；改可选集无收益 |
| hook `is_aidl_enabled`/`.bss` 逃生开关 | 会让耳机和扬声器都无声，已 git checkout 撤销 |
| framework_select=false 默认 | 落 AAC 时一直停在 AAC（真降级），即方案 3，永久屏蔽 |

### 5.6 当前主攻方向（§34，已反汇编、未实施）
- **P3（推荐）**：hook `SelectSourceCodec` 强制选 L2HC。符号 `_ZN7BtaAvCo17SelectSourceCodecEP11BtaAvCoPeer`
  （旧 so `0x6728ac`，4116B），返回 codec config 指针（来自 `FindPeerSink(peer, codec_index=w2)` @ `0x67df18`）。
  内部 `UpdateAllSelectableSourceCodecs`@`0x671f74` 刷新 selectable，遍历 `peer->sinks@+0xbe8`，
  `SaveNewCodecConfig`@`0x67396c` 保存副作用。**无等待、规避死锁，是根因解**。
  坑：① `SaveNewCodecConfig`/`peer+0xba0` 副作用要保持一致；② L2HC vendor `0x4c37` 的 codec index 要运行时按 config 字节比对、不能硬编码。
- **P2（备选）**：拒绝后拦 AAC 重选 + 异步放行。与 P3 实为同一函数，只是「拒绝后窗口」触发；异步放行在 BTA 线程无法同步等（§20），延迟重选本质又撞 reconfig 坏路，门控更窄但风险高。
- 门控统一用运行时 `negotiated_recent()`/negAudioCap，普通 AAC 耳机放行不误伤。
- 实验顺序：**P3 单独 → P3+B → 最后 P2**，每次一个变量。方案 3 永久屏蔽。

### 5.7 反汇编方法（可复用）
- 真机 so 已拉到本地 `.cache/libbluetooth_jni_device2.so`（16.37MB，段名被抹）。符号地址从旧 so
  `G:/L2HC/_reverse/libbluetooth_jni.so` 的 `.gnu_debugdata`（xz→ELF symtab，24815 符号）取。
- `core/src/main/cpp/elf_symbols.cpp:141` 支持解压 `.gnu_debugdata`，运行时按 mangled name 解析；**旧地址只用于理解逻辑，不可硬编码到代码**（真机版本不同）。
- 内部符号不在明文 dynstr 也能 hook（B 实验的 `bta_av_ci_setconfig` 成功证明）。hook 后先看 `*_installed` 日志确认装上，没装上就如实报告。

---

## 6. 关键文件与备份清单

| 文件 | 用途 |
|---|---|
| `docs/auto-connect-race-fix-plan.md` | 自动连接竞态全部推演（§1–§34，1458 行）；重点 §20/21/25/26/30/31/32/33/34 |
| `docs/codec-switch-fix-plan.md` | AAC→L2HC 切换坏链根因与修复方案（§1–§11） |
| `TODO.md` | P0/P1/P2 待办 + 环境备忘 |
| `.workbuddy/memory/2026-12-1{0,1}.md` | 逐日实验日志、用户纠正、完整时间线 |
| `.workbuddy/backups/20261211-1600-main-baseline-check-pre/` | main 对比前的 fix 工作区快照（cpp/h + patch + status） |
| `.workbuddy/backups/` 其余 40+ 个 | 各次实验前的代码快照（按日期+实验名） |
| `.cache/fprime_settle_revert_20261211_1435.patch` | F' settle 回退补丁 |
| `.cache/libbluetooth_jni_device2.so` / `.cache/old_debugdata.elf` | 真机蓝牙 so、旧 so 解压出的符号 ELF（反汇编用） |
| `build-g.sh` | **唯一编译入口**：缓存/JVM tmp/代理全部钉在 G 盘，端口动态取、可 `BUILD_G_DRY_RUN=1` 干跑核对 |
| `.cache/proxy-init-build-g.gradle` | `build-g.sh` 运行时按 `$HTTP_PROXY` 覆盖生成，**勿手改** |
| ~~`G:/L2HC/work/tools/btsnoop/avdtp_caps.py`~~ | **已失效**：`tools/btsnoop/` 目录不存在、`avdtp_caps.py` 找不到（20:00 实测）。GET_CAP/SET_CFG codec 内容解析需另找或重写；`_audit3/avdtp_sep.py`、`avdtp_full.py` 仍在 |
| ~~`.cache/proxy-init-current.gradle`~~ | **已作废**（端口写死 49174），勿用，改用 `build-g.sh` 生成的版本 |
| `G:/L2HC/work/_audit3/avdtp_*.py`、`avdtp_full.py`、`avdtp_sep.py` | AVDTP/btsnoop 解析工具（实测存在） |

**APK 备份**：`G:/L2HC/work/logs/device_backup/`
| 文件 | 版本 |
|---|---|
| `codecinjector_main_cc06385_20261211.apk` | 干净 main（MD5 `cbc9650b…`），本地编译 |
| `codecinjector_main_device_*.apk` | 干净 main，从设备拉取 |
| `codecinjector_fix_exp_20261211_1554.apk` | fix 握手包关闭版 |
| `codecinjector_fix_exp_20261211_1612.apk` | fix 断连重连复现版 |
| 本地产物 `app/build/outputs/apk/debug/app-debug.apk` | 当前 = B 实验版 |

---

## 7. 复现 / 验证 SOP

**复现扬声器 bug**：装机 → 重启蓝牙 → 等自动连上 → 设置里**取消连接 → 再点连接**（冷启动不复现，必须断连重连）。可反复多做几次，竞态非每次必现。

**判定坏链的关键日志行**（按时间顺序，main 包 16:19 那次）：
```
16:19:10.204  ProcessSetConfig → bta_av_ci_setconfig avdt_handle=2 → AVDT_ConfigRsp  ← 耳机侧 AAC SET_CONFIG
16:19:10.307  SetActivePeer: codec = AAC                        ← 首次落 AAC
16:19:10.778  l2hc_autosel_check sel=true cur=false             ← 想切 L2HC
16:19:13.780  SelectSourceCodec → BTA_AvReconfig                ← 3.6s 后才 reconfig
16:19:13.887  Reconfig done - Ignore calling startSession()
16:19:13.937  A2DP_SOFTWARE_ENCODING_DATAPATH is not ready      ← → 扬声器
```
**健康路径**（首次即 L2HC）：
```
AVDT_ConnectReq → DiscoverReq → GetCapReq seid=1/9/17/25
→ SelectSourceCodec sep_idx=16 → AVDT_OpenReq seid=0x19
→ SetActivePeer codec_id=0x4c37 → AVDT_StartReq
```
无 `ConfigInd`/`Reconfig`/`codec_select requested`/`Ignore calling startSession`/`datapath not ready`。
`mAclTxQueueLength=4`（正常）；TxQueue 全 0 表示没有媒体在流，此时"无声"不构成证据。

**抓取命令模板**：
```bash
adb -s <序列号> logcat -d -v threadtime 2>/dev/null | grep -iE "AVDT_|SetActivePeer|codec_select|Ignore calling startSession|datapath is not ready|BTA_AvReconfig|l2hc_autosel|ConfigInd|Reconfig" | head -n 150
adb -s <序列号> logcat -d -v threadtime -s CodecInjector:W | tail -n 80       # 模块 hook 打点
adb -s <序列号> shell 'dumpsys bluetooth_manager' | grep -iE "mCodecConfig:|Current Codec|ACTIVE"
adb -s <序列号> shell 'dumpsys media.audio_flinger' | grep -iE "A2DP|speaker|deviceIds"  # 实际路由
```
**btsnoop**：小米路径 `/data/misc/bluetooth/logs/btsnoop_hci_*.log`；拉出后用 `G:/L2HC/work/_audit3/avdtp_sep.py` 等解析。方向看 HCI flag（见 §4）。
**确认手机 APK 版本**：`pm path` 取路径 → `adb exec-out cat <path>/base.apk | md5sum` 与本地产物比对。

---

## 8. 恢复可用状态（把 main 干净包推回去）

```bash
adb -s <序列号> install -r "G:/L2HC/work/logs/device_backup/codecinjector_main_cc06385_20261211.apk"
adb -s <序列号> logcat -c
adb -s <序列号> shell 'svc bluetooth disable'; sleep 3
adb -s <序列号> shell 'svc bluetooth enable';  sleep 9
```
main 包冷启动 L2HC 有声（用户实听确认），作为"可用状态"比 B 实验版好；但断连重连也会复现 bug（这是 ROM/耳机侧行为，非模块引入）。

---

## 8.5 最新状态（2026-12-12 00:34）—— A2 方案主体打通，比 §9 的旧描述新

> §9 的"当前主线 P3/P2"是 12-11 21:15 之前的旧状态，已被证伪并作废。以此节为准。

- **设备上装的是 A2 版**（`FORCE_FULL_CYCLE=true` + `FORCE_L2HC_AVAILABLE=false` +
  `kSessionRestartOn=true` + 双 hook + scope 含 `system`）。装机前备份见
  `.workbuddy/backups/ci_before_a2*.apk`。
- **核心 bug 已实质打通**：坏路径（物理重连 → AAC 首次配置 → `Ignore calling startSession()`）
  下，Q6 `session_restart` 补 software session + A2 cycle 用 L2HC 重建 a2dp output/patch，
  有效复现样本（00:25:33 / 00:31:44）均见 `state=STARTED 1track` + player `deviceIds` 指蓝牙。
- **A2 流健壮，不需续命**：停播 8.5 分钟后复播，patch 复用、`deviceIds` 一次就位、
  `Suspend count` 全 0，不依赖任何外部脚本。
- **手动切 codec ≠ 坏路径复现**：纯来回切无坏路径指纹、不产生该 bug；坏路径必须有物理重连。
- **未闭环项**：用户需最终耳朵确认一次干净的坏路径复现（无中途物理断连干扰）持续有声；
  00:32:03 出现过一次耳机侧主动断链（`0x13`），待确认是否人为合盖。
- **已作废判断**：00:10 那段"1.3s player 迁移竞争是病根"——样本是手动乱按、未确认复现，
  不再作为任何结论依据。详见 `docs/direction-a2-full-cycle-plan.md §7`。

---

## 9. 未完成任务（见 TODO.md 详情）

- **P0**：闭环「耳机有声」实测（放音乐看 TxQueue 增长 + btsnoop 核对 RTP PT=96/ts 步进 480/L2CAP 包长 413）；落 AAC→L2HC 切换修复（codec-switch-fix-plan.md 方案 A+B + mode 5）。
- **P1**：修 `codec-l2hc/src/test/cpp/l2hc_codec_info_test.cpp` 夹具三处缺陷（`kPeer` 12B→真实 15B `0c 00 ff 7d 02 00 00 37 4c 02 14 01 60 08 00`、反例改索引 7/8、补掩码断言，重跑 9 个测试全绿）；清理设备 `/data/local/tmp/` 的 `oldtest`/`tt_*` 与工作区 `.cache/temp/verify/`。
- **P2**：栈侧 vendor codec 表无 0x4C37 条目（信息性打印，不影响功能）；老 `com.l2hc.mbb` 仍 enabled 且 scope 含蓝牙；`echo_lcb_missing` 每 5s 噪声；`stack.cpp` 硬编码 so 路径与 `+0x1fe` 偏移（Android 16 需单独处理）；无 host clang++。
- **当前主线**：§35 的 P3（`FindPeerSink` 入口改选择，上策）——用户 20:25「先做吧」= 按约定②先落方案过目，方案已落 §35，**未写代码、未装机**。实验顺序已修订为「B+P3 打头 → 单独 P3 对照 → P2 备选」（§34.4 的「先 P3 单独」大概率白测：首次 select 在 10.307s、L2HC 晚 376ms 才 selectable）。**20:43 探测实测**：① 真机 L2HC codec index = **29**（AAC=1，正确入参带 1 字节前缀）；② `FindPeerSink` hook 入口的 `__builtin_return_address(0)` **确认拿到原始调用点**（实测 a=1 偏移 1840/2480 与旧 so 调用点 bl+4 逐字节相等），→ P3 门控走 §35.7 方案 1（LR 收窄），无需改落点。两问题已解，见 §35.7d。**待验证 1 已结案（20:55）**：用户按「取消连接→再点连接」复现扬声器 bug，`dumpsys` 铁证首次落 AAC、L2HC 迟到 286ms（§35.9.1）；坏路径下 P3 有介入窗口。探测版 APK 装机（md5 `c0adae02…`），设备上是探测版非 B 实验版，装前 B 版备份于 `device_backup/codecinjector_before_probe_20261211_2043.apk`。**★ 21:15 决定性反证：P3/P2 整条路线判定无效**（§35.9.7）——诊断打点坐实：坏路径下音频层 21:14:41 已落 AAC（耳机侧抢跑 SET_CONFIG），SelectSourceCodec 选 L2HC 晚 11 秒（事后追认），改 codec 选择来不及；且 select 时刻 codec_index=16(L2HC) 不是 1，门控永不命中。病根=耳机抢跑首次 SET_CONFIG 落 AAC，**不在栈选哪个 codec**。剩余方向待用户拍板：修 B 门控去握手依赖 / 回 codec-switch-fix-plan.md 方案 A+B（修 MIUI reconfig 后 datapath 不启，非方案3）。设备当前诊断版 `66b7c46f…`；备份齐全（P3 `1ee3b5db…`、探测 `c0adae02…`、B `90fb36a7…`）。方案 3 永久屏蔽。
