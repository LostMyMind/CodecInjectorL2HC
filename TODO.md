# TODO

> 状态基准：**2026-12-14 09:53**，分支 `fix` @ `e2fe44c`（已推 `origin/fix`），工作区干净。
> ⚠️ R2.1/R2.2 已由 commit `5d77777` 实现、R3 门控收窄已由 `e2fe44c` 实现（下方 foo 项保留原始需求描述作档案，
> 已完成项见各条 `[x]` 标注）；实时状态以 `docs/HANDOVER.md` §10 为准。
> 本清单按 **PR #2 review 意见**整体重写（见 [PR-REVIEW-20261214](#pr-review-原文与核对)）；
> 12-11/12-12 的旧待办（P3 `FindPeerSink`、A2 修复过程等）已随实验结束作废，历史留在
> `docs/HANDOVER.md`、`docs/INVESTIGATION-SUMMARY-20261212.md` 与 git log，不再在此追踪。
>
> 优先级：**P0** = PR 合入阻塞项（reviewer 明确不放行）；**P1** = 合入前应补的护栏；**P2** = 后续清理。
> 勾选框留空即未完成；做完把 `[ ]` 改成 `[x]` 并在括号里写验证方式。

## 不可违反的项目约定

- **方案 3（接受 AAC 降级 / 一直 AAC）永久屏蔽**，不作为候选方案讨论或实施。
- **先落盘、不自顾动手**：改代码/装机前把方案写进文档给用户过目。
- **不要白名单**：门控只用运行时协商状态，不写死设备地址/型号。
- **单变量实验 + 可回滚开关**：每次只加一个改动，带编译期 `constexpr bool` 开关。
- **合 main 硬门槛**：洁净室 96k 未稳定前不合 main。稳定判据 = 真机耳朵 48k/96k 三档无杂音不回归
  + 蓝牙 `deviceIds` + `state=STARTED`；仅离线差分或反汇编不算。
- 验证只认：用户耳朵 + `dumpsys audio` 的 player `deviceIds`（非 `[3]`）；栈/HAL/Q6 日志单独不算。

---

## P0 — PR 合入阻塞项（reviewer 三条意见）

### R1. 编码器 so 的来源与加载路径

**reviewer**：华为的 `libl2hcV2.so` 不能进仓库，需要洁净室版实现；另外从 `/data/local/tmp` 这类目录加载
so 也不安全，而且现在会从多个公共目录甚至其他模块的目录去找 so。最好改成从用户自己放的固定位置加载，
找不到就跳过 L2HC。

- [ ] **R1.1 华为 so 是否进仓库 —— 待 maintainer 决策**
  - 现状：`app/src/main/jniLibs/arm64-v8a/libl2hcV2.so`（专有二进制，216632 B）打包在 APK 里；
    上游 GPLv3 + 1.0.5 发布说明已声明"不再包含专有二进制"。reviewer 明确要求移除。
  - **洁净室实现已划归独立项目** `l2hc-android-cleanroom`（`G:/l2hc-android-cleanroom`，MIT），
    48k 三档真机通过、96k 仍杂音 —— **不在本 PR / 本 TODO 跟踪**（用户 12-14 决定）。
  - ⚠️ **仍需拍板**：本 PR 是否继续打包华为 so？①保留 → 需 maintainer 接受授权例外；
    ②移除 → L2HC 默认不可用，等独立项目产出洁净室 so。**不自顾动手。**
  - 决策后验收：若选②，`git ls-files | grep libl2hcV2` 为空且 APK 无专有 so。

- [ ] **R1.2 so 加载路径收窄到单一固定位置**
  - 现状：`codec-l2hc/src/main/cpp/l2hc_vendor.cpp:30-36` `kFallbackPaths[]` 依次探
    `/system/lib64`、`/data/misc/bluetooth`、`/data/adb/modules/l2hc17/...`、
    `/data/adb/modules/l2hc/...`、`/data/local/tmp/`；再加 `:40-52` `sibling_path()`
    从模块自身 native-lib 目录找。= reviewer 说的"多个公共目录 + 其他模块目录"。
  - 做法：删掉 `kFallbackPaths` 全部条目与 `sibling_path()`；只留一个用户放置的固定路径
    （建议 `/data/adb/codecinjector/l2hc/libl2hcV2.so`，允许外部覆盖，不写死设备），
    一处 `dlopen`。单变量改动，加 `constexpr bool kFixedSoPathOnly = true;` 回退。
  - 验收：`grep -E 'data/local/tmp|data/adb/modules|/system/lib64' l2hc_vendor.cpp` 无命中；
    `adb logcat -s CodecInjector | grep l2hc_vendor_dlopen` 只出现一条路径尝试。

