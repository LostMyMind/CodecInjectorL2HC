# 决策文档：尊重耳机抢跑结果，移除自动 AAC→L2HC 修正（待过目，不改代码）

> 2026-12-14 落盘，分支 `fix` @ `e2fe44c`。**本稿只做问题重定义 + 方案设计，不改任何产品代码。**
> 约定：单变量 + 编译期开关可一键回退；先落盘过目；门控只认运行时状态、不写白名单。
> 依赖证据：`docs/earbud-l2hc-switch-rethink.md`（开关对照实验 §2/§7 + 混杂变量 §7.1）、
> `docs/l2hc-priority-and-autoselect-analysis.md`（priority 三条路都不通）。

## 0. 一句话结论

今天的开关对照实验把项目的**核心前提翻了**：抢跑 AAC/L2HC 不是"不可控的外部 bug"，
而是**用户通过耳机 App 的 L2HC 开关主动选择的结果**。因此：
- 耳机抢跑 AAC = 用户要 AAC（预期）；抢跑 L2HC = 用户要 L2HC（预期）；
- **我们的 autoSelect 强切（AAC→L2HC）和 A2 fullCycle 反而是违背用户意图的"多余修正"**；
- 正解 = **尊重耳机抢跑结果，移除自动 AAC→L2HC 修正**，A2 随之失去存在理由。

## 1. 问题重定义：从"对抗 bug"到"尊重用户意图"

| | 旧前提（11 月~12-13） | 新前提（12-14 实验坐实） |
|---|---|---|
| 抢跑 AAC 是什么 | 不可控的外部 bug，要对抗 | 用户关了 L2HC 开关，**明确要 AAC** |
| 抢跑 L2HC 是什么 | 侥幸的健康路径 | 用户开了 L2HC 开关，**明确要 L2HC** |
| autoSelect 强切 | 安全兜底（修 bug） | **违背用户意图**（用户要 AAC 却切 L2HC） |
| A2 fullCycle | 必需的闭环修复 | **修一个我们自己制造的问题**，应移除 |
| 产品定义 | 无论如何都要 L2HC | 用户要什么就给什么：关开关=AAC，开开关=L2HC |

**这不是方案 3**。方案 3 是"无条件、强制一直 AAC，哪怕用户开了 L2HC 开关"。
本方案是"尊重用户当前选择"——开开关时 L2HC 照常工作（4/4 健康），只有用户主动关开关才停 AAC。
两者的本质区别是**决定权在用户，不在代码写死**。

## 2. 实验证据（本方案的地基）

开关对照（`exp_switch_off_20261214.log`，单变量，均入盒自然断 ×4）：

| 组 | 抢跑 codec | 我们的行为 | 结果 |
|---|---|---|---|
| 关 L2HC 开关 | 非 L2HC（本次 AAC） | autoSelect conn+500 强切 L2HC → reconfig | 4/4 坏路径（IGNORE + A2） |
| 开 L2HC 开关 | L2HC | cur=true → autoSelect 短路，不动作 | 4/4 健康（首次即 L2HC） |

关键铁证：
- `AVDT_ConfigRsp` 早于 `AVDT_DiscoverReq` 1ms，label 是耳机侧 → 耳机抢跑 SET_CONFIG（8/8）；
- 抢跑带的 codec 由开关决定：关→AAC、开→L2HC（0x4c37）；
- 关组不修正就会停在 AAC——这是用户关开关的**预期结果**，不是 bug。

### 2.1 反编译铁证：framework 尊重协商结果，不按 priority 重选（2026-12-14 11:36）

`G:/L2HC/work/.jadx_single/BtHelper.java` 反编译（真机 services.jar）：

```java
// BtHelper.getCodec(device, profile=2)  行 731/738-739
BluetoothCodecConfig btCodecConfig = btCodecStatus.getCodecConfig();   // 当前协商结果
if (BtHelperStub.getInstance().checkEncoderFormat(btCodecConfig)) {
    return new Pair<>(btCodecConfig.getEncoderFormat(), changed2);      // 直接返回其 format
}
// getCodecWithFallback 只在 first==0 时回退 SBC，无"按 priority 选最优"分支
```

**结论**：A2 触发点 `getCodecWithFallback` 读的是 **`getCodecConfig()`（耳机抢跑 SET_CONFIG 锁定的当前 codec）**，不是 selectable 里按 priority 排序的最高者。framework 这一层**根本不读 priority**——它天然尊重耳机协商结果。

**这终结了"优先级两难"**：
- 不存在"L2HC priority 高 → framework 自动把 AAC 切成 L2HC"：framework 不按 priority 选；
- 让系统尊重耳机的唯一必要动作 = **停掉我们自己的 autoSelect 强切**（它主动 `setCodecConfigPreference` 把 `getCodecConfig()` 改写成了 L2HC）。停掉后 `getCodecConfig()` 恒等于耳机抢跑结果；
- 因此**不动 priority**：`1200000` 保留，它的作用是让 L2HC 出现在 selectable、手机主导 select 时能被选中——这是"开开关抢跑 L2HC"成立的前提，与 framework 读协商结果这条路互不干扰。

**关于"写 HIGHEST 退化 AAC"的证据强度修正（2026-12-14 11:38 核查）**：
此前把"`priority=1000000` → offload → 退化 AAC"当铁证、据此判定"priority 不能碰"。核查原始出处后发现它是**推断而非实验铁证**：
- 唯一依据是代码注释（`CodecInfo.java:11-16`、`BluetoothHost.java:202-205`）+ `fix-vs-main-review-20261212.md:385` 的事后审查推断；
- 该审查文档 §B1 **自己标注"判断依据不足，不敢擅动"**；
- `20f89ac` 提交说明全文只讲码流对齐（48k/320kbps/400B），**未提 priority/offload**；
- 因此"20f89ac 改 priority 后无声修好 → priority 修了无声"是"改 A、B 也好了"的归因，而那个"无声"现已知主因是**抢跑/reconfig**（今日实验证实），很可能与 priority 无关，且同样是在**未控 L2HC 开关**下得出结论 → 与 §7.1 混杂变量同类。

**结论修正**：priority=1200000 仍是当前值、本方案默认**不动**（避免引入新变量）；但"调回 1000000 必退化 AAC"不再是阻止验证的红线，只是**待验证风险**。若用户要做 priority 单变量实验，需独立一轮、单独验证，不与停强切混做。

**1000000 的溯源（2026-12-14 11:48 git blame 坐实）**：
- `1000000` = Android 官方常量 `BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST`，AOSP 标准最高档，非本项目拍数。标准 codec（SBC 1001/AAC 2001/LDAC 6001/aptX 4001）都远低于它。
- **"L2HC 必须用 1200000、写 1000000 退化 AAC"这个断言是 `20f89ac`（12-11 02:04, L2HC Maintainer）引入的**：git blame 显示 `CodecInfo.priority` 字段、`codecConfig()` 的 `max(HIGHEST, 槽位值)`、以及那段 offload 退化注释，全是 `20f89ac` 同一提交所加。
- **不是老项目/upstream main 的结论**：`20f89ac` 之前的基线（`93250e6`）里 `codecConfig()` 恰恰是**写死 `CODEC_PRIORITY_HIGHEST`(1000000)**，且 `CodecInfo` 无 priority 字段——即老项目一直用 1000000 正常工作。老写法见 `git show 20f89ac^:.../BluetoothHost.java` 的 `.setCodecPriority(CODEC_PRIORITY_HIGHEST)`。
- `20f89ac` 提交说明全文只讲码流对齐（48k/320kbps/400B），未提 priority/offload → "退化 AAC"是该提交事后写进注释的解释，无独立实验支撑；且当时同样未控 L2HC 开关、无声主因现已知是抢跑/reconfig。
- **净结论**：用户所谓"调回正常的" = 回到 Android 标准值 1000000 = **老项目（upstream main）一直用的值**。它并非已证伪的退化路径，只是被 `20f89ac` 的一句注释挡住了。第二轮如需验证 priority，就是验证"回到老项目的 1000000 到底会不会退化"——这是合理且有价值的单变量实验。

## 3. 方案设计（单变量 + 可回退）

### 3.1 改动范围
**只改一处**：`codec-l2hc/.../L2hcFeature.java` 的 `registerAutoSelect()` 中，
`Selector.trySelect()` 里 `if (!cur)` 分支的强切动作（第 370-386 行的
`setCodecConfigPreference` / `selectCodec` 调用）。

