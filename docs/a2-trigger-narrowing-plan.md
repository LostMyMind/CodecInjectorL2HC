# 收窄 A2 fullCycle 触发面（待过目，本稿不改代码）

> 2026-12-14 落盘，分支 `fix` @ `e2fe44c`。目标：在满足"合 main 硬门槛"之前，先降低
> fullCycle 动全局 APM 状态机的次数（reviewer 对 system_server 插拔那段最不放心）。
> **只收窄触发条件，不改 fullCycle 动作序列、不碰物理链路、不替换机制。**
> 约定：单变量 + 编译期开关可一键回退；门控只用运行时状态、不写设备白名单；先落盘过目。
>
> ⚠️ **2026-12-14 10:2x 离线回放推翻了 §4 的 src 收窄方案**：src 限定会漏掉 24 个真坏路径
> 样本中的 5 个（21%），其中 4 个是 `MSG_L_BLUETOOTH_DEVICE_CONFIG_CHANGE` 型且**带完整坏路径指纹**
> （`BTA_AvReconfig` → `Ignore calling startSession()` → outfix）。**src 方案作废，不要实施。**
> 回放脚本 `.cache/replay_gate_src.py`，实测输出见 §8。§2 的"6/6"是我最初 grep 时样本集不全
> 导致的错误结论（漏了 `logcat_routefix_off.txt` / `logcat_reinstall_test.txt`），已更正。
> 收窄方向应改为 §9 的"按 AAC 证据来源补 last 写入"，待重新过目。

## 1. 现状门控（宽在哪）

`core/.../OutputRebuildProbe.java:258-260`：

```java
if (FORCE_FULL_CYCLE && codec == CODEC_L2HC
        && last == CODEC_AAC
        && !Boolean.TRUE.equals(sInForce.get())) {
    fullCycle(target, chain.getThisObject());
}
```

- `codec`：本次 `BtHelper.getCodecWithFallback` 返回的 codec（运行时，OK）。
- `last`：该设备地址最近一次 `setDeviceConnectionState(state=1 AVAILABLE)` 的 codec
  （`probeSetDeviceConnectionState` 写入，`sCodecByAddress` Map，运行时，OK）。
- `sInForce`：重入保护。
- **唯一缺口：不看 `src`（调用来源）**。`getCodecWithFallback` 在 framework 里有两处调用
  （真机反编译 `services.jar` 确认）：
  - `src=MSG_L_SET_BT_ACTIVE_DEVICE`（Broker case 7，`onSetBtActiveDevice` 路径）
  - `src=MSG_L_BLUETOOTH_DEVICE_CONFIG_CHANGE`（Broker case 11，`onBluetoothDeviceConfigChange` 路径）

## 2. 证据：坏路径 100% 由 SET_BT_ACTIVE_DEVICE 触发

历史坏路径日志（`.cache/logcat_*.txt`）逐条统计，凡出现 `outfix unavailable/available_l2hc` 的样本：

```
logcat_guard_v2.txt   16:16:39 / 16:18:27 / 16:20:46  codec_fallback L2HC src=MSG_L_SET_BT_ACTIVE_DEVICE → outfix
logcat_960_bug.txt    17:56:45 / 17:57:20  Ignore calling startSession() → codec_fallback L2HC src=MSG_L_SET_BT_ACTIVE_DEVICE → outfix
logcat_avdt_fix.txt   15:57:24            codec_fallback L2HC src=MSG_L_SET_BT_ACTIVE_DEVICE → outfix
```

**6/6 样本 src=MSG_L_SET_BT_ACTIVE_DEVICE**；本机抓到的 AAC→L2HC 间隔 107–677ms。
反面对照：`MSG_L_BLUETOOTH_DEVICE_CONFIG_CHANGE` 的 fallback 在日志里出现 80 次
（`logcat_pr_cleanup.txt` 等），**没有一次**紧跟 outfix。

⇒ 结论：`src` 是一个真机已验证、零误伤的收窄维度——坏路径全在 SET_BT_ACTIVE_DEVICE，
CONFIG_CHANGE 分支从不需要 fullCycle。

## 3. 已排除的候选（别再碰）

| 候选 | 为什么排除 | 证据 |
|---|---|---|
| `Pair.second`（framework `codecChanged`）当门控 | L2HC 走 `checkEncoderFormat` 分支，返回 `changed2 = (mA2dpCodecConfig != null)`，且该分支**不更新** `mA2dpCodecConfig` → 对 L2HC 基本恒 true，无法区分"是否真切换" | 真机反编译 `BtHelper.java getCodec()`: `if (checkEncoderFormat(...)) return new Pair<>(encoderFormat, changed2)` |
| `src == CONFIG_CHANGE` 才触发 | 方向反了；坏路径全在 SET_BT_ACTIVE_DEVICE，CONFIG_CHANGE 从不触发 | 上节 6/6 + 80 条对照 |
| 时间窗（AAC fallback 后 N ms 内才触发） | 可作为二次保险但会引入时序竞态，且当前无复现环境标定 N；**本轮不做** | 间隔 107–677ms 样本太少，不足以定阈值 |