- [ ] **R1.3 找不到 so 时跳过 L2HC，且不影响其它 codec**
  - 现状：`vendor_open()`（`l2hc_vendor.cpp:101-112`）失败只打 `l2hc_vendor_unavailable`；
    plugin 仍注册，`supports/index` 仍答 true → 选中后无声/扬声器。
  - 做法：so 缺失时让 L2HC plugin 不进入注册集（或 `supports()` 返回 false），
    **优雅降级为"列表里没有 L2HC"**，不是"有 L2HC 但没声"。复用运行时状态，不写白名单。
  - 验收：移走 so → 设置里 L2HC 不可选、无 `l2hc_vendor_*` 报错、SSC/AAC-ELD 照常有声、
    无 player 落到 `[3]` speaker；放回 so → 重启作用域后 L2HC 恢复。

### R2. 公共代码不得影响 SSC 和 AAC-ELD

**reviewer**：`l2hc_encoder_active` 对所有 plugin 都会是 true，所以 START 失败后按固定偏移
（`0x1fe`/`0x8e4`）的重试，SSC 和 AAC-ELD 也会触发；session restart 也一样。
至少公共代码这块得保证不影响现有的 codec。

- [x] **R2.1 修 `l2hc_encoder_active` 的语义（根因）** — 已实现，commit `5d77777`（2026-12-14）；做法改为 `CodecPlugin.needs_start_handle_fix` 标志（比原计划的 plugin 身份判断更干净，core 不硬编码 codec）；L2HC 48k/96k 有声不回归已验证，SSC/AAC-ELD 真机回归待补
  - 现状：`stack.cpp:64` 全局 bool（12-07 `799ffa4` 引入）；`route_generic_encoder()`
    `:193-200` 里 `__atomic_store_n(&l2hc_encoder_active, plugin != nullptr, ...)`。
    `codec_for_info()`（`codec_registry.cpp:32-38`）遍历**所有注册 plugin** 做 `matches()`；
    `app/src/main/cpp/codecs.cpp:9-13` 从 baseline 就注册 SSC+AAC-ELD+L2HC 三个 →
    SSC/AAC-ELD 命中时这个标志**同样为 true**，reviewer 判断属实（并非只在 upstream 才成立）。
  - 但为何一直没暴露：`route_start_req()` `:210-246` 的重试只在原 START 返回非 0 时进入，
    SSC/AAC-ELD 是原生 codec、SCB 句柄正常，START 通常成功 → 不进重试分支。
    是"没有触发条件 + 没专门回归"，不是"门控正确"。门控本身仍是错的。
  - 做法：标志改名/改语义为"当前是否为 L2HC"，只在该 plugin 确为 L2HC 时置 true
    （按 plugin 身份或 codec index 判定，**不是** `plugin != nullptr`）。
    `route_start_req()` `:210-246` 的门控随之收紧。加 `constexpr bool kStartRetryL2hcOnly = true;`。
  - 验收：SSC/AAC-ELD 真机播放时 logcat 无 `start_retry` / `handle_writeback`；
    L2HC START 失败时仍命中重试、`deviceIds` 蓝牙、`STARTED`。

- [x] **R2.2 修 session restart 的误触发门控** — 已实现，commit `5d77777`；做法为新增 `note_l2hc_encoder_rate()` 专供 L2HC 置 pending（比参数化 `pending_codec` 更少改动），SSC/AAC-ELD 仍调 `note_encoder_rate()` 但不置 pending；L2HC session_restart 实测正常，SSC/AAC-ELD 回归待补
  - 现状：`observe_setup_codec()` `stack.cpp:125-142` 用
    `new_registered_codec = encoder_rate_pending` 把关，注释声称"只有我们的 codec 才会让
    encoder init 先于 setup_codec"。但 `note_encoder_rate()` 有**三个**调用点：
    `codec-l2hc/.../l2hc_interface.cpp:303`、`codec-ssc/.../ssc_codec.cpp:77`、
    `codec-aeld/.../aeld_codec.cpp:88`（前两处是 11-30 baseline 就有，L2HC 那处 12-07 才加）
    → SSC/AAC-ELD 切采样率/建链同样置 pending，会误触发 `endSession → startSession`
    与 `Ignore calling startSession()` 兜底逻辑。这条比 R2.1 更实在（无需 START 失败即触发）。
  - 做法：pending 带上 codec 身份（参数化 `note_encoder_rate(rate, plugin/index)` 或在
    `encoder_rate_pending` 旁加 `pending_codec`），session restart 仅对 L2HC 生效；
    保持 `:141` 的 `kSessionRestartOn` 开关与 `:135-139` 原意图一致。
  - 验收：SSC UHQ 48↔96、AAC-ELD 48k 切换时 logcat 无 `session_restart`、
    无 `startSession A2DP_SOFTWARE_ENCODING_DATAPATH` 的我们侧打点；音频不中断、不回到扬声器。
    L2HC 48↔96 仍按 `docs/codec-switch-fix-plan.md` 命中且有声。

