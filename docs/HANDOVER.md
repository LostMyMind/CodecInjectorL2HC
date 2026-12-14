# CodecInjector 换设备交接指南（详细版）

> 最后更新：**2026-12-14 13:10 GMT+8**。目标是换设备/换新会话后**自包含接手**，不必翻聊天记录。
> **§0/§2/§3 是当前状态；§4–§8 是历史推演档案（12-11 前后的实验，部分措辞已过时，注明处为准）。**
> **⚠️ §0 的 A2 描述已过时**：2026-12-14 13:10 用户拍板删除 A2 与 system scope（第一轮停强切后 A2 门控零命中＝死代码；采样率已证实只靠蓝牙进程 native `session_restart`，见 `docs/respect-peer-codec-decision.md` §5.19、`docs/framework-hook-removal-plan.md`）。下方 §0/§8.5 提到"A2 有效修复/scope 含 system"处均为决策前档案，以本条为准。
> 逐日实验日志见 `.workbuddy/memory/2026-12-{10,11,14}.md`；待办见 `TODO.md`（已按 PR review 重写）。
> 本文件随项目走。更细推演见 `docs/codec-switch-fix-plan.md`、`docs/auto-connect-race-fix-plan.md`（§1–§34）。

---

## 0. 一句话现状（2026-12-14，以此为准）

项目是给小米 HyperOS 4 蓝牙栈注入 **L2HC（vendor codec `0x4c37`，vendor_id `0x27d`）** 的 LSPosed 模块。
设备 `ed35afed` / 小米 17 Pro Max (2509FPN0BC) / Android 17 (API 37)。三 codec 共存：SSC(18) + AAC-ELD(17) + L2HC(16)，从 baseline 就注册（`app/src/main/cpp/codecs.cpp:9-13`）。

**核心 bug 已有有效修复（A2 full cycle，见 §8.5）**：断连重连首次 `SET_CONFIG` 落 AAC → 切 L2HC 撞 MIUI
`Ignore calling startSession()` → datapath 不启 → 扬声器。A2 用 L2HC 重建 output/patch 已闭环（真机耳朵+`deviceIds` 蓝牙+`STARTED`）。

**当前工作重心 = 应对 PR #2 的 reviewer 意见**，已做两轮并推到 fork：
- **第一轮（commit `5d77777`）**：隔离 SSC/AAC-ELD，避免 L2HC 专用 hook 误伤——`CodecPlugin` 加 `needs_start_handle_fix` 标志（默认 false，仅 L2HC=true），START 重试按标志门控；`note_l2hc_encoder_rate` 专供 L2HC 置 session_restart pending。开关 `kIsolateL2hcHooks`。方案 `docs/l2hc-isolation-plan.md`。
- **第二轮（commit `e2fe44c`）**：fullCycle 门控按设备地址收窄——`sCodecByAddress` Map 取代全局单例，槽空 last=0 不放行（堵串台后门）。开关 `kPerDeviceCodecGate`。方案 `docs/fullcycle-per-device-gate-plan.md`，分析见 `docs/a2-{fullcycle-impact-analysis,fullcycle-lighter-alternatives,dp-soft-reconnect}-analysis.md` 等 6 份。
- 分支 `fix` @ `e2fe44c`，**已推 `origin/fix`**（fork `LostMyMind/CodecInjectorL2HC`，SSH），工作区干净，**未合 main**。
- 设备上 APK = 这两轮的代码（md5 `8b98450c...`），已 reboot 生效、双设备验证通过。
- **实测耳机**：FreeClip 2 `C0:E5:79:96:5D:32`（L2HC `0x7f000000`）+ WH-1000XM6 `58:18:62:69:AC:B6`（LDAC `0x23000000`），两台 A2DP 可同时在线。

**2026-12-14 13:10 第三轮（本机未提交，代码改动见工作区）**：
- **删除 A2 + 缩 system scope**：删 `OutputRebuildProbe`/`SystemServerDexKit`/`onSystemServerStarting`，`scope.list` 删 `system`。理由：第一轮停强切后 codec 身份恒 L2HC→L2HC，A2 门控 `last==AAC` 零命中＝死代码；采样率 bug 已定位为实验自伤并回退（`kSessionRestartOn=true`，48↔96 三轮真机 PASS）。方案 `docs/framework-hook-removal-plan.md`，详见 `docs/respect-peer-codec-decision.md` §5.19。
- 当前开关：`kRespectPeerCodec=true`（第一轮）、`kSessionRestartOn=true`（已回退）、`kRateSwitchReconnectOn=false`（物理重连兜底关，采样率正常）。