**关掉的是**：当 `cur=false`（当前不是 L2HC）时主动把 L2HC 切为 current 的动作。
**保留的是**：首次采样的默认 rate 逻辑（351-361）、`cur=true` 时的既有短路、
以及 `registerQuality`/rate 纠偏对已是 L2HC 会话的采样率管理。

### 3.2 编译期开关
新增 `constexpr boolean kRespectPeerCodec`（Java 侧用 `static final boolean`）：
- 默认 `false` = 保持现状（autoSelect 强切 + A2 都在），一键回退基线；
- 翻 `true` = 只停 370-386 的强切，尊重耳机抢跑结果。

### 3.3 连带清理（第二阶段，验证通过后）
若 `kRespectPeerCodec=true` 经真机验证成立，A2 fullCycle 失去输入源：
- `OutputRebuildProbe` 的 `FORCE_FULL_CYCLE` 不再被触发（门控 `last==AAC && codec==L2HC` 的
  `codec==L2HC` 输入来自强切后的 fallback，强切没了就没有这个跃迁）；
- 可在第二个独立提交里把 A2 整块降级/移除——**不和本改动混在一起**（单变量约定）。

## 4. 验证 protocol

**前提**：设备已装机 `kRespectPeerCodec=true` 的版本；关开关能稳定复现抢跑 AAC（已具备）。

1. **关开关组**：关 L2HC 开关 → 入盒断重连 ×4。
   - 预期：`codec_fallback` 停在 AAC、`Ignore calling startSession` 0 次、A2 OUT 0 次、
     player `deviceIds` 非 [3]、有 AAC 声音。判据=耳朵 + deviceIds + STARTED。
   - 若出现强切残留或 reconfig → 方案失败，回退开关。
2. **开开关组**：开 L2HC 开关 → 入盒断重连 ×4。
   - 预期：抢跑 L2HC、`cur=true` 短路、无 IGNORE/OUT、`deviceIds` 蓝牙、有 L2HC 声音。
   - 这组验证"不误伤 L2HC"（应与现状 4/4 健康一致）。
3. **采样率回归**：开开关下切 48k/96k，确认 rate 纠偏仍工作（不受停强切影响）。

## 5. 风险与诚实边界

- **产品定义是前提**：本方案成立当且仅当"关开关要 AAC"是可接受的产品行为。若 maintainer/用户
  坚持"无论开关如何必须 L2HC"，则本方案=方案 3，永久屏蔽。**这一点必须先确认再动手。**
- **SSC/AAC-ELD 不受影响**：本改动只碰 L2HC 的 autoSelect，SSC/AELD 走各自路径
  （`needs_start_handle_fix=false` 已隔离）。
- **无法在真机证明"停得干净"前的离线推断**：关开关停 AAC 是预期降级，需用上面 protocol 真机确认
  没有残留 reconfig/无声。
- **A2 移除是第二个独立变量**：不与停强切同时做，避免无法归因。

## 5.5 移除 A2 能否彻底拆掉 system scope（2026-12-14 11:50 代码核查）

**结论：能。** A2 的 `OutputRebuildProbe` 是当前**唯一**注入 system_server 的 hook，移除它后 system scope 可完全删除，模块退化为只需蓝牙进程作用域。

**证据（全库核查 system_server hook）**：
- `CodecInjectorModule.onSystemServerStarting()` → `runtime.onSystemServerStarting()` → **只调 `OutputRebuildProbe.install()`**（`PortRuntime.java:70-73`）。这是唯一的 system_server 侧安装点。
- `onPackageReady` 里对 `system`/`system_server` 分支是 **no-op**（只打 defensive log，`PortRuntime.java:78-82`）——没有别的 hook。
- 其余全部 hook 都在**蓝牙进程**（`startBluetooth`：`CodecTypes`/`BluetoothHost`/各 CodecFeature、`PoseLink`、`SystemServerDexKit` 也只从 onSystemServerStarting 用）和**设置进程**（`SettingsCodecBridge` + `feature.onSettings`）——都不需要 system scope。
- `HANDOVER.md` 明确写："作用域勾 `com.android.bluetooth`/`com.xiaomi.bluetooth` + `system`（A2 注入 system_server）" —— `system` 这一项**只为 A2 存在**。

**A2 移除的连带清理清单**（一个独立提交内做）：
1. `CodecInjectorModule` 删 `onSystemServerStarting` override；
2. `PortRuntime` 删 `onSystemServerStarting()`、`SYSTEM_SERVER` 常量、`systemServerProcess` 字段及其在 `onModuleLoaded`/`onPackageReady` 的判断；
3. 删 `OutputRebuildProbe.java`、`SystemServerDexKit.java`（若仅 A2 用）；
4. LSPosed 作用域从 `com.android.bluetooth` / `com.xiaomi.bluetooth` + `system` 缩到只要前两个。

**收益**：这正好砍掉 PR reviewer 最不放心的一整块——整机 system_server 注入、私有 `AudioDeviceInventory` 反射、按地址门控、双设备串台风险，全部消失。模块变成纯蓝牙进程内注入，攻击面和 ROM 兼容性风险断崖式下降。

**前提/边界**：仅在"尊重耳机"方案（第一轮已真机 PASS）成立、且不再需要 A2 时删除；删除后必须真机回归一轮（关/开开关各 ×3 + SSC/AAC-ELD），确认没有别的功能偷偷依赖 system_server hook。HANDOVER 的作用域说明、TODO 的 R3(fullCycle 去留) 同步更新。

## 5.6 采样率切换（48k↔96k）在新范式下的状态（2026-12-14 11:55 核查）

**用户问**：尊重耳机后，采样率切换是不是也得找办法实现？**答案：采样率切换本来就有独立机制，不依赖强切、不依赖 A2，无需重新实现——但新范式下有一个必须验证的交互点。**

**当前实现（`L2hcFeature.registerRateSwitchReconnect`, 行 146-322）**：
- 触发：用户在开发者选项切 48k↔96k → framework 下发 `setCodecConfigPreference` → 栈 reconfig → codec callback 采样率变化；
- 门控：只认 active L2HC 设备 + 用户显式速率请求（`native kUser+8` = 2/8）+ 采样率真变了，排除纠偏/ROM 回落；
- 自愈：先 poll 帧输出，reconfig 若自己恢复出帧（`switch_reconfig_ok`）就不动链路；帧停滞才降级**物理断连重连**（`disconnectA2dp` → 800ms 后 `connectA2dp`，目标速率预设基线）。
- **完全不引用 OutputRebuildProbe/A2**（grep 零命中），也不依赖 autoSelect 强切——它走的是独立的文件路径。

**为什么需要这套机制**：代码注释（131-135）明确——本 ROM 的 reconfig 完成后只"update codec to audio HAL"不恢复 PCM 采集线程 → 无声；在当前连接重协商同样无声；唯一绕开是物理重连让目标速率在初始协商阶段生效。这就是采样率切换一直单独做物理重连的原因。

**新范式下的交互点（必须验证，当前未验）**：
- 采样率切换的物理重连会触发**全新的 AVDTP 连接**，此时耳机按开关状态抢跑 SET_CONFIG：
  - **开开关（L2HC）**：重连抢跑 L2HC → 新连接初始协商就是目标速率 → 正常。第一轮已证开开关重连 4/4 健康，采样率切换重连走的同一条路，预期 OK。
  - **关开关（AAC）**：本就不该切 L2HC 采样率（用户要 AAC），开发者选项的 L2HC 48/96 下拉此时无意义——不算 bug。
- **风险**：若用户在 L2HC 会话中切采样率，恰好赶上 L2HC 开关被关，物理重连会落 AAC → L2HC 会话丢失。但这是"用户关开关=要 AAC"的预期行为，与产品定义一致。
- **A2 移除的影响**：采样率切换的物理重连若撞上 reconfig 坏路（帧停滞），原本可能靠 A2 补救；但 A2 本轮已证明无输入（强切停了），且采样率切换的重连是全新连接、走健康路径，不依赖 A2。删除 A2 后需专项验证"48↔96 切换 + 帧停滞降级重连"仍成立。