- [ ] **R2.3 其余公共 hook 逐条过一遍"非 L2HC 短路"**
  - 范围：`vendor_dispatch.cpp`、`stack.cpp:364-433` 的 `route_codec_info` /
    `route_set_codec_config`、`:255-264` `observe_init`、`:368` `route_codec_info` 的
    `codec_for_index` 分支。逐条确认非本模块 codec 走 original、不打点、不改写 config。
  - 验收：SSC/AAC-ELD 在设置里选 codec、切码率、物理重连三类路径各 1 次，
    `codec_for_info` 命中日志与 `set_config_result` 不出现 SSC/AAC-ELD 的 index。

### R3. system_server 里拔插 A2DP 设备那段（A2 full cycle）

**reviewer**：system_server 里拔插 A2DP 设备那段，我也不太敢合。

- [x] **✅ 已删除（2026-12-14 用户拍板）**：第一轮 `kRespectPeerCodec=true` 停强切后 codec 身份不再发生 AAC→L2HC 切换，A2 门控（`codec==L2HC && last==AAC`）零命中＝死代码；采样率也已证实只靠蓝牙进程 native `session_restart`（§5.19）。已从代码移除 `OutputRebuildProbe`/`SystemServerDexKit`/`onSystemServerStarting`，`scope.list` 删 `system`。方案 `docs/framework-hook-removal-plan.md`。**以下为决策前的历史档案，保留备查。**
- [~] **R3.1 先定去留，不默认合** — 去留仍未决（待 maintainer）；但"按地址收窄影响面"已由 commit `e2fe44c` 实现（kPerDeviceCodecGate + sCodecByAddress + 槽空 last=0），双设备实测零串台零误触发。**未替换插拔机制本身，只是缩小其影响面**——穷举更轻替代（config-change -38 / 软重启 / 软重连无效）均失败，见 `docs/a2-fullcycle-lighter-alternatives.md` 等。
  - **它属于 A2 修复（断连重连首次 AAC→L2HC 扬声器无声），不是采样率切换本身。**
    采样率切换走的是另一条：`L2hcFeature.registerRateSwitchReconnect()`（`:141`）→
    `setCodecConfigPreference` reconfig 优先、poll 帧停滞才物理重连；只在物理重连后
    首次协商落 AAC→L2HC 时**借道**本段。触发点在 `OutputRebuildProbe:212-215`
    （`codec == L2HC && sLastA2dpCodec == AAC`），与采样率无关。
  - 现状：`core/src/main/java/.../core/OutputRebuildProbe.java` 的 A2 full cycle
    （`FORCE_FULL_CYCLE = true`，`OUTPUT_REBUILD_PROBE = true`）：在
    `BtHelper.getCodecWithFallback` 命中 AAC→L2HC 时反射调
    `makeA2dpDeviceUnavailableNow(address, AAC, false)` +
    `makeA2dpDeviceAvailable(btInfo, L2HC, "codecinjector_a2")`，作用于 system_server，
    涉及 services.jar 私有方法 + framework.jar APM 闸门（DexKit 匹配 + 精确签名兜底）。
    `docs/HANDOVER.md` §8.5 记它是当前唯一有效修复，但它同时是 reviewer 最不放心的一段。
  - 三条路落盘给用户/maintainer 选，**不自顾动手**：
    ① 默认关（`FORCE_FULL_CYCLE=false`）+ 独立实验开关，只在明确打开时启用；
    ② 拆成单独 PR，主 PR 只合编码器/公共代码隔离；
    ③ 补"对现有 codec 无影响"的证据后再谈合入（需 SSC/AAC-ELD 冷启 + 物理重连 + 切码率全绿）。
  - 验收（若最终合入）：坏路径指纹 `Ignore calling startSession()` 下
    `unavailable/available_l2hc` + `createAudioPatch` + 蓝牙 `deviceIds` + `STARTED 1track`
    五者齐全；同时 SSC/AAC-ELD 三条路径不触发 fullCycle。

---

## P1 — 合入前应补的护栏

- [ ] **修 `codec-l2hc/src/test/cpp/l2hc_codec_info_test.cpp` 的夹具**（唯一一个红的 native 测试）
  - `kPeer` 由 12B 换真实 15B `0c 00 ff 7d 02 00 00 37 4c 02 14 01 60 08 00`；
    反例改破坏索引 7/8（现为 5/6，是空操作）；补"宣告掩码 == 公告掩码"断言；重跑 9 个全绿。
  - 依据与影响面见旧 TODO 原文（git show `HEAD~:TODO.md`）——测试文件不进 APK，改它不影响运行时。