## 4. 方案（单变量，默认即生效，一键回退）

### 4.1 开关

```java
// true = 只在坏路径所在的 src 上允许触发 fullCycle；false = 恢复改动前的全 src 行为。
private static final boolean kRequireActiveDeviceSrc = true;
private static final String SRC_ACTIVE_DEVICE = "MSG_L_SET_BT_ACTIVE_DEVICE";
```

### 4.2 改动一处（`:238` 附近有现成的 `src` 局部变量）

在门控里加一个条件，复用已解析的 `src`（`String.valueOf(chain.getArg(3))`，`:238`）：

```java
boolean srcOk = !kRequireActiveDeviceSrc || SRC_ACTIVE_DEVICE.equals(src);
if (FORCE_FULL_CYCLE && srcOk && codec == CODEC_L2HC
        && last == CODEC_AAC
        && !Boolean.TRUE.equals(sInForce.get())) {
    fullCycle(target, chain.getThisObject());
}
```

日志 `codec_fallback` 已带 `src=` 字段（`:253-257`），门控判定前后无需新增打点；
为便于审计可在门控不满足时加一行 `event=gate_skip reason=src` 的 debug 打点（可选，开关内）。

### 4.3 为什么这就是"收窄触发面"而非"削弱修复"

- 真坏路径的每一次有效 outfix（6/6、含 12-12 完整闭环样本 12:44）src 都是 SET_BT_ACTIVE_DEVICE，
  新门控**全部放行** → 修复本体不丢。
- CONFIG_CHANGE 路径的 fallback（UI 显示层 codec 同步、采样率切换 reconfig 等）本不需要 fullCycle，
  新门控把它们挡在门外 → 直接减少 system_server 反射改 APM 的次数，正是 reviewer 担心的那段。
- 健康冷连、SSC/AAC-ELD/LDAC、多设备门控逻辑一律不动。

## 5. 波及面 / 验证

**波及**：只改 `OutputRebuildProbe.java` 一个文件（约 3 行），不改 fullCycle 动作、
不改 `e2fe44c` 的按地址门控、不改采样率路径、不改 scope。

**本轮可做的静态 + 编译验证**：
1. `git diff --name-only` 只含 `OutputRebuildProbe.java` + 本文档。
2. `JAVA_HOME=G:/L2HC/work/tools/jdk-21.0.13.1+2 bash G:/CodecInjector/build-g.sh` BUILD SUCCESSFUL。
3. 用日志回放核对：把 6 个坏路径样本的 src 逐条喂进门控表达式，确认全部 `srcOk=true`；
   把 80 条 CONFIG_CHANGE 样本喂入，确认全部被挡（这一步纯离线，不需要设备）。

**真机验证（bad path 当前复现不出来，诚实记录为待验证）**：
- 因耳机侧缓存稳定落 L2HC，无法制造首次 AAC→L2HC，本轮**无法**在真坏路径上证明"门控没把修复丢掉"。
- 装机后建议做的无风险回归：健康冷连 L2HC 有声、`deviceIds` 蓝牙；双设备 ACTIVE 切换零 outfix 误触发；
  `codec_fallback` 日志的 `src=` 分布与历史一致（证明 hook 与打点没坏）。
- 严格判据不变：耳朵 + `dumpsys audio` player `deviceIds`（非 `[3]`）+ `state=STARTED`。

## 6. 回滚

首选 `kRequireActiveDeviceSrc = false`（完全恢复改动前行为）；彻底则 `git revert` 单个 commit。
改 Java 需整机 reboot 才加载新 dex（本机 `onSystemServerStarting` 注入 system_server）。

## 7. 不做

- 不改 fullCycle 的 unavailable/available 序列、不碰物理链路（用户禁止重连/软重启）。
- 不加设备白名单；src 是 framework 的运行时调用来源，不是设备身份。
- 不动 `e2fe44c` 按地址门控、`5d77777` SSC/AAC-ELD 隔离、采样率抖动（P2）。
- 不用 `Pair.second`、不加热于时间窗的时序门控（已排除/待标定）。

---

## 8. 离线回放实测结果（`.cache/replay_gate_src.py`，2026-12-14 10:2x）