**结论**：采样率切换**不需要重新找办法**，机制独立、代码不动；但要补一项真机验证——`kRespectPeerCodec=true` 下开开关时切 48↔96，确认 `switch_reconfig_ok` 或物理重连后仍是 L2HC 且有声（`deviceIds` 非 [3]）。第一轮日志用户未切采样率（switch_observe_start=0），此项待测。

## 5.7 ★ 采样率切换回归：player 掉扬声器导致重播没声（2026-12-14 12:10 真机现场）

**用户反馈**：开 L2HC 开关、L2HC 有声时，从 96k→48k 切换 → 断连降级成物理重连 → 重播没声。这是真实回归，比 5.6 预测的严重。

**现场日志铁证**（`/tmp/cur_log.txt`，设备 ed35afed `/tmp` 临时抓，未长期保存）：

```
12:10:06.363  player piid:167 deviceIds:[309]        ← 切换前蓝牙，有声
12:10:15.387  session_restart 96000→48000            ← HAL session 重建触发
12:10:15.397  switch_observe_start                    ← 开始观察 PCM 帧
12:10:17.201  switch_reconfig_stalled                 ← 1.8s 窗口内帧没活 → 判失败
12:10:17.201  reconnect_disconnect_sent               ← 降级物理断连
12:10:17.233  reconnect_disconnected
12:10:18.033  reconnect_connect_sent                  ← 回连
12:10:18.430  session_restart 0→48000                 ← 新连接 session 重建
12:10:18.430  startSession + OnSessionStarted (SOFTWARE) ← session 起来
12:10:18.460  registerPort cookie=0x100
12:10:18.470  [bluetooth] createAudioPatch returned 0 patchHandle 516  ← patch 建了
12:10:18.458  codec_fallback codec=L2HC last=L2HC     ← L2HC 保持，零强切零 A2
12:10:15.770  player piid:167 deviceIds:[3]           ← ★ player 掉扬声器
12:10:33.867  player piid:167 deviceIds:[3]           ← 重连后仍在扬声器
当前 STARTED: piid:167 deviceIds:[3]                  ← 至今未回到蓝牙
```

**根因（定性）**：**链路是通的、patch 建了、codec 是 L2HC、session 起来了**——但 **player（AudioTrack piid:167）在物理重连后卡在 `[3]` 扬声器，framework 没把它重新路由到新建的 bluetooth patch**。这与 A2 fullCycle 修的是同一类问题：物理重连后需要一次"强制 framework 重路由 player"的动作；A2 之前靠 `unavailable(AAC)→available(L2HC)` 做到这一点，但：
- 本次 codec 身份是 `L2HC→L2HC`（采样率变、身份不变），A2 门控 `codec==L2HC && last==AAC` **不命中** → 没有 outfix（该时段 outfix=0 次）；
- 所以物理重连后无人重路由 player → 掉 `[3]` → 重播没声。

**这是采样率切换固有缺陷，不是 `kRespectPeerCodec` 引入的**：A2 门控从来只认 codec 身份跃迁，采样率切换的物理重连从没触发过 A2。历史 `logcat_hz_final.txt` 里 `switch_reconfig_ok` 成功样本 outfix=0——那些是 reconfig 自愈成功、**没走物理重连**，所以没暴露这个问题。一旦降级到物理重连，player 重路由缺失就显现。

**与之前判断的修正**：5.6 说"采样率切换重连走健康路径、不依赖 A2"——链路层面对，但**漏了 player 路由层**。链路 patch 建好 ≠ player 被接上；判据仍只认 deviceIds 非 [3] + STARTED。本次 deviceIds=[3] → 判失败。

## 5.8 采样率切换更轻方法的可行性分析（2026-12-14 12:15 反编译）

**framework 两道门控（为什么 player 重路由难轻）**：
1. `AudioDeviceBroker` case 7（`onSetBtActiveDevice`）：`if (isA2dpConnected && state==2 && profile==2)` → 打 "current a2dp device has connected" 直接**跳过**重路由。物理重连后正是这个状态 → framework 什么都不做。
2. 即使进到 `AudioDeviceInventory.onSetBtActiveDevice`：`isConnected = di != null`；`if (isConnected || state!=2) switchToAvailable=false` → 设备已在 `mConnectedDevices` 里 → **`makeA2dpDeviceAvailable` 不执行**，no-op。

这正是 A2 为什么必须做 `unavailable(AAC)→available(L2HC)`：先把 `mConnectedDevices` 清掉（unavailable），下一轮 `isConnected=false` 才会真正 available + 重路由 player。**任何"不拆设备就重路由 player"的通用方法都被这两道门挡住**——除非 hook 更底层的 AudioFlinger track 路由，那是另一个核弹级动作，不轻。

**更轻方法的结论：不是找更轻的重路由，而是让采样率切换不走物理重连（从源头避开）**。三条候选：

| 候选 | 做法 | 轻在哪 | 风险/状态 |
|---|---|---|---|
| **① 让 reconfig 自愈成功**（推荐） | 本次 `switch_reconfig_stalled` 是 1.8s 窗口内 PCM 帧没活；`session_restart 96000→48000` 明明触发了。排查为何帧没恢复——可能是 `session_restart` 触发时机 vs setup_codec 顺序（q6-pcm-liveness §4 记过"配置先被 HAL 拒、再重建会话，顺序反了"）。修顺序/放宽观察窗口，让 reconfig 自己活过来 | 零物理重连、零 framework 改动、零 A2——最轻 | 需日志确认具体为啥帧没活；改动小但要单变量验证 |
| **② 物理重连后补一次轻重路由** | 重连成功后主动调一次 framework 的`setBluetoothActiveDevice` 走 connect 路径（非 A2 全套），或 hook 两道门控放行一次 | 比 A2 fullCycle 少一半动作（不做 unavailable） | 门控绕过易复发"骗 connect"证伪路线（§5.4）；需反编译确认有可用入口 |
| **③ 保留物理重连，重连后主动重启播放器** | 检测到重连后给当前 player 发 `setDeviceConnectionState(AVAILABLE)` 的轻版本 | 不动链路 | 仍撞 Inventory 层 isConnected 门控；本质是 A2 的弱化版，未更轻 |

**推荐 ①**：让 reconfig 自愈成功，从源头不走物理重连，就完全没有 player 重路由问题。这也是历史上 `logcat_hz_final/reconfig_priority` 里 8/8 `switch_reconfig_ok` 的路径——说明它**本来能成功**，本次失败是特定条件（顺序/时序）下的退化。把"为什么这次 stalled"查清，比任何重路由补丁都轻。

**下一步（不动代码）**：重开采集，用户再切一次 96→48，重点抓 `session_restart` 与 `setup_codec`/HAL 拒绝的先后顺序、`switch_reconfig_stalled` 的 `last_frame_age_ms`，定位 ① 的具体修复点。本次日志 `/tmp/cur_log.txt` 已含一次失败样本，可先离线分析 `session_restart` 前后 200ms 的帧/HAL 事件。

## 5.9 ★★ 决定性对比：48→96 成功 vs 96→48 失败，差异在 BTA_AV_START_EVT（2026-12-14 12:15 真机）

**用户关键观察**：切回 96k「没有断联，声音还正常了」。同一台设备（addr `C0:E5:79:96:48:4E`）、同一套代码、连 `Ignore calling startSession()` 都同样走——但结局完全相反。这是天然的 A/B 对照，直接定位根因。

**两次逐行对比**（`/tmp/cur2_log.txt` 失败 / `/tmp/cur3_log.txt` 成功）：

| 环节 | 96→48 失败 12:10:15 | 48→96 成功 12:14:40 |
|---|---|---|
| BTA_AvReconfig | `suspend=true sep_info_idx=3` | `suspend=true sep_info_idx=3`（**相同**）|
| ROM 私有分支 | `Ignore calling startSession()` | `Ignore calling startSession()`（**相同**）|
| 我方 hook | `session_restart a=96000 b=48000` | `session_restart a=48000 b=96000`（**相同机制**）|
| session 重建 | `endSession→startSession→OnSessionStarted` | 同（**相同**）|
| **reconfig 后 START** | **无 `BTA_AV_START_EVT`** | **`BTA_AV_START_EVT initiator=true` 12:14:41.913** ← 唯一差异 |
| port track 恢复 | `STANDBY 0 track` → 一直 0 → stalled → 物理重连 | `STANDBY 1 track` → `STARTED 1 track` → `switch_reconfig_ok` |
| 结局 | 断联重连 + player 掉 `[3]`/空 + 重播没声 | 无断联 + 有声 |