- [ ] **CI/脚本加一道静态检查**：`git ls-files` 不得含 `*.so`（专有二进制防线），
    且 `l2hc_vendor.cpp` 不得出现公共/他人模块 so 路径（R1.2 防线）。

## P2 — 后续清理（不阻塞合入）

- [ ] **消除首连采样率抖动：48k 先建链再纠偏到 96k**（2026-12-14 真机观察）
  - 现象：冷连/重连时栈 `request=0`、按 ROM 默认落 48k，持久化偏好却是 96k →
    观察器 `L2hcFeature.java:668` 的 `correct_hz` 把 48k 纠回 96k，中间约 1 秒窗口
    （`postDelayed 1000ms` + reconfig）。09:01 用户主动切换时无此问题（`request` 与偏好一致）。
  - 代码根因：`L2hcFeature.java:621-623` 注释已记录——栈重连时把 selectable 的 48|96 掩码
    写回 kUser，native `requested_rate_for()` 无显式请求时回落默认 48k。
  - 做法（待落独立方案、单变量 + 开关）：让 `requested_rate_for()`（l2hc_codec_state.cpp:139）
    在 `request=0` 时直接用 `preferred_rate()` 作为 want_hz，首连即按持久化偏好建链，
    省掉纠偏。需确认不破坏"无偏好时用耳机声明最高档"的原语义（`:615` 注释）。
  - 验收：冷连日志**无** `correct_hz`，首次 `l2hc_encoder_init` 即为持久化的 96k，耳朵有声、
    `deviceIds` 蓝牙；无偏好（首次安装）时仍按耳机最高档。
  - ⚠️ 独立优化，与 R2 隔离改动无关，不要混进 PR 的隔离提交。

- [ ] 栈侧 vendor codec 表无 `0x4C37` 条目 → `Unsupported codec vendor_id: 0x27d` 刷屏；
      信息性打印、不影响功能，要消得改栈注册表。
- [ ] `echo_lcb_missing` 每 ~5s 一行噪声（`find_lcb_by_bd` 拿不到 LCB），功能不受影响。
- [ ] `stack.cpp` 硬编码 `/apex/com.android.bt/lib64/libbluetooth_jni.so` 与 `+0x1fe`/`+0x8e4`
      偏移（R2 收紧后仍存在），Android 16 支持需单独处理。
- [ ] 本机无 host `clang++`，`scripts/host-tests.sh` 跑不了（装 clang 或适配 NDK 交叉编译）。

---

## PR review 原文与核对

> 以下为用户转述的 PR #2 reviewer 意见，逐条附本次代码核对结果（2026-12-14，分支 `fix` @ `9b49bdd`）。

1. 「华为的 `libl2hcV2.so` 不能进仓库。需要洁净室版实现。另外从 `/data/local/tmp` 这类目录加载 so
   也不太安全，而且现在会从多个公共目录甚至其他模块的目录去找 so。最好改成从用户自己放的固定位置加载，
   找不到就跳过 L2HC。」
   - ✅ 属实：`l2hc_vendor.cpp:30-36` 五个 fallback 路径含 `/data/local/tmp` 与两个
     `/data/adb/modules/<他人模块>/...`；`:40-52` 再从模块 so 同目录找；华为 so 打包在仓库。

2. 「改动波及到了 SSC 和 AAC-ELD。`l2hc_encoder_active` 对所有 plugin 都会是 true，所以 START 失败后
   那段按固定偏移（`0x1fe`/`0x8e4`）的重试，SSC 和 AAC-ELD 也会触发；session restart 也一样。
   至少公共代码这块得保证不影响现有的 codec。」
   - ✅ 属实（两处）：`codecs.cpp:9-13` 注册 SSC+AAC-ELD+L2HC 三 plugin，`codec_for_info` 遍历全部
     → `stack.cpp:195` 对 SSC/AAC-ELD 也置 true，`:210-246` 的 `0x1fe` 重试门控失效
     （但需 START 失败才进重试，故一直没暴露）；`note_encoder_rate` 三个调用点使
     `encoder_rate_pending` 对 SSC/AAC-ELD 也置位 → `:141` session restart 会误触发。
   - ⚠️ **更正 12-14 早间的错误说法**：此前写"fix 只有 L2HC 单 plugin、只在 upstream 暴露"是错的。
     三 plugin 从 baseline 就在，就在 fix 上可直接测；缺的是对 SSC/AAC-ELD 的专门回归。

3. 「system_server 里拔插 A2DP 设备那段，我也不太敢合。」
   - ✅ 对应 `OutputRebuildProbe.java` 的 A2 full cycle（反射改 AudioDeviceInventory +
     APM）。不做技术辩解，按 R3.1 三条路交给用户/maintainer 决策。
