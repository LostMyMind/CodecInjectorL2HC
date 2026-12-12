# TODO

接手后的待办清单。

- 优先级：**P0** = 阻塞核心功能验证；**P1** = 影响回归防护与可维护性；**P2** = 清理与历史遗留。
- 状态基准：2026-12-11 09:00 接手复核，分支 `fix` @ `20f89ac`。
- 20:25 更新：断连重连首次落 AAC 的主线修法定为 §35 P3（hook `FindPeerSink` 入口）；方案已落盘 `docs/auto-connect-race-fix-plan.md` §35，**代码未写、未装机**，等用户过目后进入实现。
- 20:27 更新：xref 实测发现 `FindPeerSink` 被 5 个函数共 8 处调用，全局 hook 会误伤（设置里选 codec / getconfig / setconfig）——门控收窄或改落点是**写代码前的前置条件**，见 §35.7。
- 20:43 更新：探测版已装机，真机实测 **L2HC index=29 / AAC=1**（入参带 1 字节前缀）、**hook 入口 LR=原始调用点可用**（偏移 1840/2480 与旧 so 精确吻合）→ P3 门控定方案 1（LR 收窄），见 §35.7d。剩待验证 1：坏路径（设置里取消连接→再点连接）下 P3 是否有窗口——蓝牙开关重连是健康路径，不算复现。
- 20:55 更新：坏路径已复现（用户确认扬声器出声），dumpsys 显示首次 AAC→L2HC 迟到 286ms，待验证 1 结案（§35.9.1）。**P3 门控实现方案落 §35.9.2 待过目**：改 w2=29 调原函数绕开 sink 偏移，LR 收窄防误伤。未写代码。
- 勾选框留空即未完成；做完把 `[ ]` 改成 `[x]` 并在括号里写验证方式。

---

## P0

- [ ] **闭环「耳机有声」—— 唯一还没验证的核心功能**
  - 已确认（09:00 设备实测）：FreeClip 2 `C0:E5:79:96:5D:32` 已连接且 `<- ACTIVE`；
    `Current Codec: L2HC`；`mCodecConfig` = L2HC / priority 1200000 / 48000 / 24bit / STEREO；
    模块日志 `l2hc_vendor_config a=48000 b=320`、`l2hc_encoder_init a=48000 b=480`、
    `l2hc_encoder_bitrate a=320 b=352`（掩码 0x0160）。
  - 缺口：当时 `dumpsys bluetooth_manager` 的 A2DP TxQueue 计数全为 0 → **没有媒体在流**，
    所以「无声」这次不构成任何证据。
  - 做法：放一段音乐 → 复看 A2DP TxQueue 应开始增长；拉一次 btsnoop
    （小米路径 `/data/misc/bluetooth/logs/btsnoop_hci_*.log`），用
    `tools/btsnoop/avdtp_caps.py` 核对 RTP PT=96、RTP ts 步进 480、L2CAP 包长 413。
  - 判据：耳朵里有声 + 蓝牙页徽标显示 L2HC + 码流与参考抓包逐字节一致。