**根因定性（推翻 5.7 的"player 重路由缺失"单因论）**：

真正的因果是**三层**，缺一不可：
1. **触发层**：ROM 私有 `Ignore calling startSession()`（两方向都走，非根因）；
2. **HAL 层**：我方 `session_restart` 重建了 session，但 **port 的 track 数要从 0 恢复到 1 才能出 PCM**。track 恢复依赖蓝牙栈在 reconfig 后**重新发起 `BTA_AV_START_EVT`**（把 AVDT started 同步回来）。
3. **方向不对称**：48→96 栈会补发 START（成功）；96→48 栈**不补发**（失败）→ track 停在 0 → 1.8s 窗口 PCM 帧没活 → `switch_reconfig_stalled` → 降级物理重连 → 物理重连才触发 player 掉 `[3]`。

所以 5.7 观察到的"player 掉扬声器"是**第三层后果**，不是根因。根因在**第二层：96→48 方向栈不补 START，我方 session_restart 建了 session 却没有 START 把 track 拉回 1**。

**更轻方法的方向（修正 5.8）**：

不再去碰 framework 重路由（那是第三层、核弹级）。正解是**补第二层缺的那个 START**——让 96→48 也发出 `BTA_AV_START_EVT`。候选（由轻到重，均未落代码、待拍板）：

| 候选 | 做法 | 依据 | 风险 |
|---|---|---|---|
| **① reconfig 后主动触发 AVDT START**（最对症） | 检测到降采样 reconfig 完成但无 START 时，我方调一次栈的 start（`BTA_AvStart` / `btif_av_start` 等价路径），让 track 从 0→1 | 48→96 成功唯一的差异就是这个 START；补上它就能复刻成功路径 | 需反编译确认可从注入点安全触发；可能惊动 ROM start 时序 |
| **② 延迟观察窗口 + 重试 session_restart** | 把 1.8s stalled 判定放宽，期间若 track 回 1 则判成功 | 但日志证明 96→48 根本不发 START，等多久 track 都是 0 → **大概率无效**，排除 | 低 |
| **③ 保留物理重连，但重连后补一次"轻量 player 重路由"** | 回到 5.8 三候选，撞 framework 两道门 | 治标（第三层），且需 system scope | 高，与"拆 system scope"目标冲突 |

**推荐 ①**：它是唯一同时满足「治本（复刻成功路径）」+「不碰 framework」+「不依赖 A2/system scope」的方案。下一步先反编译确认 `BTA_AvStart`/`btif_av_start` 的注入可行性，落方案文档给用户过目后再动代码。

**对用户"更轻方法"问题的直接回答**：有，但不是更轻的"重路由"，而是更轻的"补 START"——让 96→48 走一遍和 48→96 一样成功的路径。

## 5.10 ★★★ 为什么 96→48 没补 START：根因=player 的 track 没重建（2026-12-14 12:16 逐帧）

承接 5.9。追 `StartRequest` 的来源后，因果链的真正起点浮出水面——**START 是 HAL 在 `updateSourceMetadata(state=ACTIVE)`、即"有活跃 track 开始往 port 写帧"时才向栈发的**。对比两次：

**成功 48→96（12:14:41）的完整驱动链**：
```
41.619 AudioFlinger createTrack_l()  ← ★ 播放器重建了 AudioTrack
41.623 createTrack took 228ms
41.629 startOutput()
41.632 updateSourceMetadata STANDBY 1 track(s)  ← track 回到 1
41.633 a2dp_aidl_transport StartRequest: is_low_latency=false  ← HAL 见 track→1，向栈发 START
41.634 btif_av_stream_start_with_latency → BTIF_AV_START_STREAM_REQ_EVT
41.634 BTA_AvStart → AVDT_StartReq
41.913 bta_av_start_ok → BTA_AV_START_EVT initiator=true
41.932 updateSourceMetadata STARTED 1 track(s) → switch_reconfig_ok
```

**失败 96→48（12:10:15）**：
```
15.384 Ignore calling startSession()
15.387 session_restart → OnSessionStarted
15.397 updateSourceMetadata DISABLED 1 track(s)
15.662 suspend: state=DISABLED failure
15.674 registerPort
15.687 updateSourceMetadata STANDBY 0 track(s)  ← ★ track 掉到 0，此后再没回 1
（无 createTrack / 无 StartRequest / 无 BTIF_AV_START_STREAM_REQ / 无 BTA_AvStart / 无 AVDT_StartReq）
17.201 switch_reconfig_stalled → 物理重连
```

**根因（一句话）**：96→48 reconfig 后 **AudioTrack 的采样率从 192000/96k 切到 48k 时，播放器没有重建 track**（无 `createTrack_l`），port 的 track 数从 1 掉到 0 就不再回来；HAL 见 0 track 就不会发 `StartRequest`，栈自然收不到 START，`session_restart` 建的 session 空转 → 帧停滞。而 48→96 时播放器恰好重建了 track（`createTrack_l` 41.619）→ track 回 1 → HAL 发 START → 一路成功。

**为什么两次 track 行为不同（方向不对称的真因）**：这是**播放器侧（网易云 piid:167）对采样率变化的响应差异**，不是蓝牙栈、不是我方 hook：
- 48→96：播放器在 reconfig 后重建了 AudioTrack（可能因为它内部的 sampleRate 从 48k→96k 走了一条重新 create 的路径），track 数 1；
- 96→48：播放器把 track 停掉等路由，但没重新 create（或 create 落到别的 output——15.696 `getOutputForAttr returns output 21 selectedDeviceIds 315`，15.757 `createAudioPatch -22` 路由失败），track 数停在 0。

**对候选①的修正（5.9 的"主动调 BTA_AvStart"要降级）**：直接调 `BTA_AvStart` 是**治标且危险**——栈在 `state=Opened` 但 `0 track` 时即便强发 AVDT START，HAL 侧没有 track 往 port 写帧，仍然无声（START 只是打开空管道）。真正要补的是**让播放器重建 track**（`createTrack_l`），即让 port 的 track 数从 0 回到 1，HAL 才会自己发 StartRequest。这比调 BTA_AvStart 更靠上游，也更难 hook（在 app/AudioFlinger 侧而非蓝牙进程）。

**更轻方法的最终判断**：
- 补 START（5.9 候选①）方向对但**层级错了**——START 是结果，track 重建才是原因；
- 真正治本 = 让 96→48 后播放器重建 track。候选：(a) reconfig 后主动触发一次 output 切换/重路由逼 AudioFlinger createTrack（但撞 framework 门控，回到 5.8 难题）；(b) 让应用侧感知采样率变化自己重建（不可控，第三方 app）；(c) 接受这是**外部播放器行为**，模块无法可靠根治，只在文档标注 96→48 需手动重播/重连兜底。
- **倾向 (c)+改进兜底**：物理重连失败后，与其追求"补 START"，不如把 5.8 的"重连后轻重路由 player"做扎实（让 player 重新 createTrack 落到蓝牙 output），这是可控且在本模块能力内的。

**验证边界（诚实）**：以上基于两次日志的 `createTrack_l` 有无、`StartRequest` 有无、track 数轨迹，是强证据但属**相关性推断**——"播放器为何一个重建 track 一个不重建"没有播放器内部日志，无法 100% 确认是 app 行为还是 framework 路由差异导致。要坐实需抓网易云进程日志或 hook createTrack。当前不下此结论为铁证，标【高置信推断】。

## 5.11 ★★★★ 方法论纠错：不能拿"播放器行为"当根因/决策依据（2026-12-14 12:19 用户质问）

**用户质问**：「我还是不理解，为什么播放器的行为可以直接影响我们的决策」。这一问戳破了我 5.9/5.10 的方法论错误，必须记录。

**我犯的错（连续三轮同一模式）**：每抓到一个新差异点就当成根因——5.7 "player 掉 [3]" → 5.9 "缺 BTA_AV_START_EVT" → 5.10 "播放器不重建 createTrack"。层层往下追，却始终停在**不可控的外部现象**上。把"网易云 piid:167 重建/不重建 track"当根因尤其错：那是第三方 app 的自由行为，模块既控制不了也不该控制。若根因真落在那里，模块层面的任何修复都失去立足点。