**未决（详见 TODO.md）**：R1 华为 so 去留/加载路径（洁净室归独立项目 `G:/l2hc-android-cleanroom`）；~~R3 fullCycle 去留~~ **✅ 已删（13:10）**；SSC/AAC-ELD 真机回归待做；P2 消除首连采样率抖动；物理重连兜底 `kRateSwitchReconnectOn` 是否永久关待定。**合 main 硬门槛不变：洁净室 96k 稳定前不谈。**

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
| JDK | **21**：`G:/L2HC/work/tools/jdk-21.0.13.1+2`（12-14 实测可用，`bin/java` 存在）。⚠️ 旧记录里的 `jdk21/jdk-21.0.13.1+2` 是错的——`jdk21/` 是空壳、无 `bin/java`，12-14 踩过坑。AGP 要求 ≥21，只有 17 会触发 toolchain 自动下载 → GitHub 超时 |
| Gradle | **9.9.2**：`G:/L2HC/work/tools/gradle-9.9.2-extract/gradle-9.9.2/bin/gradle`；wrapper 不可用（缓存 dist hash 不符，会重新下载超时） |
| 代理 / 编译入口 | 端口**每次可能变**，绝不写死。两条路都实测可用（12-14）：<br>① `build-g.sh`：从 `$HTTP_PROXY` 动态解析端口、覆盖生成 `.cache/proxy-init-build-g.gradle`，缓存/JVM tmp 全落 G 盘；<br>② 直接 `gradle -I work/gradle-proxy.init.gradle`（12-14 两轮编译用的就是这条，脚本也动态取 `$HTTPS_PROXY`）。<br>两脚本均在位；旧 `.cache/proxy-init-current.gradle`（写死端口）作废勿用 |
| NDK/CMake | NDK `30.0.16138531`、CMake `4.1.2`、SDK platform 37（`G:/L2HC/work/tools/android-sdk`） |
| 设备 | `ed35afed` / 小米 17 Pro Max (2509FPN0BC) / Android 17 (API 37) / HyperOS 4。实测耳机：FreeClip 2 `C0:E5:79:96:5D:32`（L2HC `0x7f000000`）+ WH-1000XM6 `58:18:62:69:AC:B6`（LDAC `0x23000000`），可两台 A2DP 同时在线。**换设备后重核序列号、LSPosed 作用域（勾 `com.android.bluetooth` / `com.xiaomi.bluetooth` + `system`）、蓝牙地址** |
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

## 3. 当前工作区 / git 状态（2026-12-14 换设备前快照）

- 分支：`fix` @ `e2fe44c`，**已推 `origin/fix`**（追踪关系已建），**工作区干净**（无 tracked 改动、无未跟踪文件）。
- 最近两个 commit（12-14，PR review 应对）：
  - `5d77777` fix(core): 隔离 SSC/AAC-ELD，避免 L2HC 专用修复误伤上游 codec
  - `e2fe44c` fix(core): fullCycle 门控按设备地址收窄，缩小插拔机制影响面
- 其它分支：`main` @ `9e5acc3`（ahead origin/main 18，code head `d90aba1`，PR #2 open 且未合）；`clearroom` @ `7bc4b4c`；独立 cleanroom 仓库 `G:/l2hc-android-cleanroom` @ `547a7ba`。
- **本轮关键开关当前值**（都在代码里，默认即生效）：
  - `core/src/main/cpp/stack.cpp`：`kIsolateL2hcHooks = true`（SSC/AAC-ELD 隔离总开关，翻 false 回退）
  - `core/src/main/cpp/codec_plugin.h`：`needs_start_handle_fix` 字段默认 `false`，仅 `codec-l2hc/.../l2hc_codec.cpp` 的 `kPlugin` 显式 `true`
  - `core/src/main/java/.../OutputRebuildProbe.java`：`kPerDeviceCodecGate = true`（按地址门控）、`FORCE_FULL_CYCLE = true`（A2 修复本体）
  - `codec-l2hc/.../l2hc_interface.cpp`：L2HC 走 `note_l2hc_encoder_rate()`（置 session_restart pending），SSC/AAC-ELD 仍走 `note_encoder_rate()`（不置 pending）
- **设备上是本轮两 commit 的 APK**（md5 `8b98450c...`），已 reboot、`system_server` 加载新 dex、**L2HC 与双设备门控均实测通过**。
- 历史 B 实验开关（`kPairingFramesOn`/`kRejectPeerAacSetConfig`）已随实验作废，当前代码不含其激活态；握手帧相关机制见 §4 档案。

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
§26 交叉验证：耳机 GET_CAP 时**手机应答里已带完整 L2HC 能力块，但耳机仍选 AAC** → ~~瓶颈不在手机暴露能力，而在耳机侧"按档案选 SEP"的逻辑~~。