```
扫描文件: 45 个 logcat_*.txt
codec_fallback 样本: 334 (L2HC 302 / AAC 20 / 其它 12)
实际触发 fullCycle 的样本(outfix unavailable 关联): 24, 其中 L2HC 24
src 分布: SET_BT_ACTIVE_DEVICE 254 / CONFIG_CHANGE 80 / 其它 0

24 个触发样本 src:
  MSG_L_SET_BT_ACTIVE_DEVICE              : 19
  MSG_L_BLUETOOTH_DEVICE_CONFIG_CHANGE    : 5   ← src 收窄会漏掉这 5 个

断言 A 零漏放行 (所有实际触发 srcOk=True): FAIL
断言 B 收窄生效 (CONFIG_CHANGE 全被挡):     FAIL (5/80 触发)
```

**5 个漏掉的样本带完整坏路径指纹**（`logcat_routefix_off.txt` 18:15:07 等）：
```
18:15:06.935  BTA_AvReconfig: bta_handle=0x41 suspend=true sep_info_idx=3
18:15:07.206  Reconfig done - Ignore calling startSession()   ← 病根指纹
18:15:07.235  codec_fallback L2HC src=MSG_L_BLUETOOTH_DEVICE_CONFIG_CHANGE
18:15:07.243  outfix unavailable codec=0x4000000(AAC)
18:15:07.270  outfix available_l2hc
```
⇒ 这是**真坏路径**，不是噪音。**src 门控方案作废**——它假设坏路径只在 SET_ACTIVE_DEVICE，
实测证明 AAC→L2HC 身份切换同样会经 CONFIG_CHANGE 上报并被 framework 识别为 codec 变化。

## 9. 收窄方向的修正（待重新过目，未落代码）

回放同时暴露了一个更有价值的规律——触发前 3s 内的 AAC 证据来源（24 样本统计）：

| AAC 证据 | 样本数 |
|---|---|
| `codec_fallback(AAC)` + `set_apm_state(state=0, codec=AAC)` 都有 | 19 |
| 两者都没有（AAC 证据在 >3s 前或日志缺失） | 5 |

按 src 拆：SET_ACTIVE_DEVICE 19 个里 15 个有双 AAC 证据；CONFIG_CHANGE 5 个里 4 个有
**`set_apm_state state=0 codec=AAC`**（A2DP 断开时记的 codec），只有 1 个完全无近距离证据。

**真正的问题不在 src，在 `last` 的观测维度**：当前 `last` 只由 `state==1(AVAILABLE)` 写入
（`OutputRebuildProbe.java:324`），而 CONFIG_CHANGE 型坏路径里 AAC 是以 `state==0(DISCONNECT)`
出现的——当时靠旧全局单例残留的 AAC 才命中，按地址门控（`e2fe44c`）下这条残留不一定存在。

**候选修正 A（把 state0(AAC) 纳入 last 观测）——已被时序证伪，作废**：
回放新增分析（`replay_gate_src.py` 尾部）显示 `state0(AAC) → 3s 内 L2HC fallback` 配对 **0 个**。
原因：CONFIG_CHANGE 型坏路径里 `getCodecWithFallback(L2HC)` hook 先于 APM state 更新——
```
18:15:07.235  codec_fallback L2HC src=CONFIG_CHANGE   ← hook 先触发
18:15:07.243  set_apm_state state=0 codec=AAC         ← 8ms 后才写 state0
18:40:34.128  codec_fallback L2HC                     ← 同样早于
18:40:34.132  set_apm_state state=0 codec=AAC         ← 4ms 后
```
在 fallback 时刻 state0(AAC) 还没发生，拿它当 last 来源来不及。**方向 A 作废。**

**当前结论（2026-12-14 10:2x）**：24 个真坏路径样本里，19 个由 `sCodecByAddress` 的
AVAILABLE(AAC) 写槽命中，5 个（CONFIG_CHANGE 型）靠旧全局残留 AAC 命中——说明按地址门控
（`e2fe44c`）下这 5 个的 last 来源不稳，但**当前代码能触发**（实测 24/24 outfix 齐全），
不能为了"收窄"去动 last 观测而冒漏修风险。

**给用户的诚实结论**：离线回放否定了"src 收窄"和"state0 补观测"两条路。A2 触发面的
真实边界就是"运行时 codec 身份 AAC→L2HC"，这已经是纯运行时状态、按地址隔离的最小集；
24 个样本 100% 命中、零误触发证据。**本轮不建议改代码**——收窄空间在证据上不成立，
强做只会漏修。若仍要减轻 reviewer 顾虑，方向应转为"隔离 fullCycle 的影响面"（e2fe44c 已做）
或"去掉 fullCycle 本体"（R3 去留，需 maintainer 拍板），而非继续收触发条件。

**仍待验证（不影响当前结论）**：24 个 outfix 样本里 7 个所在日志文件 `Ignore calling
startSession()` 计数为 0（`logcat_avdt`/`avdt_fix`/`guard_v2`/`rate_switch`/`reconfig_guard`），
可能是当时日志等级未开全，也可能是非典型触发；不影响"src 方案会漏 5 个真坏路径"的结论。