**冷静核对后的事实（两次 reconfig 我方模块可控动作完全对称）**：

| 可控动作 | 96→48 失败 | 48→96 成功 |
|---|---|---|
| preference 来源 | **Settings pid=12721 用户手点开发者选项**（非我方写）| 同（Settings 手点）|
| 我方 `l2hc_rate_select` | 命中 3 次 | 命中（同机制）|
| 我方 `applied_hz` | 48000 persisted | 96000 persisted |
| 我方 `switch_observe_start` | 有 | 有 |
| 我方 `session_restart` | 触发 | 触发 |
| 栈 `Ignore calling startSession` | 有 | 有 |
| offload | false | false（**排除 offload/priority 假设**）|

**唯一实质差异仍是 track 数（1→0 vs 1→0→1）与 START（无 vs 有），而它们的驱动者是播放器/AudioFlinger 的 createTrack——这是下游结果，不是可控上游。**

**结论（诚实）**：
1. **播放器行为不能作为决策依据**——用户完全正确。它只是 rom/app 的外部表现，把这个写进"根因"等于放弃模块层的能动性。
2. **两次 reconfig 我方模块的可控动作是对称的**——同一套 hook、同一批 preference 处理、同样触发 session_restart。既然可控输入相同而结果不同，说明**差异来自模块不可控的 framework/app 层**（AudioFlinger 在采样率变化时是否重建 track）。这不是我们引入的不对称。
3. **因此本问题在模块层没有"补一个动作就能修"的干净解**。5.9 候选①（补 START）层级错（START 是结果）；5.10 追到 createTrack 是外部行为（不可控）；priority/offload 假设已用日志排除。
4. **决策建议**：采样率切换只在开发者选项手动触发，非常规路径。不值得为它引入一个 hook framework/app 层、与"移除 A2/缩 system scope"目标冲突、且基于不可控现象的修补。**维持现状 + 文档标注"96→48 需重连兜底"是最稳的**。除非用户明确要求，否则不为它改代码。

**保留的判断（不推翻）**：这些都是"reconfig 自愈 vs 物理重连"的固有行为，与 `kRespectPeerCodec`（停强切）无关——两次 codec 身份都是 L2HC→L2HC，强切/A2 门控从未命中。第一轮改动无回归。

## 5.12 反事实推演：拆掉全部兜底，采样率能否正常工作（2026-12-14 12:23）

**用户问题**：如果把兜底全拆了，采样率能否正常工作？这是首个指向"补丁本身是不是问题一部分"的方向，值得认真回答。

**"兜底"具体是两块**（都在蓝牙进程，不涉及 system scope）：

| 兜底 | 位置 | 作用 | 开关 |
|---|---|---|---|
| A. reconfig 自愈观察 + stalled→物理重连 | `L2hcFeature.registerRateSwitchReconnect`（108-267）| 切采样率后 poll 帧：活→跳过物理重连（`switch_reconfig_ok`）；停滞 1.8s→断连重连兜底 | **无独立开关**（常量 `RECONFIG_OBSERVE_MS` 等，要拆需加 `constexpr`/开关）|
| B. session_restart | `stack.cpp:145 observe_setup_codec` | reconfig 后 ROM 打印 `Ignore calling startSession`，我方补 end/start 重建 HAL session | 有 `kSessionRestartOn`（默认 true）|

**历史事实（关键）**：`.cache/logcat_reconfig_priority.txt` 8/8、`logcat_hz_final.txt` 1/1 采样率切换成功样本全部是 `switch_reconfig_ok`（reconfig 自愈），**零 `reconnect_*` 打点**——物理重连兜底 A 从未在成功路径上被依赖过。成功路径 = B（session_restart 建 session）+ 系统自己重建 track；A 只是"观察确认成功、不捣乱"。

**推演结果**：

| 拆法 | 96→48（本就失败方向）| 48→96（成功方向）|
|---|---|---|
| 只拆 A（物理重连兜底）| 从"断联重连后仍没声"变成"卡在无声、连重连兜底都没了"——**更差** | 无影响，本就 reconfig_ok |
| 只拆 B（session_restart）| 更差：session 都不重建 | 大概率失败：session 不重建，track 无法恢复 |
| A+B 全拆（完全不注入兜底）| 无声且无自愈 | **大概率仍成功或失败?** 见下 |

**能否"正常工作"的核心判断**：

- **48→96 方向**：成功靠的是「系统自己重建 track + 发 START」，B（session_restart）是否必需无铁证（历史上 B 一直在场，无法分离）。要确认必须做单变量实验：置 `kSessionRestartOn=false` 切一次 48→96，看是否仍 reconfig_ok。这是唯一能回答"拆了能否正常"的实验。
- **96→48 方向**：**拆兜底不可能正常**。ROM 的 `Ignore calling startSession()` 是病根，且该方向系统不重建 track（track 停 0）。兜底 A 是唯一自救手段（虽然本次失败是因 player 掉 `[3]` 的第三层问题，但拆了连这次不完美的自救都没了）。拆了 = 永久无声，只能用户手动断连重连。

**结论**：
1. **"全拆能正常"在 96→48 方向不成立**——病根是 ROM 私有分支，兜底是在病根上打补丁，拆补丁病根还在。
2. **48→96 方向能否在零兜底下正常，是未验证的未知数**，取决于 session_restart 是否是该系统自愈的必要条件——需单变量实验（`kSessionRestartOn=false`）确认。
3. **不建议为这个非常规路径做"全拆"大改**：收益未证、96→48 必坏、且与已 PASS 的第一轮改动无关。维持现状 + 文档兜底标注。

**若要验证（单变量、可回退）**：仅置 `kSessionRestartOn=false`（一个常量），重编译蓝牙进程 so 刷入，切 48→96 与 96→48 各一次，看 `switch_reconfig_ok` vs `switch_reconfig_stalled`。不改 Java、不动 A2、不碰 system scope。这是回答本问题的唯一低成本路径。

## 5.13 实验：全关兜底（2026-12-14 12:25 用户拍板"试试吧，把兜底全关掉"）

**目的**：验证 §5.12 的未知数——零兜底下 48→96 能否 reconfig 自愈。回答"补丁本身是不是问题一部分"。

**单变量设计（两个开关，均为编译期常量，可一键回退）**：

| 兜底 | 开关 | 位置 | 改动 |
|---|---|---|---|
| A. 采样率切换自愈+物理重连 | `kRateSwitchReconnectOn`（新增，默认 true） | `L2hcFeature.java` | `onBluetooth` 里 `if (kRateSwitchReconnectOn) registerRateSwitchReconnect(host);`；实验置 false |
| B. HAL session_restart | `kSessionRestartOn`（已有，默认 true） | `stack.cpp:96` | 实验置 false |

**保持不变（避免混入变量）**：`kRespectPeerCodec=true`（第一轮 PASS 状态）、priority 1200000、A2 相关代码、system scope。本实验只关 A+B，不碰其它。

**预期（基于 §5.12 推演）**：
- 48→96：若仍 `switch_reconfig_ok` + 有声 → 证明兜底非必需，"补丁多余"成立，可考虑永久移除；若 stalled/无声 → 证明 session_restart 是必要条件，兜底必须保留。
- 96→48：预期无声且无自愈（病根 ROM 私有分支），此方向结果**不作为实验成功判据**（本来就坏）。

**判据（只认 ears + framework）**：耳朵切 48→96 后有声；日志 `switch_reconfig_ok` 出现、`deviceIds` 非 `[3]`、`state=STARTED`。

**回退**：两个开关翻回 true 重编译即可，无残留状态。

**执行**：改开关 → `bash build-g.sh` → 刷机 → 整机 reboot（改了 Java 层，需重启注入）→ 用户切 48/96 → 抓日志。

## 5.14 ★★★ 实验结果：全关兜底后切 48→96 = 有声但 2 倍速（2026-12-14 12:29 真机）

**执行**：§5.13 实验版刷入 + 整机 reboot，`kRateSwitchReconnectOn=false` + `kSessionRestartOn=false` 生效确认（`event=session_restart_disabled`、无 `l2hc_rate_switch_reconn` 注册、`respect_peer=true` 保持）。