> ⚠️ **2026-12-14 修正（开关混杂变量）**：上面 §26 的"耳机侧按档案选 SEP"归因**降级为待复核**——该实验在**未记录华为 App L2HC 开关**的前提下做的（详见 `docs/earbud-l2hc-switch-rethink.md` §7.1）。今日单变量实验（开关开/关 × 入盒断 ×4）证明：耳机每次都抢跑 SET_CONFIG，但**抢跑带哪个 codec 由开关决定**——关开关 4/4 抢跑非 L2HC（本次 AAC）→ 坏路径；开开关 4/4 抢跑 L2HC → 首次即健康。所以"看到 L2HC 能力块却选 AAC"更可能是**开关状态**所致，而非按档案选 SEP。
> **仍成立的铁证**：本字节序列本身（抢跑 content=AAC、手机 678ms 后 L2HC reconfig）、§23 信令方向（ConfigRsp 早于 DiscoverReq）。措辞纠正：应写"抢跑**非 L2HC**"，AAC 只是本次三 codec 共存下的具体落点。

### 5.5 已证伪 / 排除的方向（别再试）
| 方向 | 结论 |
|---|---|
| Echo1 提前、G1b reset、关配对帧、F' settle | 全部无效——都在「加速切换」轴上，病根在首次配置协商 |
| 同步 barrier（§20） | `setCodecOtaConfig` 与 `ProcessSourceGetConfig` 同 BTA 线程 tid=32404，同步等待死锁；且 `bta_av_ci_setconfig` 不携带 codec content，只有接受/拒绝开关 |
| **B 实验：拒绝耳机 AAC SET_CONFIG** | hook 生效、耳机退回标准协商，但手机自己又选 AAC → 老坏路，失败（§32） |
| 「L2HC 掉出 selectable」前提 | 错误（§33）：L2HC 其实进了 selectable（显示为 `Unknown`），只是晚约 376ms；改可选集无收益 |
| hook `is_aidl_enabled`/`.bss` 逃生开关 | 会让耳机和扬声器都无声，已 git checkout 撤销 |
| framework_select=false 默认 | 落 AAC 时一直停在 AAC（真降级），即方案 3，永久屏蔽 |

**待复核（开关混杂变量，2026-12-14）**：以下早期结论在**未记录耳机 L2HC 开关**的前提下得出，不当现状、需重测——
- §26 "会话缓存=AAC 是驱动选择的直接原因"（原文自标"强推断、无字节证据"，可能就是开关状态的代理）；
- §27 "无清/写耳机缓存能力 → 死循环"（若状态实为开关则"不可写"结论要松绑：不是不可写，是手机侧够不着）；
- §22 "优先级没在首次生效" 的归因（"不在 selectable"未区分开关关 vs Echo1 迟到）。
见 `docs/earbud-l2hc-switch-rethink.md` §7.1。注意区分：**不**属此列的是 btsnoop 字节铁证（§25）与信令方向（§23），它们不依赖开关解释。

### 5.6 当前主攻方向（§34，已反汇编、未实施）
- **P3（推荐）**：hook `SelectSourceCodec` 强制选 L2HC。符号 `_ZN7BtaAvCo17SelectSourceCodecEP11BtaAvCoPeer`
  （旧 so `0x6728ac`，4116B），返回 codec config 指针（来自 `FindPeerSink(peer, codec_index=w2)` @ `0x67df18`）。
  内部 `UpdateAllSelectableSourceCodecs`@`0x671f74` 刷新 selectable，遍历 `peer->sinks@+0xbe8`，
  `SaveNewCodecConfig`@`0x67396c` 保存副作用。**无等待、规避死锁，是根因解**。
  坑：① `SaveNewCodecConfig`/`peer+0xba0` 副作用要保持一致；② L2HC vendor `0x4c37` 的 codec index 要运行时按 config 字节比对、不能硬编码。
- **P2（备选）**：拒绝后拦 AAC 重选 + 异步放行。与 P3 实为同一函数，只是「拒绝后窗口」触发；异步放行在 BTA 线程无法同步等（§20），延迟重选本质又撞 reconfig 坏路，门控更窄但风险高。
- 门控统一用运行时 `negotiated_recent()`/negAudioCap，普通 AAC 耳机放行不误伤。
- 实验顺序：**P3 单独 → P3+B → 最后 P2**，每次一个变量。方案 3 永久屏蔽。
- ⚠️ **2026-12-14 补充**：§5.4 的开关实验证明，首次 codec 由耳机抢跑 SET_CONFIG 携带的协议决定（开关开→抢跑 L2HC 健康；关→抢跑非 L2HC 坏路）。P3（强选 L2HC）若在此模型下评估，需明确它是作用于"耳机抢跑之前"还是"之后"——对抢跑 L2HC 的健康路径是空操作，对抢跑非 L2HC 才有用。此处 §34 的方案推理基于早期（开关未控）实验，落地前先按新模型复核触发窗口，别直接当已验证。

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