- [ ] **修复 AAC→L2HC 切换后 AVDTP 流不再启动（根因已定位，方案已定型，代码未实施）**
  - **完整方案见 [`docs/codec-switch-fix-plan.md`](docs/codec-switch-fix-plan.md)** —— 根因、
        修复步骤、待确认前提（Q1..Q5）、验收判据、回归清单都在那份文档里。
  - **根因不在 L2HC**：切换后 `l2hc_vendor_config 48000/320`、`l2hc_encoder_init 48000/480`、
        `l2hc_encoder_bitrate 320/0x0160` 与直连 L2HC **逐项相同**，CIE 也是同一串字节。
        坏的是 **AVDTP 流的生命周期**：流停在 `Opened`，`AVDT_WriteReq` 再不被调用。
  - **ROM 与 AOSP 的分叉**（决定性）：
        AOSP `btif_av.cc`: `Reconfig done - calling startSession() to audio HAL`
        → `btif_a2dp_source_start_session()`
        本 ROM `btif_av.cc:2990`: `Reconfig done - Ignore calling startSession(), just update codec to audio HAL`
        ROM 跳过的正是 `StartRequest → bta_av_do_start → AVDT_StartReq` 这条开流链路的唯一来源；
        软件编码会话只收到一次 `updateAudioConfiguration`，音频 HAL 直接拒绝
        （`ReportAudioConfigChanged invalid non-a2dpConfig type`）。
  - 已排除：`end_session`+重建 HAL 会话（栈侧 transport 随之销毁）、
        只重建不结束（ROM `start_session()` 有 `session_ == provider` 短路）、
        强制 `start_session_internal()`（provider 收不到）。
  - **mode 4 补发 START 是有效的**（修正早先的误判）：`AVDT_StartReq` 返回 0
        （`avdtp_resumed a=9`），**对端确实回了** `bta_av_start_ok` →
        `BTA_AV_START_EVT(0x4) status=0` → `OnEnter: state=Started`；
        但紧接着 `BTIF_AV_SUSPEND_STREAM_REQ_EVT(0x1e)`（6 次）把流又挂起。
  - **修复方案（A+B 两条，缺一不可）**：
        A = 把 HAL 会话重建挪到 ROM `setup_codec` **之前**，让 PCM 配置走
            「缓存 → 新会话补发」而不是「就地更新活会话」（HAL 会拒 pcmConfig）；
        B = 恢复开流：优先调与 AOSP 同职责的 `btif_a2dp_source_start_session()`，
            兜底继续补发 `AVDT_StartReq` 但改注入时机 + 有限重试。
  - 调试开关已留在代码里：`adb shell setprop debug.codecinjector.restart 0..4`，
        0=结束+立即重建 1=结束+延迟重建 2=只延迟重建 3=强制 start_session_internal
        4=补发 AVDTP START。**定案后应删掉这个开关**（新方案定为 mode 5）。

---

## P1

- [ ] **修 `codec-l2hc/src/test/cpp/l2hc_codec_info_test.cpp` 的夹具（三处缺陷）**
  - 产品代码 `codec-l2hc/src/main/cpp/l2hc_codec_info.cpp` **不需要改**，已复核正确。
  - [ ] `kPeer` 由 12 字节换成真实 15 字节对端块
        `0c 00 ff 7d 02 00 00 37 4c 02 14 01 60 08 00`
        —— 补回码率高字节 `0x01`，并消除 `parse()` 读索引 12 的越界。
        字节来源：`G:/L2HC/work/recon/P50P-FULL-DOSSIER.md:892`（GET_CAP 空口行）
        与 `:1055`（SET_CONFIG 空口行）。
  - [ ] 反例改为破坏索引 **7、8**（对端形状 marker 在 2，codec id 在其 +5/+6），
        而不是现在的 5、6 —— 现在这处破坏是空操作，断言形同虚设。
  - [ ] 补一条断言：`make_config()` 宣告的掩码 == 对方通告的掩码
        （钉住「编码器档位必须落在宣告范围内」这条不变量，也就是 `20f89ac` 修的东西）。
  - [ ] 重跑全量 native 测试，确认 9 个全绿（当前只有这一个红）。
  - 判定依据（均为设备实测）：`12B fixture -> bitrate=0x6072`（期望 `0x0160`）；
        `14B real -> bitrate=0x0160 codec=0x4c37 bits=0x02 rate=0x14`；
        `other[5],[6]=0 -> is_l2hc=1`（期望 0）/ `other[7],[8]=0 -> is_l2hc=0`。
  - 影响面：`src/test/cpp/` 不进任何 CMake 目标、不进 APK —— **改它不影响运行时行为**。
        价值是给「耳机无声」那个 bug 补上唯一的离线回归护栏。
  - 附注：该夹具自写出即为错（已二分确认 `310e05e`/`bd1c77d` 上同样失败），
        `20f89ac` 只是把首个失败断言从第 30 行挪到第 48 行，没有引入回归。

- [ ] **清理遗留残留**
  - 设备 `/data/local/tmp/`：`oldtest`、`tt_310e05e`、`tt_bd1c77d`
    （早前二分用的测试二进制，logcat 里还留着它们的 SIGABRT 记录）。
  - 工作区 `.cache/temp/verify/`：同一批二分用的临时源码。

---

## P0 状态更新（2026-12-12 00:34）—— A2 主体打通，待最终耳朵闭环