**用户操作与反馈**：切到 96k，反馈"声音加快，应该是某个采样率没对准，感觉可以自己解决，没必要依赖兜底"。用户实际切了三轮：48→96（12:28:49）、96→48（12:29:03）、48→96（12:29:07）。日志 `/tmp/exp_nf_snap.log`（后台任务 MeJHmm）。

**日志铁证（48→96 最后一次 12:29:06-09）**：
```
12:29:06.828  l2hc_rate_select a=8 b=96000        ← 偏好切 96k
12:29:06.828  setCodecUserConfig Configuring sample_rate: 96000  ← 写入 96k
12:29:06.978  l2hc_encoder_init a=96000           ← 我方编码器按 96k
12:29:06.982  updateAudioConfiguration sampleRateHz: 96000  ← HAL session 96k
12:29:09.178  setAudioPortConfig PcmConfiguration sampleRateHz: 48000  ← ★ AudioFlinger port 仍 48k
12:29:09.220  StartRequest → BTA_AvStart → 12:29:09.913 STARTED 1 track  ← 链路通了
```
全程 `setAudioPortConfig sampleRateHz: 48000`（12:28:09 / 12:28:50 / 12:29:04 / 12:29:09 共 15 次，全是 48k）——**AudioFlinger 的蓝牙 PCM port 从开机到现在一直是 48k，从不跟随开发者选项的 96k**。

**根因（这次真正定位，且与兜底无关）**：
- 我方编码器 + HAL session 切到了 96k（写入偏好被采纳）；
- 但 **AudioFlinger 侧的 output/port PCM 配置停留在 48k**（`setAudioPortConfig` 全程 48k）；
- PCM 数据按 48k 产生、按 96k 播放 → **2 倍速 = "声音加快"**。
- 这个错配是 **framework/AudioFlinger 层的采样率跟随缺陷**，ROM 的 reconfig 只 update codec 到 HAL，没让 AudioFlinger 重配 output port 的 PCM rate。兜底 A/B 全关后它照样发生 → **兜底不是这个现象的原因**。

**回答用户"能否自己解决、没必要依赖兜底"（诚实）**：
- 用户的直觉方向对了一半：**兜底确实不是声音加快的原因**，全关后链路照样通（StartRequest/BTA_AvStart/STARTED 1 track 都在）。
- 但"自己解决"不成立：**AudioFlinger port 不会自己从 48k 跟上 96k**——全程 4 组 setAudioPortConfig 都是 48k，几十秒过去没自愈。这是 ROM 的固有缺陷，不是瞬态。
- 换句话说：**关掉兜底后，采样率切换从"断联重连没声"变成"有声音但 2 倍速"**——病从"无声"变成"速率错配"，都没达到"正常"，但后者至少有声、链路通，比前者更接近可用，也更容易定位（就差 AudioFlinger port 的 rate 同步）。

**对用户判断的修正与认可**：用户说"没必要依赖兜底"——就"声音加快"这个现象而言**成立**（兜底无关）；但要实现"正常速度"，仍需解决 AudioFlinger port rate 同步，这是 framework 层问题，比兜底更难，模块未必够得着。当前不能说"采样率切换已正常"。

**下一步候选（未拍板、未改代码）**：
1. 接受现状：全关兜底 + 96k 有声但 2 倍速 → 不可接受（音质/速度错）。
2. 回退兜底到 true：恢复原状（48→96 reconfig_ok 正常速度、96→48 断联没声）——至少成功方向对。
3. 新方向：让 AudioFlinger port rate 跟随——需 hook `setAudioPortConfig`/output 重建，framework 层，重，且与"缩 system scope"冲突。
4. 若"A2 fullCycle（unavailable→available）"能让 AudioFlinger 重建 output port 并拿到 96k——它是唯一已知的"逼 framework 重配 port"手段，但与移除 A2 目标冲突。待评估。

**实验结论一句话**：兜底全关后 48→96 链路通、有声音，但 AudioFlinger PCM port 卡 48k 导致 2 倍速——证明兜底非无声根因（用户对），但采样率切换仍非"正常"，差在 framework port rate 同步。

## 5.15 新假设评估：关兜底 + 修采样率错配，能否通吃（12:34 用户提出）

### 用户假设
- 开兜底 → 无声；关兜底 → 只是采样率速度错配（切 96 加快 / 默认 96 切 48 慢速）
- 「修速度错配比修无声容易，修好后兜底也不需要了」

### 证据验证（关兜底版 3206133a，日志 /tmp/exp_nf_snap.log）
1. **关兜底后链路确实通**：切 48k 窗口 12:29:02-04 完整链路
   `02.903 sample_rate:48000 → 04.101 DISABLED 1track → 04.145 STANDBY 0track → 04.178 STANDBY 1track → 04.180 StartRequest → 04.181 BTA_AvStart → 04.514 BTA_AV_START_EVT → 04.894 STARTED 1track`
   → 证实「关兜底 = 链路通、非无声」。用户假设前半段成立。
2. **速度错配根因锁定（与兜底无关，是 framework port rate）**：
   - 栈协商 `setCodecUserConfig sample_rate` = 目标 rate ✓
   - 我方 encoder init = 目标 rate ✓（`l2hc_interface.cpp:303 note_l2hc_encoder_rate`）
   - HAL `BTAudioProviderStub updateAudioConfiguration` = 目标 rate ✓（12:29:06.982 = 96000）
   - **AudioFlinger `setAudioPortConfig sampleRateHz` = 48000 固定**（全程 15 次全 48k）✗
   - 机制：a2dp output stream 首次 open 时锁定 sampleRate，reconfig 只更新 codec/HAL、不重开 output → port rate 卡旧值 → 48k 写 / 96k 读 = 2 倍速（快），反之 0.5 倍速（慢）。
3. **port rate 决策不在我们进程**：`BTAudioProviderStub`/`AHAL_Module` = `audiohalservice.qti`(pid 2154, uid audioserver)；`AudioPolicyManager` = audioserver(pid 2241)。我们注入 `com.android.bluetooth`(10105)。framework 收到 `handleDeviceConfigChange ... profile:a2dp output`（12:29:07.039，小米定制 `HifiSampleRateManager`）但没让 port rate 跟上 → ROM 缺陷。

### 结论
- **前半段成立**：关兜底把「无声」降级为「速度错配」，问题性质确实变轻（链路通）。
- **后半段需修正**：修 port rate 的两类抓手都不轻：
  - **重建 output**（unavailable→available）= system scope，**正是 A2 干的**，与「拆 system scope」直接冲突；
  - **反向同步**（encoder rate 跟随 port rate）= 蓝牙进程内可改（改 `note_l2hc_encoder_rate` 入参来源），但等于放弃真 96k（切 96k 仍按 48k 编）→ 音质降级，触碰用户硬红线，需明确拍板。
- **意外收获**：`session_restart` 在 96→48 方向疑似**帮倒忙**——开兜底时 track 掉 0 回不来（12:10 无声），关兜底时 track 0.033s 自愈（12:29:04）。所以「兜底不需要」这部分很可能对，但修 rate 仍需新抓手。

### 三条路径（待用户拍板，未落代码）
- **A 重建 output 修 rate**：保留 A2/system scope，真 96k，但拆不了 scope。
- **B 反向同步**：encoder 跟 port rate，可拆 scope，但放弃真 96k（音质降级，需用户明确接受）。
- **C 维持现状**：回退兜底到 true（48→96 正常速 / 96→48 断联没声），或接受关兜底的速度错配仅作实验留档。

### 状态
设备当前 = 3206133a（兜底全关），已 reboot，采样率切换有声但速度错配。未改代码，等拍板。

## 5.16 回归追溯：port rate 曾经跟随目标 rate，是 regression（12:39 用户提出）

### 用户假设
「有一段时间既没有对系统框架的 hook，采样率也是正常的，是后面改了什么引入的问题」——**部分证实**。

### 决定性证据：历史 port rate 确实跟随过目标 rate
`.cache/logcat_reconfig_priority.txt`（12-12 20:04-20:10，reconfig 自愈时代）：
- `20:04:25.727 suggesting port config sampleRateHz: 96000`（切96 → port 变96k）
- `20:05:20.067 suggesting port config sampleRateHz: 48000`（切48 → port 变48k）
- `20:05:28.671 suggesting port config sampleRateHz: 96000`（再切96 → port 变96k）
→ 历史 8 次 `switch_reconfig_ok` 全部伴随 port rate 跟随目标 rate。**所以 port rate 不是"天生锁死"，是被后来的改动改坏的。**