---

## 10. 2026-12-14 收尾状态（换设备接手从这里开始）

### 10.1 本轮做完并验证的
- **SSC/AAC-ELD 隔离**（commit `5d77777`）：`CodecPlugin.needs_start_handle_fix` 默认 false；START 重试只读该标志；`note_l2hc_encoder_rate` 专供 L2HC。真机 L2HC 48k/96k 有声、`session_restart` 正常、START 一次成功、无误触发。**SSC/AAC-ELD 本身真机回归仍待做**（需 Buds4 Pro/AirPods，判据：无 `start_retry`/`session_restart` 我方打点且有声）。
- **fullCycle 门控按地址收窄**（commit `e2fe44c`）：`sCodecByAddress` Map，`set_apm_state` 按地址写、`codec_fallback` 按触发设备地址读、槽空 last=0 不回退全局（堵串台后门，方案 §8）。**双设备实测**：FreeClip(L2HC 5D:32) + XM6(LDAC AC:B6) ACTIVE 来回切换，6 次 fallback 各读各槽、零串台、零 outfix 误触发。
- **新 dex 需整机 reboot 生效**：OutputRebuildProbe 经 `onSystemServerStarting` 开机注入 system_server，重启蓝牙进程不够。reboot 后核对 `pidof system_server` 变了 + `codec_fallback` 日志带 `last=/addr=` 字段。

### 10.2 本轮未能验证的（诚实记录）
- **bad path（首次落 AAC→L2HC）当前无法复现**：耳机侧缓存已稳定落 L2HC，栈日志 `bta_av_setconfig_rsp ... sep_idx=16`（=L2HC index）+ `ProcessSetConfig status:0` 证明首次就选 L2HC，没有 AAC→L2HC 跳变。项目**无清/写耳机侧缓存能力**（auto-connect-plan §27）。所以 `last==AAC` 分支（含 A2 fullCycle 本体）本轮没在真坏路径上跑到，只做了代码自检。
- **槽空 last=0 兜底路径**：双设备时序健康（AVAILABLE 写入在 fallback 之前），未复现"槽空读全局"那条；代码自检正确 + LDAC codec≠L2HC 本不触发 fullCycle，安全。

### 10.3 音量问题（用户 12-14 问，已定性，未改代码）
- LDAC(XM6) 音量从低（~36 档）被拉高到与 FC2 一致 = **HyperOS 原生 AVRCP 绝对音量**，与本模块无关（模块无任何 `setStreamVolume` 代码）。
- 机制：`unifyAbsoluteVolumeManagement:true` + `disablePrescaleAbsoluteVolume:true`，设备切 ACTIVE 时 `AvrcpVolumeManager.switchVolumeDevice` 把系统当前媒体音量推给新设备（日志 `index:95 from com.android.bluetooth`）。要低音量只能关绝对音量或每次手动调，属 ROM 行为不动。

### 10.4 换设备后接手 SOP
1. `adb devices -l` 核对序列号；LSPosed 作用域勾 `com.android.bluetooth`/`com.xiaomi.bluetooth` + `system`（A2 注入 system_server）。
2. 编译：`JAVA_HOME=G:/L2HC/work/tools/jdk-21.0.13.1+2 bash G:/CodecInjector/build-g.sh`（或 `gradle -I work/gradle-proxy.init.gradle`，二选一，代理端口动态取）。
3. 装机：`adb install -r`；**改了 Java（OutputRebuildProbe）必须整机 reboot**，只改 native 则重启蓝牙进程即可。
4. 抓模块日志：`adb logcat -d -v threadtime -s CodecInjector:W`；门控核对 `codec_fallback` 的 `codec=/last=/addr=`。
5. 判据只认：用户耳朵 + `dumpsys audio` 的 player `deviceIds`（非 `[3]`）+ `state:STARTED`；栈/HAL/Q6 日志单独不算成功。
6. 待办优先级见 `TODO.md`：P0 = R1(so 去留，待 maintainer 拍板) / R3(fullCycle 去留) / R2.3(其余 hook 过一遍)；P2 = 消除首连 48k→96k 抖动。SSC/AAC-ELD 真机回归是本轮隔离改动的验收缺口，优先补。