- [x] 方向 A2（完整 unavailable→available cycle）实现并装机，
      坏路径有效样本（00:25:33 / 00:31:44）均见 `Ignore calling startSession()` → A2 cycle →
      `[bluetooth] createAudioPatch` → `state=STARTED 1track` → `deviceIds` 蓝牙。
- [x] 证伪"停播后续命"担忧：8.5 分钟停播后复播 patch 复用、一次就位，Suspend count 全 0。
- [x] 定论：手动切 codec ≠ 坏路径复现（无指纹）；坏路径必须含物理重连新建 session。
- [x] **最终闭环（12:44 完成）**：用户耳朵确认「正常」+ 坏路径指纹
      (`Ignore calling startSession()`) + A2 打点 (outfix unavailable/available_l2hc) +
      `deviceIds:[490]` 蓝牙 + `STARTED 1track` + PCM 帧在写，五者齐全。P0 核心 bug 判为已修复。
      见工作日志 12:44 条。
- [ ] 00:10 "1.3s 迁移竞争"判断已作废，相关"缩短窗口"方案暂缓，不要据此改代码。
- 详见 `docs/direction-a2-full-cycle-plan.md §7`。

---

## P2

- [ ] **栈侧 vendor codec 表没有 0x4C37 条目** → 每次连接都打
      `Unsupported codec vendor_id: 0x27d codec_id: 0x4c37`。
      **信息性打印，不影响功能**（11-08 起就存在，48 个日志文件命中；栈照样协商、
      照样发 CIE、照样跑编码器）。要消掉得改栈的 codec 注册表，与 L2HC 能否工作无关。
- [ ] **`com.l2hc.mbb`（老项目 LSPosed 模块）仍 enabled 且 scope 含蓝牙进程**，与新模块并存。
- [ ] **`echo_lcb_missing` 持续刷**（~5s 一行）：`desc_tick` 重试时 `find_lcb_by_bd`
      拿不到 LCB。msgid 35 已发出，功能不受影响，但仍是噪声。
- [ ] **`core/src/main/cpp/stack.cpp` 的硬编码**：栈库路径写死
      `/apex/com.android.bt/lib64/libbluetooth_jni.so`，以及 `+0x1fe` 结构体偏移。
      原作者既有代码，不在本次移植范围内；若将来要支持 Android 16，需单独处理。
- [ ] **本机没有 host `clang++`**，`scripts/host-tests.sh` 跑不了。
      两条路：装 host clang；或把脚本适配 NDK 交叉编译
      （`aarch64-linux-android21-clang++`，需 `-static-libstdc++ -static-libgcc`，
      否则 Bionic 报 "TLS segment is underaligned"），再 push 到设备运行。

---

## 环境备忘（接手时踩过的坑）

| 项 | 值 |
|---|---|
| 分支 / HEAD | `fix` @ `20f89ac`（`main..fix` = 27 文件 / +1917 / −195） |
| JDK | **21**：`G:/L2HC/work/tools/jdk-21.0.13.1+2`（AGP 9.5.2 要求 ≥21，17 会失败） |
| Gradle | **9.9.2**：`G:/L2HC/work/tools/gradle-9.9.2-extract/gradle-9.9.2/bin/gradle` |
| | wrapper 不能用：缓存 dist hash 对不上，会尝试重新下载并 `SocketTimeoutException` |
| 代理 | `gradle -I G:/CodecInjector/work/gradle-proxy.init.gradle <task>`；该脚本从 `$HTTP_PROXY` 动态取端口，不要写死 |
| NDK / CMake | NDK `30.0.16138531`、CMake `4.1.2`、SDK platform 37（`G:/L2HC/work/tools/android-sdk`） |
| 设备 | `ed35afed` / 小米 17 Pro Max (2509FPN0BC) / Android 17 (API 37) |
| Git Bash 坑 | `adb push`/`adb shell` 绝对路径要 `export MSYS_NO_PATHCONV=1` + `cygpath -w`；远端路径用 `//data/local/tmp/xxx` |
| 抓包解析 | BR/EDR 的 L2CAP 是面向连接模式，CID 动态、**没有 PSM**，信令负载直接以 AVDTP 头开始；按 PSM 过滤会一条都找不到 |
| 已装模块 | 仅 `io.github.wxxsfxyzm.codecinjector`；旧 KSU 模块已停用（`persist.l2hc.module_off=1`） |