### 历史成功切换的完整链路（20:05:20 切48k）
```
20:05:19.674 setCodecUserConfig(sample_rate) + BTA_AvReconfig + updateAudioConfiguration
20:05:20.021 MiAudioPolicyManager: setDeviceConnectionStateInt state 0（device port 断开）
20:05:20.022 HifiSampleRateManager / Hal2AidlMapper: setDevicePortConnectedState: disconnect
20:05:20.067 suggesting port config sampleRateHz: 48000   ← port rate 跟随 ✓
20:05:20.099 setOutputDevices → 20:05:20.101 createAudioPatch → 20:05:20.142 startOutput
20:05:20.958 switch_reconfig_ok
```
**注意：这段里 outfix(A2) 打点 = 0**——历史上让 port rate 跟随的是**小米 framework 自己的 `setDeviceConnectionStateInt` 翻转**（pid 2241, `MiAudioPolicyManager`），触发者是 ROM，不是 A2、不是 route-fix。

### 现在的失败链路（12:29:06 切96k，全关兜底版）
```
12:29:06.982 updateAudioConfiguration 96000（HAL 已知96k）
12:29:08.223 MiAudioPolicyManager: setDeviceConnectionStateInt state 0（翻转也发生了）
12:29:09.176 state 1（回连）
12:29:09.178 suggesting port config sampleRateHz: 48000   ← 但 port 仍是 48k ✗
翻转传入 format 0x7F000000（L2HC，正确，与历史一致）
翻转期间 BTAudioProviderStub 无重新上报（历史也没有）
```

### 现在 vs 历史：唯一可定位的差异（待验证，非铁证）
- 翻转动作两边都有、format 一致、HAL 上报时机一致。
- 差异不在"有没有翻转"，而在**翻转后 framework 拿到的目标 rate 来源**：历史翻转紧邻 preference 写入（19.674）且 port 在 20.067 跟随；现在翻转(08.223)离 preference(06.828)约1.4s，且 port 卡在旧值。
- 疑点：我们后来对 preference 写入时机 / `setCodecConfigPreference` 内容的改动（候选提交：`4c0db3a` 恒写框架偏好、`f875fb1` Hz全档+竞态、`84d098d` 兜底优先级统一），可能改变了 framework 计算目标 output rate 的输入。
- **标为【待验证】**：没有逐版本真机 bisect，不能断定是哪个提交。

### 更正此前结论
- §5.15 说"framework port rate 卡死 = ROM 缺陷、模块无解"——**过于悲观，需撤回**。历史铁证表明同一台设备同一 ROM，port rate 曾正确跟随。
- "无 framework hook 也能正常采样率"这一点**方向正确**：历史成功的 switch_reconfig_ok 里 A2(outfix)=0，说明采样率正常不依赖 A2/system scope。

### 下一步（未落代码，待拍板）
真机 bisect 定位回归提交：用 `git worktree` 检出候选版本（优先级 `f875fb1` → `4c0db3a` → `cb146d8`），逐个构建蓝牙侧 so（只改 native 则无需整机 reboot），切 48↔96 看 `suggesting port config sampleRateHz` 是否跟随。找到回归点后单变量回退该改动（带 constexpr 开关）。
当前设备 = 3206133a（兜底全关），在线。

## 5.17 PR 版本线索核对 + 回归时间线锁定（12:43 用户提"PR 版本正常"）

### 用户说法 vs 代码事实
用户：「刚提 PR、没做 Echo1 修复的版本应该是正常的」。核对结果：
- **Echo1 握手是 `0031ef6`（很早期）就引入的**，PR code head d90aba1 **已包含** Echo1 + 采样率切换 + 物理重连。"没做 Echo1 的版本"= upstream/main(d43b235)，但那里**根本没有采样率切换机制**（grep=0），谈不上"正常"。→ 这个描述与代码不符，需用户指认具体版本。
- **d90aba1 与当前 fix(e2fe44c) 只差 2 个提交**：`5d77777`(SSC/AAC-ELD 隔离)、`e2fe44c`(fullCycle 地址门控)。两者对采样率的改动仅 `note_encoder_rate→note_l2hc_encoder_rate`（START 句柄隔离），**不碰 port rate / 采样率切换逻辑**。所以就采样率而言 d90aba1 ≈ 当前 fix，PR 版本不是采样率的分水岭。

### 回归时间线（日志 × 提交，硬对齐）
| 时间 | 版本 | 采样率 port rate |
|---|---|---|
| 20:04-20:10 (logcat_reconfig_priority) | `cb146d8` 20:06 reconfig 优先切换刚落地 | **跟随目标 rate**（48k/96k 都跟，8× reconfig_ok）✓ |
| 20:22 `84d098d` | 统一 make_config_for_rate 兜底优先级 + rate_from_mask | 未单独验 |
| 20:32 `59383ec` | 删除 route-fix 双 hook | logcat_pr_cleanup(21:48) port 48k/96k 都出现 |
| 12-14 当前（respect_peer + 全关兜底实验） | 工作区 3 轮改动叠加 | **锁 48k 不跟随** ✗ |

### 关键判断
- 历史上"正常"= `cb146d8` 时代（reconfig 自愈为主、port rate 跟随）。之后采样率链路没被大改，但**当前工作区叠了 3 轮未提交改动**（respect_peer 第一轮 / 全关兜底实验 / 文档）。
- **最可能的回归源不是已提交的 5d77777/e2fe44c，而是当前工作区的实验改动或某个构建态**，但也可能真是 84d098d(优先级统一)。需 bisect 才能定。
- 历史成功的 reconfig 时代**强切还在**（无 respect_peer），所以"无 framework hook 也正常"成立（A2 outfix=0）。

### 待用户确认（阻塞点）
请用户指认"正常版本"具体是哪个：
- (a) commit hash（如 `d90aba1` / `cb146d8`）
- (b) 还是记得"某次刷机后开始坏"的时间点
确认后用 `git worktree` 检出该版本构建蓝牙侧 so（仅 native 改动无需整机 reboot），切 48↔96 看 `suggesting port config sampleRateHz` 是否跟随，锁定回归提交。

## 5.18 ★★★ 回归根因锁定：修 echo 的 efaee20 砍掉了 rate-change session 重建（12:48）

用户点破：「正常版本 = fix 分支建立之前的最初 PR；建 fix 为修 echo，因抢跑理解问题越修越多」。用 git 追 efaee20（修外放/A2/Q6 的提交），**找到确切回归点，铁证**。

### 回归点：session_restart 触发条件被砍
`core/src/main/cpp/stack.cpp` 在 `efaee20` 的改动：

**修 echo 之前（正常，含采样率 rate-change 自愈）：**
```cpp
if (session_started && configured_rate &&
    (new_registered_codec || session_rate != configured_rate)) {   // ← rate 变化也触发
    info("session_restart", session_rate, configured_rate);
    observe_end_session(); observe_start_session();
}
```

**修 echo 之后（efaee20，至今）：**
```cpp
if (kSessionRestartOn && configured_rate && new_registered_codec) { // ← 只剩 codec 切换触发
```

`session_rate != configured_rate`（采样率变化触发 session 重建）这个条件**被修 echo 时删掉了**。删掉的理由是"坏路径首次 AAC 走 offload、session_started 可能为 false，用它当触发前置会漏"，于是把整个 OR 的 rate 分支一起拿掉——**这是抢跑理解：为了解决 codec 切换场景，误伤了采样率场景**。

### 铁证：改前注释就是对这个 bug 的精确描述
efaee20 删掉的旧注释原文：
> "setup_codec only sends the new PCM config as an update, which this audio HAL drops for A2DP software sessions ('ReportAudioConfigChanged invalid non-a2dpConfig type'), **so the reopened output keeps the old rate (96 kHz PCM into a 48 kHz encoder sounds an octave low, the reverse plays fast)**. A session started afresh carries the right config."

这段描述的正是我们这轮观察到的"声音加快/减慢 + port rate 锁旧值"。**修 echo 之前就已经有针对它的正确修复（rate 变化 → end/start session → output 用新 rate），修 echo 时被顺手删了。**

### 为什么历史日志（cb146d8 时代 20:05）port rate 跟随成功
历史成功的 reconfig 自愈 = 当时 `session_restart` 还带 `session_rate != configured_rate`，rate 变化时重建 session → HAL 输出新 rate → framework port 跟随（20:05:20.067 的 48k / 25.727 的 96k）。efaee20（12-12，晚于 cb146d8 20:06）删掉该条件 → 从此 rate 变化不再重建 session → port 锁旧 rate → 声音快慢。

### 修复方向（未落代码，待拍板）
把 rate-change 触发条件**加回** `session_restart`，但保留修 echo 需要的 codec 切换路径：
```cpp
if (kSessionRestartOn && configured_rate &&
    (new_registered_codec || session_rate != configured_rate)) { ... }
```
即恢复 OR 的两个分支，用 `new_registered_codec` 覆盖 codec 切换（修 echo 的坏路径，不依赖 session_started），用 `session_rate != configured_rate` 覆盖采样率切换（恢复 port rate 跟随）。**单变量、可回退**（用回暖开关或新 constexpr 门控 rate 分支）。
- 风险：需回归确认加回 rate 分支不破坏 echo/坏路径修复（历史上两者共存过，efaee20 之前就是共存状态）。
- 与 A2/system scope 无关——纯 native 蓝牙进程改动，无需整机 reboot，重启蓝牙进程即可。

### 更正此前所有结论
- §5.15/§5.16 说"framework port rate 缺陷、模块无解、需重建 output/A2"——**全错，撤回**。真正根因是我们自己删掉的 rate-change session 重建。
- §5.11-5.14 追 player/createTrack/START/port rate 是**层层追下游结果，抢跑了根因**。用户的方法论批评正确：应第一时间做版本比对（git bisect），而不是顺着日志差异点往下追。

## 5.19 ★★★★ 自我纠错：采样率回归根因是"本轮实验关掉了 kSessionRestartOn"，不是 efaee20（12:50）

准备动手按 §5.18 加 rate 分支前，先验证前提，结果**推翻 §5.18**——又一次抢跑，幸好动手前查了。

### 推翻 §5.18 的铁证
1. **采样率切换时 `new_registered_codec` 本来就是 true**：切96时 `12:29:06.978 event=l2hc_encoder_init a=96000` → 置 `encoder_rate_pending=true` → 下一次 setup_codec 时 `new_registered_codec=true`。所以即使 efaee20 砍掉 `session_rate != configured_rate`，`new_registered_codec` 分支照样触发 session_restart。**加回 rate 分支是白改。**
2. **历史成功（efaee20 之后、cb146d8 20:05）session_restart 照样触发**：`a=96000 b=48000` —— 砍掉 rate 分支后采样率切换仍然正常。证明砍分支无罪。
3. **三轮 A/B 锁定真正根因**：
   | 版本 | 48→96 | port rate | session_restart |
   |---|---|---|---|
   | cb146d8(开) | 正常 | 跟随96k ✓ | 触发 |
   | 12:14 开兜底版 | 用户确认正常 | 跟随96k ✓ | 触发 a=48000 b=96000 |
   | 12:29 关兜底版 | 声音加快 | 锁48k ✗ | session_restart_disabled |

### 真正根因
采样率切换（reconfig）后，必须靠 `session_restart` 重建 HAL session，framework port rate 才能跟随新 rate。**本轮 §5.13 实验把 `kSessionRestartOn=false`，直接切断这条链 → port 锁旧 rate → 48→96 加快 / 96→48 减慢。** 与 efaee20、与 ROM、与 A2 都无关。

### 修正动作（进行中）
- **回退 `kSessionRestartOn = true`**（stack.cpp:96）。纯 native 改动，重启蓝牙进程即可生效，无需整机 reboot。
- `kRateSwitchReconnectOn` 保持当前实验值（等待用户拍板是否也要回退）。
- **不修改 session_restart 触发条件**（§5.18 的加回 rate 分支作废）。

### 96→48 无声（另一问题，勿混）
96→48 那次（12:10）目标 rate 本就是 48k、port 也是 48k，**没有 rate 错配**；无声根因是 track 掉 0 不恢复，是开兜底那轮的另一条独立问题。§5.9-5.15 把"无声"和"快慢"两个现象混着追，是混乱根源。

### 方法论教训（第二次）
§5.18 又是"抓到差异点（砍分支）就当根因"，没验证 `new_registered_codec` 是否为 true 就准备改代码。用户"抢跑理解"的批评在 §5.18 重演。**教训：改代码前必须验证前提能否成立（这次靠查 encoder_init 打点识破）。**

### 5.19 验证闭环（2026-12-14 13:01，✅ 真机 PASS）

回退 `kSessionRestartOn=true` 后重编（md5 `7d969400`）、蓝牙进程重启（pid 10105→15643）、新 so 注入（`session_restart_disabled=0`）。用户手切采样率 **48→96→48→96 三轮**，耳朵反馈「声音正常了」。日志铁证：

| 时刻 | 动作 | `session_restart` | `suggesting port config sampleRateHz` | 结果 |
|---|---|---|---|---|
| 13:00:45.909 | 48→96 | `a=48000 b=96000` | 13:00:46 `96000` ✓ | 跟随 |
| 13:00:49.392 | 96→48 | `a=96000 b=48000` | 13:00:49 `48000` ✓ | 跟随 |
| 13:00:53.782 | 48→96 | `a=48000 b=96000` | 13:00:54 `96000` ✓ | 跟随 |

**之前失败的 96→48 方向这次完全健康**（12:10 那次是另一实验态）：
```
13:00:49.393 OnSessionStarted
13:00:49.728 STANDBY 0 track        ← track 短暂掉 0
13:00:49.754 STANDBY 1 track        ← 26ms 自愈回来（关键，12:10 那次没回来）
13:00:49.755 StartRequest → BTA_AvStart
13:00:50.133 BTA_AV_START_EVT(0x4) → 50.153 STARTED 2 track
```
全程 4 次切换对应 4 次 `StartRequest` / `BTA_AvStart`，无一遗漏；当前 codec=`0x7f000000`(L2HC)、`sample_rate=96000`。

### 最终定论（采样率切换，覆盖 §5.7-5.18 全部中间结论）
1. **根因就是 §5.13 实验自己关掉的 `kSessionRestartOn`**——采样率切换需要 `session_restart` 重建 HAL session，framework port rate 才会跟随新 rate。关掉 → port 锁旧 rate → 48→96 加快 / 96→48 减慢。已回退，验证 PASS。
2. **与 efaee20 砍 rate 分支无关**（§5.18 作废）：采样率切换时 `new_registered_codec=true`（编码器 re-init 置 pending），砍不砍 rate 分支都会触发 session_restart，加回是白改。
3. **与 ROM 缺陷无关、与 A2 / framework scope 无关**（§5.11/5.15 撤回）：无需 hook audioserver、无需重建 output、无需 system scope。
4. **96→48 无声（12:10）是独立的实验态现象**：那轮 `kRateSwitchReconnectOn=true`（物理重连兜底开）叠加，track 掉 0 不恢复；本轮兜底全关 + session_restart 开，track 26ms 自愈。物理重连兜底 `kRateSwitchReconnectOn` 是否该永久关，需另拍板（本轮已=false 且采样率正常）。
5. **第一轮 `kRespectPeerCodec=true` 无回归**：两次切换 codec 身份均 L2HC→L2HC，强切/A2 门控从未命中。

### 对最初目标的影响
采样率问题澄清后，「移除 A2 + 缩 system scope」重新可行——采样率自愈只依赖蓝牙进程内 `session_restart`，不碰 framework。待用户拍板是否推进 A2 移除（R3）。

## 6. 拍板状态

1. ~~产品定义确认：关 L2HC 开关 → 停 AAC，是否可接受？~~ **✅ 用户 2026-12-14 11:32 确认：可接受。方案成立，不属方案 3。**
2. **待确认**：是否按 §3 落 `kRespectPeerCodec` 开关（默认 false 保持现状）并装机验证？
3. **待确认**：A2 移除是否排在第二阶段（停强切验证通过后）？

> 产品定义已锁定为"决定权在用户"：开开关=L2HC、关开关=AAC，均为预期行为。
> 其余两项是实施节奏问题，未拍板前不动代码。
