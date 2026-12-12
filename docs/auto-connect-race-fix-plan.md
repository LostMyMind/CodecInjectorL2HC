# 自动连接落 AAC 的竞态窗口 —— 定位与正解

日期：2026-12-11 13:4x  
状态：**已定位；方案 E 已实施 + 编译装机（2026-12-11 13:48）**；竞态未在验收设备上自然复现，见 §9

---

## 1. 现象

自动连接时，**有概率**先落到 AAC，几秒后才升 L2HC（或经 autoSelect 写偏好去升）。  
一旦走"落 AAC → 切 L2HC"这条路，就命中 MIUI 私有分支 → 耳机无声、扬声器出声  
（根因见 `codec-switch-fix-plan.md` §2）。

2026-12-11 13:19~13:38 连续 4 次干净重启，均落 L2HC（成功样本）。  
说明这是**概率性竞态**，不是稳定故障。

## 2. 竞态的本质

**耳机只有在收到手机发出的 Echo1 之后，才会启动 codec 发现**  
（`l2c_echo_hook.cpp:331-332` 的作者注释原文："耳机只有在手机发出 Echo1  
之后才会启动 codec 发现"）。

所以时间线是：

```
ACL 建链
  → 手机 SDP 插入 0xFE35 记录（+0.8s，已成功）    ← 让耳机「愿意」通告 L2HC
  → ★ 手机发 Echo1（握手）                        ← 让耳机「开始」codec 发现
  → 耳机 GET_CAPABILITIES 通告 L2HC（SEID 25）
  → 栈 selectable 出现 L2HC → 首次协商选中 L2HC
```

竞态窗口 = **Echo1 发出时刻** vs **栈首次锁定 codec 的时刻**。  
Echo1 抢在前面 → L2HC；晚了 → 先锁 AAC，之后再切就得走 reconfig（坏）。

## 3. 真机决定性对照（同一台设备、同一版本）

| 样本       | 主动 Echo1                                    | 结果      | 机制                              |
| -------- | ------------------------------------------- | ------- | ------------------------------- |
| 13:38:58 | `echo_proactive event=7` **当场发出成功**         | 直接 L2HC | `bta_av_conn_cback` 触发时 LCB 已就绪 |
| 13:19:22 | 无 proactive，靠 `echo_rx_req` **+4.5s**（被动路径） | 慢，且窗口暴露 | 主动发时 `find_lcb_by_bd` 返回 null   |

两者差别就在 `hook_conn_cb` 里 `send_request()` 那一句：

```cpp
// l2c_echo_hook.cpp:92
void* lcb = find_lcb_by_bd(bd, 1);   // tBT_TRANSPORT_BR_EDR
if (!lcb) {
    port::info("echo_lcb_missing", 0, 0);   // ← 竞态失败点
    return false;
}
```

**`bta_av_conn_cback` 触发的那一刻，L2CAP 的 LCB 不一定已经建好。**  
建好了 → proactive 成功（13:38）；没建好 → 退化到被动路径等耳机先开口  
（13:19 慢 4.5s）。`echo_lcb_missing` 一直以 ~5ms tick、1024 次节流  
（每 5.1 秒一行）好了

刷，说明**这个"找不到 LCB"是高频常态**。

## 4. 为什么现有机制堵不住

现有三条路径**共用同一个 LCB 依赖**，且都只在"事件到来"时试一次，没有针对  
"LCB 尚未就绪"的确定性补救：

1. **主动 Echo1**（`hook_conn_cb`，conn_cb 事件）——一次机会，LCB 没建就丢
2. **被动 Echo1**（`hook_data_cb:333`，等 `lk->seen`）——要等耳机先开口，慢
3. **能力请求 cap_send**（`hook_conn_cb:390`）——同样依赖 LCB，且 `kMaxCapAsks=2`

`sdp_forge_start_early()` 已经解决"记录存在"（+0.8s 抢在耳机查询前），  
这部分**不是竞态来源**，不用改。缺的是"Echo1 可靠发出"。

## 5. 正解（不改框架偏好、不降级音质）

**目标：把 Echo1 从"事件驱动、赌 LCB 恰好就绪"改成"确认 LCB 就绪后立即发"。**

### 方案 E（首选）：给主动 Echo1 加短周期重试

在 `hook_conn_cb` 里，主动 Echo1 / cap_send 失败（LCB 未就绪）时，  
挂一个**短周期重试**（不是无限重试）：

- 触发条件：`g_enabled && lk && !lk->negotiated`
- 周期：10ms，最多 N 次（建议 N=50，即 500ms 窗口）
- 每次重试：`find_lcb_by(bd,1)`，一旦拿到 LCB → 立刻 `build_echo1_request` + `send_request`
- 成功标志：`lk->sent_sdp=true`（复用现有，避免重复发）
- 窗口 500ms 依据：13:19 被动路径慢 4.5s，而 LCB 从 conn_cb 到就绪实测 < 500ms；  
  留足余量，且远早于耳机首次 codec 锁定

要点：

- 必须**每个连接**独立计数（用现有 `Link` 结构，别用全局），避免并发串扰
- `s_proactive` 缓冲只在 AVDTP 线程用；重试若放到别的线程，要用独立缓冲  
  （代码里已有这条线程约束，见 `:62-65` 注释）
- 复用 `state.link(bd,true,now_ms())` 拿 Link，不要新造状态

### 方案 F（备选，若 E 不够早）：挂更早的 LCB 建立钩子

如果 conn_cb 触发时 LCB 普遍晚于 500ms，就把主动 Echo1 从  
`bta_av_conn_cback` 移到 **L2CAP 信道建立完成的回调**（如 `l2c_link_cback`  
的 `L2CAP_CHANNEL_OPEN_EVT` / tL2C_LCB 就绪点）。这样 Echo1 在 LCB 一出现就发，  
从根上消除"事件先到、LCB 后到"的错位。  
代价：需要新解析一个符号，改动比 E 大。

### 明确不采用

- **R3（framework_select 默认 false）**：不是无代价。落 AAC 时会**一直停在 AAC**  
  （真 AAC 音质，非仅显示），因为写偏好路径正是升档路径。见对话 13:33 的结论。
- **hook is_aidl_enabled / .bss 逃生开关**：已试，会让 AudioFlinger 彻底哑  
  （耳机扬声器都没声），比原问题更糟。源码已 `git checkout` 撤销。
- **改 SDP 伪造时机**：已到位（+0.8s），不是竞态来源。

## 6. 代码改动清单

| 文件                                              | 改动                                                                                                                                                   |
| ----------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------- |
| `codec-l2hc/src/main/cpp/l2c_echo_hook.cpp`     | `hook_conn_cb` 里：主动 Echo1 失败时启动 10ms×N 重试，LCB 就绪即发；成功置 `lk->sent_sdp`。加一个连接级重试计数（放 Link 结构）。可观测日志 `echo_proactive_retry` / `echo_proactive_late_ok`。 |
| `codec-l2hc/src/main/cpp/l2c_echo_state.h/.cpp` | Link 结构加重试计数/时间戳字段（若 E 方案需要）                                                                                                                         |
| （F 方案才需要）                                       | 解析 `l2c_link_cback` 或等价 LCB 就绪符号，新增 hook                                                                                                             |

## 7. 验证步骤

1. **编译装机**：JDK21 + 本地 Gradle 9.9.2（`G:/L2HC/work/tools/gradle-9.9.2-extract/...`），  
   `-I work/gradle-proxy.init.gradle :app:assembleDebug`，装到 `ed35afed`
2. **确定性取证**：`adb logcat -c` → 反复 `svc bluetooth disable/enable`（10 次以上）
3. **判据**：
   - 每次都出现 `echo_proactive`（或 `echo_proactive_late_ok`），**不再**只靠 `echo_rx_req` 被动路径
   - `sdp_forged` 仍稳定在进程启动 +1s 内
   - 每次 `mCodecConfig` 都是 L2HC
   - 全程无 `Reconfig done`、无 `Ignore calling startSession()`
4. **回归**：非 L2HC 耳机（SBC/AAC）连接正常；L2HC 音质/采样率不变；播放有声

## 8. 风险

- 重试发 Echo1 若打在错误 LCB（多设备场景）→ 用 `find_lcb_by_bd(bd,1)` 按地址精确取，同现有逻辑
- 重试窗口内耳机已自己开口 → `lk->seen` 分支会接管，需确认两路不重复发  
  （复用 `lk->sent_sdp` 幂等）
- 若 LCB 建立普遍 > 500ms → E 方案不够，转 F 方案

---

## 9. 实施记录（2026-12-11 13:48）

### 已落代码

| 文件                                 | 改动                                                                                                                                       |
| ---------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------- |
| `codec-l2hc/.../l2c_echo_state.h`  | Link 加 `proactive_pending` / `proactive_retries`                                                                                         |
| `codec-l2hc/.../l2c_echo_hook.cpp` | 新增 `proactive_retry_thread()`（10ms×50=500ms 窗口，LCB 就绪即发 Echo1）；`hook_conn_cb` send_request 失败时启动；独立缓冲 + bd 堆副本；补 pthread/stdlib/unistd 头 |

### 关键实现决策

- **一次性闸门**：第一版在重试窗口结束时清 `proactive_pending`，导致 conn_cb 的  
  event=15 每 500ms 重启重试线程（无效循环）。改为**每连接只重试一次**——线程结束  
  不清标志，新连接由 Link 的 `kIdleMs=30s` 过期重建自然清零。
- 成功后置 `lk->sent_sdp`，与被动路径幂等（不会重复发）。

### 编译/装机

- `BUILD SUCCESSFUL`，装到 `ed35afed`。
- so 字符串校验：新增三条 `echo_proactive_retry_*` 均在；旧 hook 三条  
  （`reconfig_hook_installed` / `aidl_enabled_forced` / `reconfig_flag`）**全部不存在** → 干净版确认。

### 验证结果（如实）

- 5 轮蓝牙重启压力：全部 `codecName:L2HC`、`retry_started` 每轮仅 1 次、旧 hook 日志 0 条。
- **竞态未在验收设备自然复现**：13:47 那轮走被动路径（`echo_rx_req` 39.239，无 proactive），  
  仍在 39.308 完成协商并落 L2HC（`cur=true`）。重试在 40.826 由 event=15 触发，  
  此时 `negotiated=true`，线程首轮 break（无害空转）。
- ⇒ 修复代码就位且行为干净，但「堵住竞态」**无法在当前设备状态实证**——设备本轮不落 AAC。

### 待完成验收

需要在竞态真正出现时判定（人为制造 LCB 延迟，或长时间反复重连等待落 AAC 样本）：

- 若某轮首次协商前 `echo_proactive_late_ok` 出现且最终 `codecName:L2HC` → 方案生效
- 若落 AAC 且 `late_ok` 未出现 → 窗口 500ms 不够，转方案 F（更早的 LCB 就绪钩子）

---

## 10. ★★★ 14:03 真复现 —— 方案 E 失败，竞态方向被推翻（2026-12-11 14:04）

### 失败现场（完整存档：.cache/exp_race/fail_1403.logcat）

```
14:03:59.750  l2hc_autosel_check reason=conn+500  sel=true cur=false   ← 框架层还是 AAC
14:03:59.751  codec_select requested=16                              ← autoSelect 写偏好 L2HC
14:03:59.750  BTIF_AV_RECONFIGURE_REQ_EVT → BTA_AvReconfig
14:03:59.804  bta_av_conn_cback（AVDT_ConnectReq 重连回调，晚于写偏好 54ms）
14:03:59.885  btif_av.cc:2990 Ignore calling startSession()           ← 私有分支
14:03:59.891  endSession - A2DP_HARDWARE_OFFLOAD_ENCODING_DATAPATH
14:03:59.943  AHAL: A2DP_SOFTWARE_ENCODING_DATAPATH is not ready       ← 新会话没建
14:03:59.904  l2hc_autosel_check reason=codec_cb  cur=true            ← L2HC 终于生效（晚了 154ms）
              TxQueue 0/0/0，deviceIds:[3]=speaker → 完整故障态
```

### 方案 E 失败的原因（诚实记录）

- 本轮 `echo_proactive` = 0、`retry_started` = 0、`late_ok` = 0 —— **hook_conn_cb 根本没走 proactive 分支**。
- 原因：这次不是首次建链，是**已连接状态下的 reconfig**（`state 3(OPEN)→4(RCFG)`，  
  `sep_info_idx=3`, `AVDT_OpenReq seid=0x19`）。`bta_av_conn_cback` 在 59.804 才来，  
  比 autoSelect 写偏好（59.750）晚 54ms。
- ⇒ **方案 E 加在 Echo1/conn_cb 上，方向错了**。竞态双方不是 Echo1 vs codec 锁定。

### ★ 竞态的真正双方

```
autoSelect 写偏好（conn+500，59.750，cur 还是 false）
  vs
L2HC 真正成为 current（codec_cb，59.904，晚 154ms）
```

|   |   |   |   |   |
| - | - | - | - | - |

- autoSelect 的 `trySelect` 判据是 `!sel || !hasMandatory || cur` → return。
- `conn+500` 时 `sel=true`（L2HC 可选）但 `cur=false`（尚未生效）→ 误判为"需要写偏好"。
- 写了偏好 → reconfig → 命中 MIUI 私有分支 → 坏。
- 而 154ms 后 `codec_cb` 到来时 `cur=true`，**如果不写偏好，本来会自然落到 L2HC**。

### 正解方向（推翻 E，改为 F'）

**让 autoSelect 在写偏好前先确认 cur 仍为 false，给 codec_cb 一个机会先把 cur 翻成 true。**  
具体（未实施，待用户拍板）：

1. `conn+500` 的 trySelect 命中 `sel && !cur` 时，**不立即写偏好**，而是延迟  
   （如 200~300ms）再复查一次 `cur`；复查时若已 `cur=true` 则放弃写偏好。  
   —— 用一次短延迟吃掉这 154ms 的窗口。
2. 或者更干净：既然 `codec_cb`（CODEC_CONFIG_CHANGED）在 154ms 后自然把 cur 翻成  
   L2HC，`conn+500/1500/3500` 这几个轮询触发器的 `cur=false` 分支可以整体推迟，  
   只在 `codec_cb` 路径里处理"sel && !cur"。
3. 风险：若某些设备 L2HC 永远不进 cur（对方真不支持），延迟写偏好会让升档变慢，  
   但不会更坏（本来就是选 L2HC 失败）。

### 待办

- 回退方案 E（`l2c_echo_hook.cpp` / `l2c_echo_state.h` 的 80 行改动）——它对真正的竞态无效，  
  留着只是死代码 + 每连接一次无效重试线程。
- 按 F' 实施（Java 层 `L2hcFeature.java` 的 autoSelect 延迟复查）。

---

## 11. F' 实施记录（2026-12-11 14:11）

### 改动

- **回退方案 E**：`git checkout -- l2c_echo_hook.cpp l2c_echo_state.h`，80 行 C++ 改动全部撤销。  
  so 校验 `echo_proactive_retry_*` / `proactive_pending` 全部 absent。
- **实施 F'**（`L2hcFeature.java` 的 autoSelect）：
  - 新增常量 `kCurSettleDelayMs = 300L`（> 实测竞态窗口 154ms）
  - 新增 `pendingConfirm` map 做 per-device 去重
  - 核心改动：`trySelect` 判定 `sel && !cur` 后**不再立即写偏好**，改为  
    `postDelayed(300ms)` 复查实时 `codecStatus`：
    - 复查 `cur=true` → 打 `l2hc_autosel_settled ... skip write`，放弃写（避开 reconfig）
    - 复查 `cur=false` → 才写偏好（保住兜底）
  - rate96 分支改用复查后的 `fresh` 状态选 selected config。

### 编译/装机

- BUILD SUCCESSFUL，装到 ed35afed。

### 验证困境（如实）

- 重启蓝牙 12 轮 + 单轮：conn+500 时全部 `cur=true`（健康路径），settle 分支**从未被触发**。
- 原因：`svc bluetooth disable/enable` 是"干净重启"，codec_cb 总先到；竞态只在  
  **耳机自然断连重连、蓝牙进程不重启**时出现（用户的复现场景）。
- 手动 `SELECT_CODEC` 广播切 AAC 走的是直接路径（`codec_select requested=1`），  
  不经 autoSelect 的 settle 逻辑，也不适合验证。
- ⇒ **F' 代码已就位、编译装机、日志就绪（`l2hc_autosel_settled`），但无法用重启手段验证**。  
  真正验收需要自然重连场景：摘耳机→重戴，或在竞态出现时看是否打 `settled skip write`  
  而不是 `codec_select`+`Ignore calling startSession()`。

### 判定方法（给用户）

竞态自然复现时，二选一：

- ✅ 修复生效：`l2hc_autosel_settled ... (became current, skip write)` 且无 `Ignore calling startSession`
- ❌ 仍坏：`codec_select requested=16` + `btif_av.cc:2990 Ignore calling startSession()`  
  若 ❌，说明 300ms 不够或 cur 根本不会自然翻 true，需转 F''（ Conn+500 直接不写，只信 codec_cb）。

---

## 12. ★★ 14:15 决定性实验：framework=false 停在 AAC —— A/B 判定 = B

实验：`framework_select=false`（autoSelect 不写偏好，只走 native 采样率）+ 物理摘戴耳机自然重连。

### 结果（.cache/exp_framework_off/reconnect_watch2.logcat）

```
14:15:14.244  物理重连 STATE_DISCONNECTED->CONNECTING->CONNECTED
14:15:14.404  codec_cb  sel=false cur=false
14:15:14.987  conn+500  sel=true cur=false
14:15:15.302  l2hc_auto_select framework=false  ← 没写偏好
14:15:15.988  conn+1500 sel=true cur=false
14:15:17.987  conn+3500 sel=true cur=false
14:15:18.288  l2hc_auto_select framework=false  ← 还是没写
结果：mCodecConfig = AAC (44100/16bit)，全程无 reconfig，有声但 AAC 音质
```

### ★ 推翻 §11 的 A 假设

- **A 假设（栈自然翻 cur=true）错误**：物理重连时 `cur` 从头到尾都是 false，  
  不写偏好 L2HC 永远不会成为 current。
- 14:12 失败样本里 04.629 的 `cur=true` 是**写偏好 reconfig 的副作用**  
  （reconfig 毁了音频链，但框架层 codec 记录被更新成 L2HC），不是自然达成。
- 12:48 健康样本之所以 0 次写偏好也是 L2HC，是因为那是**蓝牙进程重启后的重连**  
  （Echo1 快、首次协商就选 L2HC），不是物理摘戴。

### 死结

| 方案                   | 结果                                               |
| -------------------- | ------------------------------------------------ |
| 写偏好 framework=true   | L2HC 生效但 reconfig → Ignore startSession → 无声/扬声器 |
| 不写偏好 framework=false | 有声但一直 AAC 音质                                     |
| 两条都不通。               |                                                  |

### 唯一正解

**让首次协商就是 L2HC**（耳机在 GET_CAP 里通告 L2HC → 栈直接选它 → cur 从一开始就是 true），  
从根本上不需要写偏好、不触发 reconfig。  
抓手 = Echo1 握手时机（物理重连时慢）。需继续查：物理重连时 L2HC 能力何时/是否进入 selectable。

### 当前设备状态（实验遗留）

- `framework_select=false` 已写入设备 pref，**必须恢复**回默认（删掉该键或设 true）后再做其它实验。

---

## 13. ★★★ 14:15 深挖：物理重连落 AAC 的真正机制（推翻 Java 层是根因）


### Echo1 握手对比
14:15 物理重连（framework=false，落 AAC）：
```
13.865~14.420  耳机发来 echo_rx_req（AT查询/SID查询/音频能力查询）
               我们全部应答：echo_rsp_sent / echo_at_rsp / echo_sid_rsp / echo_audio_cap_rsp
★ 但我们从未主动发 Echo1：无 echo_proactive / echo_cap_sent / echo_negotiated_rsp
14.401  bta2dp_audio_config_callback: codec=AAC, selectable codecs: AAC
14.987  conn+500 sel=true cur=false（L2HC 晚 586ms 才进 selectable）
结果：AAC
```
14:12 物理重连（framework=true，写偏好踩雷）：有 `echo_negotiated_rsp`，握手完成。

### 机制链（最终版）
```
物理摘戴重连
  → 耳机查我们的能力（echo_rx_req），我们被动应答
  → ★ 但我们主动 Echo1（hook_conn_cb）没触发 → Echo1 握手未完成
  → 耳机不在 GET_CAP 里通告 L2HC → selectable 首次只有 AAC
  → 栈首次锁 current=AAC
  → 之后 L2HC 虽然进入 selectable（晚 586ms），但栈不会自动重选
  → 要么一直 AAC（framework=false），要么写偏好 reconfig 踩雷（framework=true）
```

### 根因不在 Java autoSelect，在 native Echo1 主动握手
- `l2c_echo_hook.cpp:331-332` 作者注释：「耳机只有在手机发出 Echo1 之后才会启动 codec 发现」
- 物理重连时我们的主动 Echo1（hook_conn_cb → send_request）有时不触发
  （`echo_lcb_missing`：find_lcb_by_bd 拿不到 LCB），握手就卡在"只应答不主动"状态
- 这正是方案 E 想解决的，但 E 加的方式（10ms 重试）在 14:03 复现时也没触发
  —— 因为那次 conn_cb 的 event 根本没走 proactive 分支

### 下一步方向（三选一，待用户拍板）
1. **修 native 主动 Echo1**：让物理重连时可靠发出 Echo1（查 hook_conn_cb 为何不触发 /
   lcb 为何找不到），使首次协商就选 L2HC。治本，但需真机反复验证。
2. **栈侧强选 L2HC**：既然 L2HC 在 local capabilities 里，hook 栈的 codec 选择
   （SelectSourceCodec），在 selectable 出现 L2HC 时即使 current=AAC 也强制选 L2HC
   —— 但要走 reconfig，同样踩 ROM 私有分支，可能无效。
3. **接受 AAC 降级**：framework=false 一直 AAC，有声但不降质无望。

### 实验遗留状态
- framework_select 已恢复默认（无该键）。
- 当前设备 codec=AAC（实验造成），需重连或切回 L2HC。

---

## 14. ★★★ 用户质疑促成的纠错：前提错了，真正机制是 Link 状态残留

用户指出方案1的前提（"Echo1没发"）可能错。核实后确认**我之前的分析有严重时间线错误**：

### 纠错
- 我曾把 13.865 的 echo_rx_req 当成"物理重连时"的帧 —— 错！物理重连是 14:15:14.244，
  13.865 是**摘耳机之前**的旧会话帧。
- `echo_proactive` 日志只在 send_request 成功时打，失败（LCB 没就绪）时**不打任何日志** —— 盲区。
  所以"日志没有 proactive"≠"没发 Echo1"。
- 真正证据：14:15:14.239 bta_av_conn_cback 触发了（hook 被调用），但 proactive 分支一条日志没有。

### ★ 真正机制（14:15 完整时间线）
```
10.745  A2DP 断连（摘耳机），conn_cback 触发 —— 但没重置 Link
10.745~14.239  耳机仍发 echo 帧（13.865 一串），我们继续应答
               → Link 的 seen/sent_sdp/negotiated 保持 true，last_ms 持续刷新
14.239  重连 conn_cback 触发
        → hook_conn_cb 的 if (!seen && !sent_sdp && !negotiated) 不成立
        → ★ 主动 Echo1 被旧状态挡住，跳过
        → 耳机不通告 L2HC → selectable 首次只有 AAC → 锁死 AAC
        → L2HC 晚 586ms 才进 selectable，栈不会自动重选
```
根因 = **Link 状态机在物理重连时残留**（kIdleMs=30s 太长，摘戴间隔仅 3.4s，
且断连后仍有 echo 帧刷新 last_ms），导致主动 Echo1 被 `!sent_sdp` 条件挡住。

### 修法选项（待用户拍板，不再自顾试错）
- **G1（推荐）断连时重置 Link**：在 hook_conn_cb 识别断连事件，对该地址 Link 重置
  seen/sent_sdp/negotiated/cap_* 全部握手状态。需确定 conn_cback 的断连 event 值
  （BTA_AV 标准 DISCONNECT_EVT；比对该 ROM 日志里 conn_cb 的 event 参数）。
  风险：event 值猜错会误重置，需真机确认。
- **G2 缩短 kIdleMs**：30s→2s，让摘戴间隔足以让 Link 过期重建。
  极简改动，但断连后持续的 echo 帧仍会刷新 last_ms，可能失效；需实测。
- **G3 放宽 proactive 条件**：去掉 `!sent_sdp` 限制，只在 `conn_cb` 建链时无条件重发 Echo1
  （用幂等保证不重复）。风险：可能重复发，需靠 LCB/时序判据收敛。

### 当前状态
- 方案 E（native 重试）已回退；F'（settle）已回退；代码回到干净基线。
- framework_select pref 已恢复默认（true）。
- 设备当前停在 AAC（实验遗留）。
- 方案 3（接受 AAC 降级）用户明确指示**永远屏蔽**。

---

## 15. ★ 方案 G1 精确化（event 值已按 AOSP 常量 + 真机日志纠正）

### conn_cback 的 event 值（ROM 0x6622c0；早前文档把断连写成 0x16 是错的）
```
AOSP avdt_api.h / 真机日志：
  0x10 = AVDT_CONNECT_IND_EVT        ← 建链，主动 Echo1 应该在这里发
  0x11 = AVDT_DISCONNECT_IND_EVT     ← 断连，重置 Link 握手状态
  0x09 = AVDT_CLOSE_CFM_EVT          ← 关蓝牙时常见；旧代码在这里误发过 echo_proactive
  0x16 = 非断连；不要把 0x16 当 AVDT_DISCONNECT_EVT
```
真机证据：旧日志 `echo_proactive a=9 b=17` 紧跟 `AVDT_DisconnectReq`，说明
proactive 曾在 CLOSE_CFM(9) 误发；物理摘耳机时 `bta_av_conn_cback` 后紧跟
`AVDT_DISCONNECT_IND_EVT`，但模块侧没有重置日志。

### G1 精确修法（l2c_echo_hook.cpp::hook_conn_cb）
```
if (event == 0x11 /* AVDT_DISCONNECT_IND_EVT */ && addr) {
    Link* lk = state.link(bd, false, now_ms());
    if (lk) {
        // 重置握手状态，让下次物理重连能重新走主动 Echo1
        lk->seen = false;
        lk->sent_sdp = false;
        lk->got_sdp = false;
        lk->negotiated = false;
        lk->cap_acked = false;
        lk->cap_asks = 0;
        lk->sent_desc = false;
        lk->sent_caps = false;
        lk->sid_n = 0;
        port::info("echo_reset_on_disconnect", scb_index, 0);
    }
} else if (/* 连接类 event */) {
    // 原有的 proactive Echo1 逻辑
}
```

### ★ 修正：G1 单独不够，必须同时放宽 proactive 条件
原触发条件是三个 AND：`!lk->seen && !lk->sent_sdp && !lk->negotiated`。
断连重置后，13.865 那串 echo 帧会把 `seen` 重新置 true —— 于是重连 conn_cb(14.239) 时
`!seen` 为 false，**整个条件仍不成立**，即使清了 sent_sdp 也发不出主动 Echo1。
（我上一版文档写「!sent_sdp 成立就会发」是错的，特此修正。）

所以 G1 必须是两部分：
1. 断连(event=0x11)重置 Link 握手状态（清 sent_sdp/negotiated/seen...）
2. **只在 event=0x10 建链事件发主动 Echo1，条件从 `!seen && !sent_sdp && !negotiated`
   放宽为 `!sent_sdp && !negotiated`（去掉 `!seen`）** —— seen 只表示「见过对端一帧」，
   不代表 Echo1 握手完成，不该用它挡主动握手。
   作者加 `!seen` 本意是「抢在耳机开口前」，但物理重连时耳机先开口是常态，
   这个限制反而误事。幂等由 sent_sdp 保证（发了就不再发）。

### 需要 State 暴露一个 reset 方法
`l2c_echo_state.h/.cpp` 加 `void reset_handshake(const uint8_t bd[6])`，
只清握手字段、保留 bd/used/last_ms，避免影响 link 槽位管理。

### 风险
- 断连后仍有 echo 帧(13.865)会重新触发部分握手状态，但主动 Echo1 的发送条件
  `!sent_sdp` 在重置后为 true，conn_cb(14.239) 会抓住机会 —— 前提是 conn_cb 比
  那些 echo 帧晚（实测 conn_cb 14.239 > echo 帧 13.932，✓）
- 需在断连重置与被动 echo 帧之间验证不会重复发 Echo1（sent_sdp 幂等）

### 待用户拍板后实施

---

## 16. G1 实施记录（2026-12-11 14:42）

### 已落代码
| 文件 | 改动 |
|---|---|
| `codec-l2hc/.../l2c_echo_state.h/.cpp` | 新增 `State::reset_handshake(bd)`：只清 `seen/sent_sdp/got_sdp/negotiated/peer/sids/cap_*/sent_desc/sent_caps/req/rsp`，保留 `used/bd/last_ms`；`recent_neg_` 若指向该 Link 则清空。注意不能用 `link(bd,false,0)`，那样会被 `kIdleMs` 判为过期并清掉整个槽位。 |
| `codec-l2hc/.../l2c_echo_hook.cpp` | `hook_conn_cb`：`event==0x11 (AVDT_DISCONNECT_IND_EVT)` 时 reset + `echo_reset_on_disconnect`；其余事件才走建链/主动路径；主动 Echo1 仅在 `event==0x10 (AVDT_CONNECT_IND_EVT)` 且 `!sent_sdp && !negotiated` 时发；`sdp_forge_trigger()` 不再在断连事件误触发。 |
| `codec-l2hc/.../L2hcFeature.java` | 回退残留的 F'（300ms settle）；diff 备份在 `.cache/fprime_settle_revert_20261211_1435.patch`。当前无 `l2hc_autosel_settled`。 |

### 编译/装机
- `BUILD SUCCESSFUL`，产物 `app/build/outputs/apk/debug/app-debug.apk`。
- so 字符串校验：`echo_reset_on_disconnect=present`；`l2hc_autosel_settled=absent`；
  旧 hook 三条（`reconfig_hook_installed` / `aidl_enabled_forced` / `reconfig_flag`）全部 absent。
- `adb install -r` 成功；root 权限按 PID 重启 `com.android.bluetooth` 后，
  新进程 pid=29097，模块日志确认 `echo_symbols 5/5`、`echo_conn_installed`、
  `echo_installed`。

### 验证判据（用户物理摘戴后看日志）
- ✅ 断连：出现 `echo_reset_on_disconnect a=0 b=17`（b=17 十进制 = 0x11）
- ✅ 重连：出现 `echo_proactive a=16 b=17`（a=16 十进制 = 0x10），且
  `bta2dp_audio_config_callback` 首次 `selectable codecs` 含 L2HC / 最终 `codecName:L2HC`
- ✅ 全程无 `codec_select requested=16`、无 `Ignore calling startSession()`、无
  `A2DP_SOFTWARE_ENCODING_DATAPATH is not ready`
- ❌ 若只有 `echo_reset_on_disconnect` 没有 `echo_proactive`：LCB 或 event=0x10 时机不对，
  转 G1b（更早 LCB/L2CAP channel ready hook）
- 当前日志捕获：`.cache/exp_g1/g1_reconnect_wait.logcat`

---

## 17. ★ G1 首次验证失败 → G1b（2026-12-11 14:44）

### G1 失败日志（用户：好了，手机响）
`.cache/exp_g1/g1_after_user_ok.logcat`

```
14:42:36.470  echo_reset_on_disconnect a=0 b=17        ← 断连重置生效
14:42:38.046  echo_negotiated_rsp                       ← 断连后残留 Echo 帧又把 negotiated 置 true
14:42:38.365  bta_av_conn_cback + AVDT_CONNECT_IND_EVT  ← 物理重连
              ★ 无 echo_proactive                       ← 被 negotiated=true 挡住
14:42:38.523  codec_cb sel=false cur=false              ← 首轮只有 AAC
14:42:39.108  conn+500 sel=true cur=false
14:42:39.109  codec_select requested=16
14:42:39.289  Ignore calling startSession()
14:42:39.333  A2DP_SOFTWARE_ENCODING_DATAPATH is not ready
```

### 结论
只在 `0x11` 断连时清一次不够：断连后到物理重连前还有残留 Echo 帧，
会把 `negotiated/seen/cap_*` 重新污染。必须在 `0x10` 建链事件再清一次，
把「新 AVDTP 会话」作为真正状态边界。

### G1b 改动
- `hook_conn_cb`：`event==0x10` 时先 `state.reset_handshake(bd)` +
  `echo_reset_on_connect`，然后再 `sdp_forge_trigger()` / 主动 Echo1 / cap_send。
- 重新编译装机：BUILD SUCCESSFUL；so 校验
  `echo_reset_on_disconnect=present`、`echo_reset_on_connect=present`、
  `echo_proactive=present`；F' 与旧 hook 字符串 absent。
- 新蓝牙进程 pid=32246，模块符号 5/5、echo_conn_installed、echo_installed 均确认。
- 日志捕获：`.cache/exp_g1b/g1b_reconnect_wait.logcat`

### 新判据
- 断连：`echo_reset_on_disconnect b=17`
- 重连：`echo_reset_on_connect a=16` 后应紧跟 `echo_proactive a=16`
- 首轮 codec：`sel=true cur=true` 或至少 `codecName:L2HC` 且无 `codec_select requested=16`
- 全程无 `Ignore calling startSession()` / `SOFTWARE_ENCODING_DATAPATH is not ready`

## 18. ★★ G1b 验证失败 —— 修 Echo1 这条路走到尽头（2026-12-11 14:45）

### 结果
用户："好了，还是扬声器"。日志：`.cache/exp_g1b/g1b_after_user_speaker.logcat`

### 决定性时间线（同一物理重连）
```
14:44:41.286  echo_reset_on_connect                  ← G1b 建链重置生效
14:44:41.286  echo_proactive a=16 b=17                ← ★ 主动 Echo1 终于发出（G1b 目的达成）
14:44:41.286  BTA_AvOpen / AVDT_CONNECT_IND_EVT
14:44:41.333  echo_cap_acked                          ← ★ 能力交换完成
14:44:41.508  codec_cb sel=false cur=false            ← ★ 首次 codec_cb 仍只有 AAC
14:44:41.714  A2dpService codecStatus: AAC(2001)
              （mCodecsLocalCapabilities 已含 L2HC 1200000 —— 本地能力在，但对端 selectable 还没）
14:44:41.964  BluetoothSettings selectable 含 L2HC    ← ★ L2HC 晚 ~456ms 才进 selectable
14:44:42.095  conn+500 sel=true cur=false
14:44:42.096  setCodecConfigPreferenceNative → codec_select requested=16
14:44:42.240  Ignore calling startSession()
14:44:42.243  codecName:L2HC                          ← 显示层终于 L2HC
14:44:42.283  SOFTWARE_ENCODING_DATAPATH is not ready ← 坏链，扬声器出声
```

### ★ 判定（推翻 G1 系列的核心假设）
- G1/G1b 的假设是：L2HC 晚进 selectable，是因为主动 Echo1 没发出去（被 `seen/negotiated` 残留挡住）。
- G1b 已把这个前提做到极致：`echo_proactive` 成功发出、`echo_cap_acked` 在 41.333 完成能力交换。
- **但首次 `codec_cb`（41.508）依然 `sel=false`，L2HC 到 41.964 才进 selectable。**
- 对比 G1 失败样本（主动 Echo1 没发）：两次首次 codec_cb 都是 `sel=false cur=false`。

⇒ **主动 Echo1 发不发、早不早，都不改变首次 codec select 锁定 AAC。**
⇒ 瓶颈不在 native Echo1 握手，而在「栈把 L2HC 加入 selectable 的速度（GET_CAP → SEP 通告 → selectable 更新，~630ms）」对上「栈首次 codec select 的时机」。这段栈路径 native echo hook 够不到。

⇒ **结论：修 Echo1 状态/主动握手这条路已到尽头，G1→G1b 证明它无效，不再沿此方向改。**


### 下一步方向（回到用户最初的直觉，待拍板）
用户最初的想法是对的：要在「首次 codec 提交/锁定」之前让 L2HC 能力块可见。真正的落点只有下面这些，且都不再是 Echo1：

| 方向 | 做法 | 风险 |
|---|---|---|
| **C：codec select barrier** | 在首次 SET_CONFIG / codec select 前，若 L2HC 探测在途但未进 selectable，短暂延迟 AAC 的锁定/提交，等 L2HC 进 selectable 再让栈选 | 侵入栈选择路径，影响所有耳机；延迟不当会连接超时；native hook 点需重新定位 |
| **B：更早触发能力通告** | 把 Echo1 提前到 ACL_CONNECTED 广播（比 AVDTP CONNECT 早数百 ms），给栈 GET_CAP→selectable 争取时间 | 需新符号；且 G1b 已证明 proactive 再早也受栈 ~630ms 延迟限制，收益存疑 |
| **D：不动栈，改 reconfig 走好路** | 让 conn+500 写偏好触发的 reconfig 在 MIUI 私有分支重建 software HAL session | 之前的 `is_aidl_enabled`/`.bss` 逃生开关实测「耳机没声、扬声器也没声」，已否决 |

- 方案 3（接受 AAC 降级）永久屏蔽，不再列为候选。
- 当前设备仍是 G1b 版本（pid=32246），实验遗留：蓝牙页/偏好里可能残留 L2HC 选择，下一轮实验前需恢复出厂或清偏好以排除污染。

## 19. ★★★ codec barrier 精确方案（用户已拍板方向 C，2026-12-11 14:50）

### 用户决定
用户在三个方向中选 C（codec select barrier），明确"做 codec barrier"。核心诉求回到用户最初的直觉：
早期识别 + 等 L2HC 能力块出现后再放行首次 codec 提交，且不做白名单。

### ★ 探查到的决定性机制（G1b 日志逐帧）
```
41.504  bta_av_ci_setconfig + bta_av_setconfig_rsp + AVDT_ConfigRsp  ← 首次 SET_CONFIG(AAC) 已发出
41.505  AVDT_DiscoverReq                          ← SET_CONFIG 之后才 discover
41.540  AVDT_GetCapReq seid=0x1
41.573  AVDT_GetCapReq seid=0x9
41.594  AVDT_GetCapReq seid=0x11
41.625  AVDT_GetCapReq seid=0x19                  ← 逐个采集对端 SEP（含 0x4C37 L2HC？）
41.713  ProcessSourceGetConfig updated_codecs:3   ← L2HC 这才进 selectable
41.714  retrieved 4 capabilities from peer
42.095  conn+500 sel=true cur=false
42.096  setCodecUserConfig → BTA_AvReconfig → Ignore startSession → not ready
```
**根因重定性**：不是栈"选"错了 codec，而是 **栈在采集对端能力之前（41.504）就用默认 AAC
提交了首次 SET_CONFIG**，L2HC SEP 采集完成（41.713）晚 209ms。SET_CONFIG 一旦提交就锁定 current，
后面 L2HC 进来只会走 reconfig 坏路。

### barrier 落点（三个候选，按优先级）
1. **【首选】hook `bta_av_ci_setconfig`（0x67fff4，`_Z19bta_av_ci_setconfighhhbh`）**
   - 这是栈向 AVDTP 提交 SET_CONFIG 的入口（41.504 那条）。
   - 在它执行前检查：对端 L2HC 能力是否已进 selectable？若"探测在途但未就绪"，
     短暂延迟本次提交（毫秒级），等 `ProcessSourceGetConfig updated_codecs` 带上 L2HC 再放行。
   - 优点：直接卡住"锁定 AAC"的动作，最接近"等能力块再提交"的语义。
2. **【备选】hook `bta_av_setconfig_rsp`（0x669358）或 `AVDT_ConfigRsp`（0xa2dd58）**
   - 更靠后，SET_CONFIG 已经在飞，延迟意义有限，仅当首选不可行时用。
3. **【不采用】hook `BtaAvCo::SelectSourceCodec`（0x6728ac）**
   - 反汇编确认它是从 peer 缓存的 codec 列表里选，非首次锁 AAC 的点，卡它无效。

### 判定"L2HC 是否就绪"的信号
- 首选：native echo 层已有按 bd 的 Link 状态（`negotiated`/`cap_acked`/L2HC SEP 0x4C37）。
  但这只证明"我们的 echo 握手完成"，不等于"栈已把 L2HC 加进 selectable"——G1b 已证 41.333 cap_acked，
  41.713 才 updated_codecs。二者差 380ms，中间是栈自己的 discover/getcap。
- ⇒ barrier 条件应是"**栈侧 discover/getcap 完成**"这一事件，而非 echo 握手。可 hook
  `bta_av_getcap_results`（0x66bcbc）记录"已完成一轮 getcap"，或直接在 `bta_av_ci_setconfig`
  里检查 peer 的 selectable codec 计数是否已含 L2HC（需反汇编确认偏移）。

### 关键风险（必须解决才能落地）
1. **死锁**：`bta_av_ci_setconfig` 运行在 BTA 线程（tid=32404），而 L2HC 进 selectable
   （`ProcessSourceGetConfig`）也在同一线程。若在该 hook 里 sleep/自旋等待，
   getcap 结果永远得不到处理 → 死锁。**因此不能同步 block 等待。**
2. **可行的非阻塞做法**：拦截首次 AAC SET_CONFIG → 暂存参数、直接返回"不提交"（或返回
   一个无害结果），让栈继续 discover/getcap；等 `bta_av_getcap_results` 检测到 L2HC 后，
   再主动用 L2HC 配置重放一次 SET_CONFIG。这等价于"把首次提交推迟到能力齐备"。
   - 但"重放 SET_CONFIG"要自己构造 bta_av 内部状态，风险高，需要精确控制块布局。
3. **影响范围**：hook 对**所有**耳机生效。必须用"仅当 echo 探测在途/刚完成 且 native 有 L2HC 槽位"
   做门控，非 L2HC 耳机（echo 不响应、无 L2HC 能力）必须原样放行、零延迟。
4. **超时兜底**：等待必须有硬超时（如 300ms），超时后放行原始 AAC 提交，绝不能让连接卡死。

## 20. ★★★ 深挖结论：native barrier 在现有 hook 框架下不可行（2026-12-11 14:55）

### 反汇编坐实（用户选"先深挖可行性"后执行）

**1. `bta_av_ci_setconfig`（0x67fff4，300B）不携带 codec content。**
函数只把 6 个入参（handle/sep_idx/err_code/category…）按字节填进一个 14 字节 BT_HDR，
`bl 0x5b8214` 发出即 `ret`。它是**对对端 SET_CONFIG 的接受响应**（日志 `AVDT_ConfigRsp
avdt_handle=2 label=3`，label=3 是对端的 label），err_code=0 表示本机接受。
⇒ **首次 SET_CONFIG 是对端（耳机）发起、本机接受的**，不是本机"选了 AAC 提交"。
⇒ 在这个点改不了 codec（这里根本没有 codec 内容），只能接受/拒绝。

**2. 真正定 current 的是 `A2dpCodecs::setCodecOtaConfig`（0x8e09f8，1096B）。**
日志 41.504 `SetCodecOtaConfig: num_sup_sinks=0, codec: AAC` —— 此刻对端 sink 能力数为 0，
栈用默认 AAC 定了 current。反汇编确认它从 `this+0x28` 的能力集读 codec 列表。

**3. 死锁 + 无法重放，双重堵死：**
- `setCodecOtaConfig` / `ProcessSourceGetConfig`（L2HC 进 selectable，41.713）同在 BTA 线程
  tid=32404。在 hook 里同步等 L2HC → 饿死产生结果的 getcap → 死锁。
- 首次 SET_CONFIG 由**对端**发起，本机只能在 `bta_av_ci_setconfig` 接受/拒绝，
  无法"暂存后重放成 L2HC"（重放需要本机主动发 SET_CONFIG，且要伪造对端 label/SEP，不可控）。
- 想让首次就是 L2HC，唯一途径是让**耳机在它发起 SET_CONFIG 前就知道 L2HC 可用**；
  但 G1b 已证明 Echo1 提前到 41.286、41.333 cap_acked，L2HC 仍到 41.713 才进 selectable，
  提前 Echo1 无效。

### 最终判定
- **barrier 在本项目现有 native hook 框架下不可行**：提交点无 codec 内容、决策点与能力采集同线程
  （死锁）、首次 SET_CONFIG 由对端发起（无法本机重放）。
- 这不是"再挖一层就能落地"的问题，而是要改 AVDTP 状态机顺序 / 对端行为，属栈级深度改造，
  风险与不可控性均显著高于已否决的 G1/is_aidl_enabled。
- G1→G1b（Echo1 握手）、C（barrier）、D（reconfig 走好路，is_aidl_enabled 已否决）三条路全部走死。
- **方案 3 永久屏蔽。** 下一步必须回到方案层重新评估，不再在死路上加码。

## 21. ★★★ 华为抓包基石数据：首次 SET_CONFIG 就是 L2HC（2026-12-11 14:56）

用户拍板"先休整、换思路"，选择先查华为参考抓包，回答基石问题：
**华为手机的首次 SET_CONFIG 是 AAC 再 reconfig，还是一次就 L2HC？**

数据源：`G:/L2HC/work/logs/huawei/bt_log/btsnoop_hci_*.log`
工具：`G:/L2HC/work/_audit3/avdtp_sep.py`、`avdtp_full.py`（地址 c0:e5:00:00:00:32）

### 决定性时序（btsnoop_hci_20261210_223346，同一副耳机）
```
01:41:30.435  Hiecho 握手开始（L2CAP ECHO，magic 3f 3f ...，华为手机主动）
01:41:30.819  AT+XSHAREWEI=4,... / AT+HUAWEIBATTERY=8,...  设备信息交换
01:41:31.239  AVDTP DISCOVER CMD                     ← 握手后才 discover
01:41:31.262  DISCOVER ACP → 4 SEPs (seid 1/9/17/25)
01:41:31.281  GET_CAP seid=1  → SBC
01:41:31.287  GET_CAP seid=9  → AAC
01:41:31.311  GET_CAP seid=17 → 36 4c = 0x4C36 (L2HC)
01:41:31.327  GET_CAP seid=25 → 37 4c = 0x4C37 (L2HC)
01:41:31.329  ★ SET_CFG CMD  ... ff 7d 02 00 00 37 4c ...  ← 首次即 L2HC(0x4C37)
01:41:31.345  SET_CFG ACP → OPEN CMD → OPEN ACP
01:41:31.386  START 链建立。全程无 RECONFIG、无 AAC→L2HC 切换。
```

### 多份抓包交叉验证（全部首次 SET_CFG = 0x4C37 L2HC）
- `20261108_201424` 23:22:15.622 `SET_CFG ... 37 4c` ✓
- `20261210_223346` 01:41:31.329 `SET_CFG ... 37 4c` ✓
- `20261210_224232` 三次连接 01:50:57 / 01:52:02 / 01:52:55 全部 `37 4c` ✓

### 与小米侧的对照（根因钉死）
| 维度 | 华为（原生支持 L2HC） | 小米 MIUI + CodecInjector（G1b 日志） |
|---|---|---|
| Hiecho 握手 | AVDTP discover **之前**完成（30.435→31.3） | 挂在 AVDTP conn_cback 上，与 discover 并行 |
| 首次 SET_CFG | getcap 之后，选 L2HC(0x4C37) | **抢在 discover/getcap 之前**，num_sup_sinks=0，默认 AAC |
| 顺序 | discover → getcap(拿到L2HC) → SET_CFG(L2HC) | SET_CFG(AAC) → discover → getcap → L2HC 晚 209ms |
| AAC→L2HC 切换 | **从不发生** | 必然发生 → reconfig → MIUI 坏分支 → 扬声器 |

### 结论（对用户基石问题的直接回答）
1. **华为首次 SET_CONFIG 就是 L2HC，从不走 reconfig。** 所以"修好 reconfig 让它可用"这条路
   （方向 D / is_aidl_enabled）本来就偏离根因——华为根本不 reconfig。
2. **正解只有一条：让首次 SET_CONFIG 就选 L2HC。** 这印证了用户最初的直觉
   （"等 L2HC 能力出来再连接"）——华为就是靠"握手在 discover 前完成 + 栈按标准顺序
   discover→getcap→SET_CFG"实现的。
3. **MIUI 栈的顺序与 AOSP/华为相反**：它先发默认 SET_CONFIG(AAC)，后采集能力。
   这是 ROM 定制行为。native barrier 拦不住（同线程死锁 + 提交点无 codec 内容，§20 已坐实）。
4. 华为能稳定，本质是"能力在 SET_CFG 之前可见"；小米修复后能力可见了但**时序倒置**。
   下一轮思路应聚焦"如何让 MIUI 在首次 setCodecOtaConfig 时就选 L2HC"，而不是
   提前 Echo1（G1b 已否决）、拦 SET_CFG（§20 已否决）、修 reconfig（华为不用）。

### 待用户拍板的三个新方向（都不在已否决的死路上）
- **A：偏好前置** —— 让 L2HC 偏好在连接**之前**就写入（而非连接后 autoSelect 写），
  看 MIUI 首次 setCodecOtaConfig 会否直接读偏好选 L2HC。需验证 num_sup_sinks=0 时
  是否读偏好。风险低、最贴近华为"首次即 L2HC"。
- **B：能力持久化** —— 让 Hiecho 握手结果写进耳机/手机配对档案，回归旧版"档案里有 L2HC
  → 首次即 L2HC"的稳定机制。
- **C：重连式升档** —— 首次落 AAC 后，主动断开重连一次让新会话首次协商 L2HC，
  绕开 reconfig（代价：切换瞬间短暂断连）。


## 22. ★ 决定性实验：关闭昨晚配对期帧后仍扬声器（2026-12-11 15:16）

### 实验设置
用户要求临时关掉昨晚 70000bf 加的配对期帧（SDP 0xFE35 注入 + msgid 1/35/17/44/45 链），
保留 Echo1 探测与 G1b reset。编译期开关 `kPairingFramesOn=false`，装机 pid=14255，
物理摘戴重连，日志 `.cache/exp_no_handshake/no_pair_frames_reconnect.logcat`。

### 决定性结果（首次 SET_CONFIG 仍是 AAC → 仍扬声器）
```
15:16:32.030 SetCodecOtaConfig num_sup_sinks=0 codec=AAC   ← 首次仍默认 AAC
15:16:32.035 codec_cb sel=false cur=false
15:16:32.057~156 AVDT_GetCapReq seid=1/9/17/25            ← 之后才 discover
15:16:32.477 selectable 才含 L2HC (priority 1200000)
15:16:32.612 conn+500 sel=true cur=false
15:16:32.615 l2hc_auto_select index=16 → codec_select requested=16
15:16:32.615 BTA_AvReconfig suspend=true                  ← 写偏好触发 reconfig
15:16:32.917 btif_av.cc:2990 Ignore calling startSession() ← MIUI 坏分支
15:16:32.920 endSession HARDWARE_OFFLOAD_ENCODING_DATAPATH
15:16:32.968 A2DP_SOFTWARE_ENCODING_DATAPATH is not ready  ← software 会话没建
15:16:32.964 setDeviceConnectedState disconnected → 扬声器
```

### 三个决定性结论
1. **耳机吐了 L2HC（selectable 里有 0x4C37，即使关掉了昨晚的配对期帧）**
   → 用户的假设成立：这副"没重置"的耳机档案里本来就有 L2HC，昨晚的包对它是冗余的。
   配对期帧只解决"重置/新耳机暴露 L2HC"，不解竞态。
2. **但首次 SET_CONFIG 仍是 AAC，且 num_sup_sinks=0** → 竞态根源与配对期帧无关。
   MIUI 栈在 discover 之前就提交默认 AAC SET_CONFIG，这是**栈固有顺序**，
   关不关握手包都一样。G1b 已证握手提前也没用，本实验再证握手关掉也没用 →
   **整个 Echo/握手轴（提前、状态、开关）彻底证伪**。
3. **扬声器坏链完全复现**（写偏好 → reconfig → Ignore startSession → software datapath not ready）
   → 说明"让 L2HC 进 selectable"从来不是充分条件；**只要首次 SET_CONFIG 锁了 AAC，
   后面任何升档动作都走 reconfig 坏路**。真正必须解决的是首次 SET_CONFIG 就选 L2HC。

### 方向收敛（华为基石数据 + 本实验共同指向）
- A 偏好前置：待验证 num_sup_sinks=0 时 MIUI 首次 setCodecOtaConfig 读不读偏好。
  **本实验提示偏好路径仍会走到写偏好→reconfig，若首次读偏好则根本不必写 → 值得验证。**
- B 能力持久化：本实验表明档案里已有 L2HC 仍首次 AAC → **档案不是充分条件**，
  持久化 alone 不足，需配合首次读偏好/选 codec。
- C 重连式升档：绕开 reconfig 的另一条路，代价是短暂断连。

### 实验善后（待用户拍板）
当前设备是实验版（配对期帧关闭）。用户决定后：
- 恢复 `kPairingFramesOn=true` 重编装机（保留昨晚修复，避免重置/新耳机退化）；或
- 若确认改用新方向，则连同 G1b reset 一起清理，回干净基准。

### 补充：优先级配置核实（用户问"优先级对不对"）
三处优先级一致，配置正确：
- native `l2hc_codec.cpp:99` 注册槽位 priority=1200000
- Java `CodecInfo` L2HC=1200000；写偏好时 `max(HIGHEST=1000000, slot)=1200000`
- 实测 selectable：L2HC 1200000 / AAC 2001 / SBC 1001 → L2HC 确实最高

但优先级**没有在首次选择时生效**，原因不是数值错，是时机：
```
32.030 SetCodecOtaConfig num_sup_sinks=0 codec=AAC
        ↑ 首次选 codec 时 selectable 里还没有 L2HC（对端 sink 能力数=0）
32.035 codec_cb sel=false cur=false   ← 印证此刻 L2HC 不在 selectable
32.477 selectable 才含 L2HC(1200000)  ← 晚 447ms
```
栈选定 current=AAC 后，**不会因"列表里后来出现更高优先级"而自动重选**。
所以 1200000 再高也救不了首次选择——它到达时选择已经结束。
唯一能让它生效的方式是让 L2HC 在首次 SET_CONFIG **之前**就进 selectable，
或在此之前把偏好写好（=方向 A 偏好前置的前提，优先级正确正是 A 成立的条件）。

## 23. ★ 根因定位：main/健康版无此问题——耳机抢跑 SET_CONFIG（2026-12-11 15:20）

用户问："main 的代码没有遇到过这种情况，是什么导致的"。对比健康样本与故障样本的
AVDTP 信令顺序，根因彻底定位。


### 健康样本（exp_direct_l2hc_healthy.logcat，直连 L2HC 有声）
```
12:48:02.508 AVDT_DiscoverReq                    ← 手机先 discover
02.524~.621 AVDT_GetCapReq seid=1/9/17/25         ← 逐个采集
02.640 SelectSourceCodec → L2HC priority:1200000  ← 选中 L2HC
02.640 bta_av_getcap_results sep_idx:16
02.641 AVDT_OpenReq seid=0x19                     ← 直接 OPEN L2HC SEP
```
**全程没有 SET_CONFIG 阶段**：手机 discover→getcap 后自己选 L2HC，直接 OPEN。

### 故障样本（本次实验 exp_no_handshake，关掉握手包仍扬声器）
```
15:16:32.030 AVDT_ConfigRsp label=1              ← 手机在回应【耳机发来的 SET_CONFIG(AAC)】
32.030 SetCodecOtaConfig num_sup_sinks=0 codec=AAC
32.030 AVDT_DiscoverReq                          ← 手机自己这才开始 discover（晚了）
32.057~.156 AVDT_GetCapReq seid=1/9/17/25
32.477 selectable 才含 L2HC
```
`AVDT_ConfigRsp` 出现在 `AVDT_DiscoverReq` **之前**，且 label=1 是耳机侧 label ——
铁证：**这次是耳机（Sink）抢先发 SET_CONFIG(AAC)，手机只是回应并把配置锁成 AAC**。

### 结论：差异不在我们的代码逻辑，而在"耳机这次有没有抢跑 SET_CONFIG"
- 健康路径：耳机不抢跑 → 手机走标准 discover→getcap→select→OPEN → 首次即 L2HC。
- 故障路径：耳机重连时抢跑 SET_CONFIG(AAC) → 配置在 discover 前锁成 AAC →
  后面 L2HC 进来只能 reconfig → MIUI 坏路 → 扬声器。
- 这解释了"main 没这情况"：main/早期稳定版里耳机走的是健康路径（不抢跑）；
  修复后某些重连时序下耳机改为抢跑 SET_CONFIG。**与握手包开关无关**（本次关掉仍抢跑），
  与优先级无关（L2HC 1200000 正确但当时不在 selectable）。

### 抢跑触发条件的待验证假设
耳机抢跑 SET_CONFIG 通常发生在：耳认为这条链路是"已建立会话的重连"，于是直接复用
上次缓存的 codec(AAC) 发 SET_CONFIG，跳过 discover。什么让它认为是重连而非全新连接
（例如 ACL 是否真的断开、耳机侧 profile 状态、上次协商残留）尚需 btsnoop 确认
（本次 151425.log 脚本未匹配到地址，待换解析器或核对地址）。

### 方向含义
- 让首次即 L2HC 的关键不是优先级、不是握手包，而是**阻止耳机抢跑 SET_CONFIG**，
  或**在耳机抢跑时拒绝它的 SET_CONFIG（回 error），迫使它走 discover→getcap→我们选 L2HC**。
- 这与 barrier 不同：不是拦本机提交，而是拦"本机接受耳机 SET_CONFIG"这个动作
  （AVDT_ConfigRsp 处），落点更靠前、更可控。待用户拍板是否深入。

## 24. 为什么耳机会抢跑 SET_CONFIG(AAC)（2026-12-11 15:25）

### 铁证（两样本对比）
| 信令 | 健康样本(12:48) | 故障样本(15:16) |
|---|---|---|
| AVDT_SetConfigReq（手机发命令） | 0 | 0 |
| AVDT_ConfigRsp（手机回应收到的 SET_CONFIG） | **0** | **1**（label=1，早于 DiscoverReq） |
| 流程 | Discover→GetCap→选L2HC→OPEN | ConfigRsp(AAC)→Discover→GetCap→L2HC晚→reconfig |

结论：手机从未主动发 SET_CONFIG；故障样本里那条 `AVDT_ConfigRsp label=1`
是手机**回应耳机发来的 SET_CONFIG(AAC)**。AOSP 里 AVDT_ConfigRsp 只在收到对端
SET_CONFIG 命令时调用。所以 SET_CONFIG 是耳机发起的。

### 为什么是耳机发起（协议层机制）
1. 这次 AVDTP 信令连接是**耳机发起**、手机做 ACP：日志 31.862
   `AVDT_CONNECT_IND_EVT` + `AV event=ACP_CONNECT`。健康样本这里也一样（对端发起）。
2. 关键差别在于耳机的**会话状态**：健康时耳机把这次当"全新连接" → 不发 SET_CONFIG，
   等手机 Discover→GetCap→选 codec。故障时耳机把这次当"**已有重连/快速重连**"
   → 直接复用上次成功协商的 codec(AAC) 发 SET_CONFIG 要求恢复，跳过 discover。
3. 为什么上次缓存是 AAC：12-10 恢复出厂抹掉小米档案的 L2HC 标志后，那段时间
   连接落在 AAC；昨晚修复只恢复了"能力暴露"（selectable 里有 4C37），
   没有回写耳机的会话缓存。于是耳机重连时仍用缓存 AAC 抢跑 SET_CONFIG。

### 抢跑的本质
耳机有两份独立状态：
- 能力档案（SEP 列表）：决定 GetCap 时有没有 4C37 → 已恢复（有 L2HC）
- 会话缓存（上次协商的 codec）：决定重连时抢跑 SET_CONFIG 用哪个 → 仍是 AAC

修复只动了前者，没动后者。只要耳机认为"这条链路是重连"，就会用后者抢跑。

### 方向含义（不变，进一步坐实）
正解仍是"拦耳机抢跑"：在本机接受 SET_CONFIG 的点（AVDT_ConfigRsp /
bta_av_config_ind）对耳机的 SET_CONFIG 回 error（REJECT），迫使耳机走标准
Discover→GetCap→我们选 L2HC。落点比 barrier 更靠前、更可控。

## 25. ★ btsnoop 字节铁证：抢跑 SET_CONFIG 的 codec content = AAC（2026-12-11 15:30）

### 证据来源
- 设备滚动 btsnoop：`/data/misc/bluetooth/logs/btsnoop_hci_20261211_151425.log`
- 用 `adb exec-out cat`（二进制安全，避免 Git Bash CRLF 破坏）拉到
  `.cache/exp_no_handshake/151425.bin`（incl 长度校验正常，linktype=1002 H4）
- 解析器：`G:/L2HC/work/_audit3/avdtp_full.py`（地址 c0:e5:79:96:5d:32）
  + 自写 `.cache/exp_no_handshake/verify_dir.py`（用 HCI flag 原文判收发方向）
- 注：这份滚动 btsnoop 覆盖多段会话，抓到的是**同类抢跑会话**（绝对 18:24:13 段），
  不是 15:16 那一秒；但行为模式与 logcat 判据（ConfigRsp 早于 DiscoverReq、AAC→reconfig）
  完全一致，codec content 是字节级铁证。

### 方向判据（已修正一次误判）
- HCI flags bit0：**1 = received by host = 空中进来 = 耳机→手机**；0 = sent by host = 手机→耳机。
- AVDTP msg_type 在这份抓包是字节头低2位（0x10/0x12 = CMD，0x60/0x62 = ACP），
  之前用高2位解析导致 CMD/RJT 混乱，已弃用；方向一律以 HCI flag 为准。

### 两条 SET_CONFIG 的原始字节与精确解码
**1) 耳机抢发 @相对125.009s（flag=1，耳机→手机，cid=004c）**
```
raw = 08 24 01 00 07 08 00 02 80 01 04 83 82 70
  acp_seid=2  int_seid=9
  cat=0x01 (MEDIA_TRANSPORT) len=0
  cat=0x07 (MEDIA_CODEC): media_type=0x00  codec_type=0x02 -> AAC
  codec_info = 80 01 04 83 82 70
```
**→ 抢跑的 codec content 确凿是 AAC（codec_type 0x02）。**

**2) 手机随后发 @相对125.687s（flag=0，手机→耳机，cid=0105，晚 678ms）**
```
raw = 64 24 01 00 07 0c 00 ff 7d 02 00 00 37 4c 02 04 01 60
  acp_seid=25(0x19)  int_seid=9
  cat=0x01 len=0
  cat=0x07 (MEDIA_CODEC): media_type=0x00  codec_type=0xff VENDOR
  vendor_id=0x0000027d  codec_id=0x4c37 -> L2HC
  codec_info = 7d 02 00 00 37 4c 02 04 01 60
```
`codec_id=0x4c37` 与华为抓包 GET_CAP 里的 `37 4c`(LE) 完全一致 → 确认 L2HC。

### 完整抢跑时序（AVDTP 信令，两条独立 L2CAP cid）
```
124.858 耳机→手机  DISCOVER CMD          ← 耳机是 INT，先 discover
124.858 手机→耳机  DISCOVER CMD
124.882~124.995 耳机→手机 GET_CAP CMD ×8  ← 耳机连续探测手机能力
125.009 耳机→手机  SET_CFG CMD (AAC)      ★ 抢跑：用 AAC 抢先锁定
125.009 手机→耳机  SET_CFG ACP            ← 手机接受 AAC
125.009 手机→耳机  DISCOVER CMD           ← 手机这才开始自己的 discover
125.025 耳机→手机  OPEN CMD
125.026 手机→耳机  OPEN ACP               ← AAC 链路已建立
125.687 手机→耳机  SET_CFG CMD (L2HC)     ★ 晚 678ms，autoSelect 发起 reconfig
125.846 耳机→手机  SET_CFG ACP            ← 耳机接受 L2HC
125.847 手机→耳机  OPEN CMD               ← 二次 OPEN（reconfig 坏路）
125.865 耳机→手机  OPEN ACP
```
对应 logcat：`codec_select requested=16 → BTA_AvReconfig → Ignore calling startSession()
→ SOFTWARE_ENCODING_DATAPATH is not ready → 扬声器`。

### 修正 §23/§24 的一处错误
§23/§24 写"手机从未主动发 SET_CONFIG"——**错**。btsnoop 铁证：手机在 125.687
明确发了 SET_CONFIG(L2HC)。准确模型是"**两次 SET_CONFIG**"：
- 第 1 次（125.009）：**耳机抢发 AAC** → 手机 ACP → 先建 AAC 链路；
- 第 2 次（125.687）：手机 autoSelect 看到 L2HC 进 selectable → **reconfig 到 L2HC**
  → 踩 MIUI 坏路 → 扬声器。

华为对比：全程**只有 1 次 SET_CONFIG(L2HC)**（31.329），无抢跑、无 reconfig。

### 结论
抢跑的 codec content 字节级确证 = **AAC（codec_type 0x02，cinfo `80 01 04 83 82 70`）**。
耳机在 discover/getcap 后立即用 AAC 发 SET_CONFIG 抢先锁定，手机 678ms 后才用 L2HC
做 reconfig——这就是"首次 AAC → reconfig → 扬声器"的字节级根因。
正解仍是让首次 SET_CONFIG 就是 L2HC（拦耳机抢跑 AAC，或迫使走标准 discover→getcap→选 L2HC）。

## 26. 为什么耳机会抢跑 AAC（2026-12-11 15:35）

### 前提坐实：方向没判反
用 HCI 包类型交叉验证 btsnoop flag 定义：
```
kind=0x01 HCI_CMD (host->ctrl): flag=0  ×869     → flag=0 = 主机写出 = 手机发往耳机
kind=0x04 HCI_EVENT(ctrl->host): flag=1  ×14430  → flag=1 = 主机读入 = 耳机发往手机
```
结论：`@125.009 flag=1 SET_CFG(AAC)` 确为**耳机发来**；`@125.687 flag=0 SET_CFG(L2HC)` 确为**手机发出**。
"耳机抢跑 AAC"成立，不是方向误判。

### 为什么是耳机主导（AVDTP 角色层）
标准 A2DP 里手机是 SRC / INT，由手机主导 discover→getcap→SET_CONFIG。
但这次物理重连是**耳机先发起 AVDTP 信令连接**（日志 `AVDT_CONNECT_IND_EVT` + `ACP_CONNECT`，
手机是 ACP）。谁抢到 INT 角色，谁先发 SET_CONFIG、谁先定 codec —— 耳机抢到了 INT，
于是由耳机在 discover/getcap 后立刻提交 SET_CONFIG。

### 为什么耳机选 AAC 而不是 L2HC（关键）
抓包事实：耳机在 14ms 内完成 DISCOVER + 8 次 GET_CAP（124.882~124.995），
手机回的能力里**明明有完整的 L2HC SEP**：
```
GET_CAP seid=0x24 → ACP: 01 00 07 0c 00 ff 7d 02 00 00 37 4c 02 04 01 60
                          MEDIA_CODEC / VENDOR vid=0x27d / codec_id=0x4c37 (L2HC，能力块完整)
```
但耳机仍于 125.009 选了 **AAC SEP**（目标 seid=2，其 GET_CAP = codec_type 0x02）发 SET_CONFIG。
→ 不是"看不到 L2HC"，而是"**看到了仍选 AAC**"。

最合理解释：耳机侧按设备缓存了上次协商成功的 codec（会话级缓存）。
12-10 恢复出厂抹掉小米档案 L2HC 标志后，那段时间连接落在 AAC，
耳机把"这台手机 = AAC"写进缓存；重连时优先复用缓存的 AAC SEP，跳过 L2HC。
配合昨晚修复的性质：L2HC 能力是连接期靠 Echo 握手**动态诱导**的，
耳机档案/会话缓存里"小米 = AAC"没有被改写成 L2HC，所以重连仍复用 AAC。

### 对比：华为 / 旧版为什么不抢跑
- 华为：原生静态注册 L2HC SEP，耳机第一次 discover 就看到"这家持久支持 L2HC"，直接选 L2HC。
- 旧版小米：靠耳机档案里的 L2HC 静态标志，行为等价（100% L2HC、0 竞态）。
- 昨晚修复后：L2HC 变成动态诱导，耳机侧缓存仍是 AAC → 重连复用 AAC → 抢跑。

### 诚实标注证据强度
- 铁证：耳机发起 AVDTP、耳机发 SET_CONFIG(AAC)、GET_CAP 里有完整 L2HC 仍选 AAC。
- 强推断（无直接字节证据，耳机固件内部状态读不到）："会话缓存 = AAC"是驱动选择的直接原因。
  要 100% 坐实需读耳机私有状态或做对照实验（清缓存后再连是否改选 L2HC）。

### 对修复方向的意义
根子仍是"首次 SET_CONFIG 必须是 L2HC"；抢跑只是它在新条件下的表现形式。三条候选：
1. 让耳机改选 L2HC：把 L2HC 写进耳机档案/会话缓存（配对期宣告 37 01 01 = hdl2hc/MBB 路径，
   之前判"没用"只因日志里没跑过，未真正测过）。
2. 夺回 INT 角色：让手机主导 SET_CONFIG（需查为何这次耳机抢到 INT）。
3. 拒绝耳机的 AAC SET_CONFIG：在 AVDT_ConfigRsp 回 error，迫使走 getcap→选 L2HC。

## 27. 能力盘点：清/写耳机侧缓存（2026-12-11 15:40）

用户问「我们现在有清耳机缓存、写耳机缓存的能力吗」。逐项核查源码后的结论：**两种都没有**。

### 清耳机缓存（耳机侧会话缓存 / 档案）——无
- 全项目（CodecInjector + l2hc-mbb）搜 `clear/erase/factory reset/removeBond/forget` 类命令：零命中。
- 之前那次「恢复出厂抹掉小米档案 L2HC 标志」是**用户在耳机上物理操作**，不是模块能力。
- 代码里所有 `reset()`（l2hc_interface / echo state / packet / bitrate）都是**本机内存状态**复位，
  与耳机侧存储无关。

### 写耳机缓存——严格说也没有，只有「写手机侧」和「临时诱导」
| 手段 | 写到哪 | 是否改耳机会话缓存 |
|---|---|---|
| `sdp_forge`（0xFE35 注入） | **手机侧** SDP 数据库 | 否 |
| `L2hcFeature` 的 SharedPreferences / `setCodecConfigPreference` | **手机侧**偏好 + 框架层 codec 偏好 | 否（且是 reconfig 坏路触发点） |
| 昨晚 70000bf 的配对期帧（msgid 1/35/17/44/45 + SDP） | 连接期**动态诱导**耳机吐 L2HC SEP | 否——只改「能力档案(SEP 列表)」，不改「上次协商 codec 的会话缓存」 |

### 唯一「向耳机宣告 L2HC」的东西：老项目 l2hc-mbb 的 B3 帧，但从未跑过
- `MbbCore.HUAWEI_B3_L2HC_HEX` / `HUAWEI_B3_L2HC_FULL_HEX`（含 `37 01 01`，宣告 codec 0x4C37）确实存在。
- 但 `huaweiInitFramesL2hc()` / 这两个常量**全项目零调用点**——只有定义，没有发送路径。
- 该模块是**手动广播触发的 SPP 发包器**（`MbbReceiver` 收到 `ACTION_EXEC` 才发），
  不是配对期自动执行；TODO §P2 记它「仍 enabled 且 scope 含蓝牙进程，与新模块并存」。
- 关键：B3 宣告的是「本机支持 L2HC」这一**能力**，从注释看目的是「让耳机在 AVDTP 多暴露一个
  L2HC 能力块」——仍属能力层，不是会话缓存层。即便跑起来也未必改写「上次协商 codec」。

### 为什么这个区分致命（死循环）
- 耳机的「上次协商 codec」缓存只有在**一次 SET_CONFIG 成功协商成 L2HC** 后才会被耳机自己刷新。
- 但耳机重连时按旧缓存（AAC）抢跑 SET_CONFIG → 协商成 AAC → 缓存继续是 AAC。
- 宣告能力（B3 / SDP forge / 握手帧）改的是 SEP 列表，改不了会话缓存 → 打不破这个循环。
- ⇒ 想清/写耳机会话缓存，手机侧没有直接接口；只能通过「让首次 SET_CONFIG 就是 L2HC」间接刷新，
  这又回到抢跑 SET_CONFIG 的正解问题上。

## 28. 重置前默认 L2HC / 重置后掉 AAC —— 与老项目的因果（2026-12-11 15:45）

用户问：「为什么之前耳机默认走 L2HC，重置后却走 AAC，可能和老项目有关」。核查源码+12-10 历史后确认：**直接相关**。

### 决定性事实（12-10 memory line 264-268，用户当时已验证）
- 耳机侧按「每设备档案」决定暴露哪些 SEP，不看当次协商。
- 10:30 恢复出厂**前**：小米档案里有 L2HC 标志 → 耳机通告 4 SEP（含 4C37）→ **100% L2HC，0 竞态**。
  注意那次 Hiecho 对话里 svc=9（msgid 35）出现 **0 次** —— 握手根本没跑，纯靠档案。
- 11:30 恢复出厂**后**：档案被抹，重新配对建的新档案**没有 L2HC 标志** → 只 3 SEP → 掉 AAC。
  而 Hiecho 对话内容与 10:30 几乎一致 → 差异不在握手，在档案。

### 这份 L2HC 档案标志最初是谁写进去的 —— 老项目/华为，不是 CodecInjector
- 华为手机侧会宣告 0x4C37（12-10 华为抓包：恢复出厂后华为那条档案仍有 L2HC）。
  宣告落点 = MBB B3 帧的 `37 01 01`（`l2hc-mbb` 的 `HUAWEI_B3_L2HC_HEX`）。
- 老项目 `l2hc-android17` native（hiecho.c/sdp_hw.c）做的是**连接期** Echo1 交换（设 negAudioCap=1），
  conf 里 `advertise_l2hc=0` —— native 端**不做配对期宣告**。
- CodecInjector 从 11-30 起跑，只移植了连接期握手，**从没跑过配对期 B3 宣告**（见 §27：B3 帧零调用点）。

### 因果链（回答用户）
```
早期这副耳机的小米档案里有 L2HC 标志
  ← 来源：华为手机配对宣告 / 老项目生态期写入（非 CodecInjector）
  → 每次连接耳机直接吐 4C37 → 首次 SET_CONFIG 就是 L2HC → 100% 稳定、0 竞态
11:30 恢复出厂抹掉这条档案
  → 新档案无 L2HC 标志 → 耳机不吐 4C37 → 掉 AAC
昨晚 70000bf 修复：补回的是「连接期动态诱导握手」(msgid 35 + SDP 0xFE35)
  → 能让耳机吐 4C37 了，但这是每次连接现诱导，不是档案里的静态标志
  → L2HC 晚到 209ms → 首次 SET_CONFIG 仍抢跑 AAC → 竞态扬声器
```


### 关键结论
1. **「重置前 100% L2HC」靠的是耳机档案里的静态 L2HC 标志，不是握手，也不是 CodecInjector。**
   证据：10:30 那次握手 msgid35 = 0 次照样 L2HC。
2. **重置抹掉的就是这份标志**；恢复出厂后华为能 L2HC 而小米不能，差异也在这一份档案。
3. **昨晚修复补的是"动态诱导"，没补"静态档案标志"** —— 所以恢复能力了，但恢复不到旧的稳定度（晚 209ms 竞态）。
4. 因此「重置→AAC」和「修复后→竞态」是同一枚硬币两面：都源于**耳机档案里那份 L2HC 静态标志丢失且未被重写**。
   谁写回去？只有配对期宣告（MBB B3 `37 01 01`）—— 而这条路 CodecInjector 从没走通（§27）。

### 方向含义（收窄到一条）
- 要根治，必须把 L2HC 静态标志**写回耳机档案**（配对期宣告 B3），回到旧版「档案有标志→首条 SET_CONFIG 即 L2HC→0 竞态」。
- 光靠连接期诱导（现在这条路）永远慢一拍，堵不住抢跑。
- 待验证前提：B3 宣告是否真能让耳机把标志写进档案（12-10 判"没用"只因没跑过该动作，未真正测）。

## 29. ★★ 关键修正：不是"缓存有无"，是「两条 AVDTP 连接各发一次 SET_CONFIG」（2026-12-11 15:50）

用户质疑（很尖锐）：现在也能 L2HC 握手、耳机里也有本机 L2HC 缓存，为什么还是
「连接→AAC→L2HC」而不是像重置前「连接即 L2HC」？重看 btsnoop + 方向判定后，
确认用户说得对——**之前"缓存丢失/会话缓存 AAC"的模型不够准确，真正现象是两条连接**。

### 决定性证据：同一时刻有两条 AVDTP 信令 channel，各发各的 SET_CONFIG
健康会话（18:22，连接即 L2HC，只有一套）：
```
cid=0102(HOST->EAR) DISCOVER → SET_CFG(L2HC 4c37) → OPEN
cid=0046(EAR->HOST) 只有 ACP 应答，从不主动发 SET_CFG
```
故障会话（18:24，连接→AAC→L2HC，两套并行）：
```
cid=004c(EAR->HOST) 13.400 SET_CFG(AAC 02)  ← 耳机在自己的 channel 上发 AAC
cid=0105(HOST->EAR) 13.400 只是 ACP 应答这条 AAC
cid=0105(HOST->EAR) 14.078 SET_CFG(L2HC 4c37) ← 手机在自己的 channel 上晚 678ms 发 L2HC
```
方向用 HCI flag 坐实（HOST->EAR flag=0 / EAR->HOST flag=1，已用 HCI_CMD/EVENT 交叉验证）。

### 重大概念修正
1. **不是"谁抢跑谁发的 SET_CONFIG"**：两条 SET_CONFIG 分别在**两条独立的 L2CAP channel** 上，
   是**两个设备各自作为 INT 发起的 AVDTP 连接**：
   - 耳机 INT 的连接（cid=004c）：耳机发 AAC SET_CFG，手机是 ACP（被动接受）
   - 手机 INT 的连接（cid=0105）：手机发 L2HC SET_CFG，耳机是 ACP
2. 健康时**只有手机那条连接**在跑（cid=0102 发 L2HC），耳机那条（cid=0046）全程只 ACP，
   不主动发 SET_CFG → 单一 L2HC 配置 → 连接即 L2HC、0 竞态。
3. 故障时**耳机额外建了一条连接并先发 AAC SET_CFG**，手机接受了它（ACP），
   于是先出现 AAC；手机自己的 L2HC 连接晚 678ms → 变成"AAC 后切 L2HC"。
4. **耳机缓存的不是"上次 codec = AAC"那么简单**：它确实有本机 L2HC 缓存（cid=004c 的
   DISCOVER ACP 里也带了 L2HC SEP），但它仍先在**自己发起的连接**上用 AAC 抢跑。

### 对用户质疑的回答（用户是对的）
用户说「现在我们也能 L2HC 握手、耳机内也有本机 L2HC 缓存，为什么还是连接-AAC-L2HC」。
答案：**问题不在"有没有 L2HC 能力/缓存"，而在"出现了两条 AVDTP 连接、两条 SET_CONFIG"**。
健康时只有手机那条连接且首次即 L2HC；故障时多出耳机发起的那条 AAC 连接抢跑。
"缓存有无"解释不了这个——用户在这一点上是对的，之前的"缓存丢失"模型过于粗糙。

### 方向含义（进一步收窄）
正解 = **阻止耳机的第二条 AVDTP 连接 / AAC SET_CONFIG 抢跑**，让只有手机那条 L2HC 连接生效
（像健康会话那样）。具体落点：本机收到 EAR->HOST 的 SET_CFG CMD(AAC) 时如何处置，
或抑制耳机侧 INT 的那条 AVDTP 信令连接建立。落点待定，需重看 §20 barrier 结论（拦本机提交不可行，
但拦"接受对端 SET_CONFIG"是可行的不同路径）。

## 30. ★★★★ 决定性对照：main 干净包断连重连也复现 —— bug 与 fix 握手代码无关，且"切换早晚"不是主因（2026-12-11 16:20）

这是本轮（16:00-16:20）一系列 A/B 装机实验的最终结论，推翻了 16:10 与 16:14 两个中间判断。

### 实验设计
用户要求：留档 fix 工作区 → 切 main 打干净包对比 → 回切 fix（握手包保持关闭）→ 回滚 main 自测。
四组状态都做了真机装机 + 用户实听 + 日志抓取，蓝牙 pid 随每次重启变化（938→7554→11938）。

### 三组对照实验与结果

| # | 版本 | 场景 | 结果 | 首次 codec | 切 L2HC 时机 |
|---|------|------|------|-----------|-------------|
| 1 | main 干净包(cc06385) | 蓝牙重启自动回连 | 耳机有声 ✅ | L2HC | 首次即 L2HC，无 reconfig |
| 2 | fix(握手包关, Echo1+G1b 保留) | 蓝牙重启自动回连 | 耳机有声 ✅ | L2HC | 首次即 L2HC，无抢跑 |
| 3 | fix(握手包关) | 用户「取消连接→再点连接」 | 扬声器 ❌ | AAC | conn+500（0.5s） |
| 4 | main 干净包 | 用户「取消连接→再点连接」 | 扬声器 ❌ | AAC | conn+3500（3.5s） |

说明：场景 1/2（冷启动自动回连）都健康；场景 3/4（断连重连）都坏。

### 场景 4 的坏链逐行日志（main 包，pid=11938，最干净证据）
```
16:19:10.204 ProcessSetConfig status:0 → bta_av_ci_setconfig avdt_handle=2 → AVDT_ConfigRsp avdt_handle=2
               ← 对端(耳机)发起 SET_CONFIG，手机只被动回应；与 §25/§29 的 EAR->HOST AAC SET_CFG 同一现象
16:19:10.307 / 10.779  SetActivePeer: codec = name: AAC     ← 首次落 AAC
16:19:10.207 autosel sel=false cur=false
16:19:10.778 autosel conn+500 sel=true cur=false
16:19:13.778 autosel conn+3500 sel=true cur=false
16:19:13.780 SelectSourceCodec → BTA_AvReconfig sep_info_idx=3
16:19:13.804 AVDT_ConnectReq → OpenReq
16:19:13.887 Reconfig done - Ignore calling startSession()   ← MIUI btif_av.cc:2990
16:19:13.937 A2DP_SOFTWARE_ENCODING_DATAPATH is not ready     ← datapath 没起来 → 扬声器
```
fix 包场景 3（16:14，pid=7554）逐行同构，只是切 L2HC 在 conn+500。

### 结论一：bug 与 fix 分支代码无关（推翻 16:10 判断）
main 干净包（无 `kPairingFramesOn` / G1b reset / `sdp_forge` / cap/desc/audiocap 任何 fix 代码）
在断连重连下完整复现同一坏链。**该 AAC 抢跑 + 扬声器是 ROM/耳机侧原生行为**，
不是 fix 分支移植的握手/配对帧引入的。关配对帧、Echo1 主动探测、G1b reset 全部与这条坏链无关。
（16:10 说"fix 代码额外影响耳机状态"、16:14 说"fix 与 main 一致"均为中间误判，以此处为准。）

### 结论二："L2HC 晚于 AAC"不是主因（推翻此前核心假设）
关键对比：fix 版 0.5s 就切 L2HC（场景 3）**失败**，main 版 3.5s 才切（场景 4）**也失败**。
**切得早切得晚都扬声器。** 所以病根不是"L2HC 到达太晚"这个时间轴问题，而是：

> 只要首次 AAC SET_CONFIG 被接受、链路进入 AAC → 后续任何 `reconfig → L2HC` 都会撞上
> MIUI `btif_av.cc:2990 Ignore calling startSession()`，software datapath 永远起不来，
> 音频路由回落扬声器。这与 reconfig 发生在 0.5s 还是 3.5s 无关。

这解释了为什么此前所有实验全部无效——提前 Echo1（§18/G1b）、改 settle（F'）、
关配对帧，本质都在"加速 L2HC 到达"这根错误轴上使劲。

### 方向含义：从"加速切换"收敛到"首次配置协商"
正解不再是"让 L2HC 更早到达"，而是二选一：
1. **让第一次 SET_CONFIG 就是 L2HC**（华为标准路径：握手→DISCOVER→GET_CAP(L2HC)→首次 SET_CFG=L2HC，
   见 §21），从源头不进入 AAC 分支，就没有 reconfig；或
2. **阻止耳机侧那条 AAC SET_CONFIG 被本机接受**（§29 的 EAR->HOST 那条，日志里 `avdt_handle=2`），
   让耳机发起的连接失效、只见手机那条 L2HC 连接。

注意场景 1/2（冷启动）健康而场景 3/4（断连重连）坏，说明抢跑是**场景/时序相关、非必现**：
断连重连时耳机侧会重新抢建 AAC 连接，冷启动自动回连时不会。定位时要能稳定复现场景 3/4。

未实施，等用户拍板。相关落点需回看 §20（拦本机提交 `setCodecOtaConfig` 与 BTA 同线程会死锁，不可行；
但拦"接受对端 SET_CONFIG"是不同路径）。

---

## 31. 方案①研究报告：让首次 SET_CONFIG 就是 L2HC（2026-12-11 16:25）

用户拍板：当前在 fix 分支（20f89ac，握手包仍关），研究 §30 方向①"让第一次 SET_CONFIG 就是 L2HC，
华为标准路径，从源头不进 AAC 分支"。本节只研究落盘，不改代码、不装机。

### 一、华为"首次即 L2HC"的完整前提链（还原自 §21 抓包 + 老项目 hiecho.c）
```
1) ACL 连上后 30ms，华为 Java 层 HwHiechoServiceEx 主动发 4 条 Hiecho 请求（native 够不到的层）
2) 耳机回 Echo1 audio-SDP 请求（svc 9）；手机应答并设 negAudioCap=1
   ← hiecho.c 注释逐字："negAudioCap is what later lets A2DP consider L2HC at all"
3) negAudioCap 置位后，耳机才在 GET_CAP 里通告 L2HC SEP（4C36/4C37）
4) 手机是 A2DP 的 SRC/INT，主导 discover → getcap(拿到 L2HC) → SET_CFG(L2HC)
5) 全程只有 1 次 SET_CONFIG，无 reconfig、无 AAC 分支
```
核心两条：**能力在 SET_CONFIG 之前可见** + **手机握有 INT 角色主导 SET_CONFIG**。

### 二、小米侧差距（逐条对照，定位真正卡点）
| 前提 | 华为 | 小米 fix/main（断连重连） | 差距 |
|---|---|---|---|
| Echo1 握手 / negAudioCap | ACL 后早完成 | 已能做到（G1b cap_acked，§18） | 已补齐 |
| 耳机 GET_CAP 里含 L2HC | 有 | **有**（§26 铁证：手机应答里有完整 4C37 能力块） | 已补齐 |
| 手机握 INT 角色 | 手机是 SRC/INT | **耳机抢到 INT**（§25/§26 btsnoop flag 坐实） | ★ 核心差距 |
| 首次 SET_CONFIG 发起方 | 手机发 L2HC | **耳机发 AAC**（avdt_handle=2，抢在 discover 前） | ★ 核心差距 |
| SET_CONFIG 次数 | 1 次 | 2 次（耳机 AAC + 手机 678ms 后 L2HC reconfig） | 后果 |

⇒ **关键结论：能力可见性这一层小米已经补齐了（G1b/§26），华为路径的前 3 条不再卡。
真正卡的是第 4 条——INT 角色被耳机抢走，首次 SET_CONFIG 由耳机用 AAC 发出。**

### 三、可改落点评估（方案①的三条子路径）
**子路径 A：夺回 INT 角色，让手机主导首次 SET_CONFIG**
- 做法：让手机在耳机发 SET_CONFIG 之前先发 DISCOVER → GET_CAP → 自己选 L2HC → SET_CFG。
- 障碍：INT 角色由 AVDTP 建链先后决定，物理重连时耳机先建链（§26）。要抢回来需在 AVDTP CONNECT 之前
  主动 push 手机的 discover，但 §14 已证 L2HC 进 selectable 比首次 codec 提交晚 ~209ms，
  即便抢到 INT，最早也只能在 getcap 之后选 L2HC——这一点华为同样如此，可行。
- 风险：AVDTP 同时建链的角色冲突处理由栈定，hook 点未定位；抢输仍是耳机 INT。证据强度：推断。

**子路径 B：拒绝耳机的 AAC SET_CONFIG，迫使走标准路径（§23 line 812 已提出，未实施）**
- 做法：耳机发来 SET_CFG(AAC) 时，在 `bta_av_ci_setconfig`（0x67fff4，§20 反汇编）把 err_code 置非 0
  回 error，拒绝这次配置。耳机收不到 ACP-accept，理论上会退回 discover/getcap 流程，
  手机再按标准顺序选 L2HC 发 SET_CFG——等价于"逼出华为路径"。
- §20 明确此函数就在"接受/拒绝"的开关位（err_code=0 接受），无需 codec content，**这是唯一落点清晰、
  可改的钩子**。
- 风险（必须实测）：① 拒绝后耳机是否真的退回标准协商，还是重试 AAC / 断链 / 卡死——未知，无抓包证据；
  ② 门控：必须对非 L2HC 耳机零影响（仅当"本机有 L2HC 槽位 + echo 探测在途/刚完成 + 对端 SET_CFG 是 AAC"时拒绝）；
  ③ 拒绝动作会不会触发 MIUI 另一条私有分支。证据强度：落点确凿（反汇编），效果待验证。

**子路径 C：把 L2HC 静态标志写回耳机档案（配对期 B3 宣告 37 01 01）**
- §28 判定这是一劳永逸的正解（回到重置前 100% L2HC）；但 §27 确认 B3 帧在 l2hc-mbb 里零调用点，
  且属 SPP 手动广播发包器，非配对期自动执行；宣告的是"能力层"，按 §26/§27 死循环分析未必改会话缓存。
- 结论：**方向对但工程量最大、最不确定**，且与"本次断连重连场景"不是同一时间尺度（档案是配对期写的）。

### 四、推荐与理由
- **首选验证子路径 B（拒绝耳机 AAC SET_CONFIG）**：它是三条里唯一"落点已由反汇编坐实、改动最小"的，
  且直接对治 §30 的新结论（首次 AAC 被接受才进坏路）。先用一次受控实验回答"拒绝后耳机会不会退回标准协商"——
  这是整个子路径成立与否的唯一未知数，且无需大改。
- 若 B 实测证明耳机不退让（重试 AAC/断链），再退而评估 A（抢 INT），最后才是 C（档案，长周期）。
- 方案 3（接受 AAC 降级）**永久屏蔽**，不在选项内。

### 五、下一步实验设计（待用户拍板后执行）
1. 在 fix 分支加一个**可回滚实验开关**（仿 `kPairingFramesOn`），门控条件严格：
   本机注册了 L2HC 槽位 && 该 bd 的 echo 探测在途/已 ack && 对端 SET_CFG 的 codec_type==AAC(0x02)。
2. 在 `bta_av_ci_setconfig` 的 replacement 里，命中门控时把 err_code 改为非 0（如 0x01 invalid capabilities）。
3. 装机，重复"取消连接→点连接"复现场景，抓 btsnoop + logcat，回答三个问题：
   - 耳机收到 error 后是否退回 DISCOVER/GET_CAP？
   - 手机是否发起 L2HC SET_CFG？
   - 是否耳机有声、无 reconfig、无 `Ignore calling startSession`？
4. 无论成败都留 bandog：关掉开关即回到当前行为。实验结论回填本节。

未实施，等用户拍板。

## 32. 子路径 B 受控实验方案（拒绝耳机 AAC SET_CONFIG）——用户已拍板"试试"

用户拍板执行 §31 子路径 B。本节先落方案（遵守"先落盘、不自顾动手"），随后按此实现装机。
本节只动协议栈 hook，不改 autoSelect / 偏好 / 握手包开关（保持 kPairingFramesOn=false）。
方案 3（接受 AAC 降级）永久屏蔽，不在选项内。

### 32.1 ★ 落点反汇编确证（真机 so 交叉验证，2026-12-11 16:40）
- 符号 `_Z19bta_av_ci_setconfig`（mangled，5 参数 hhhbh = uint8,uint8,uint8,bool,uint8）。
- 反汇编（旧 so 0x67fff4，签名/逻辑与真机一致）逐参数映射：
  ```
  w0=arg0 → BT_HDR[6..7]  (bta_av_handle)
  w1=arg1 → tst 决定 cinc：arg1==0→0x1212(accept)；arg1!=0→0x1213(reject)
           且 strb 到 BT_HDR[9]（err_code 带给对端）
  w2=arg2 → BT_HDR[0xa]
  w3=arg3(bool) → and #1 → BT_HDR[0xb]
  w4=arg4 → BT_HDR[0xc]
  bl 0x5b8214 → 发出 AVDTP SET_CONFIG_RSP
  ```
- ★ **arg1 就是 accept/reject 开关（err_code）**：0=接受，非0=拒绝。纠正 §31 的模糊表述，
  落点不需要 codec content，只需改 arg1 一位。
- 真机日志佐证（16:19:10.204）：`bta_av_ci_setconfig: ... err_code=0 ... avdt_handle=2`，err_code 即 arg1。
- 真机 so（MD5 b919e4b0…，16.37MB）与旧 so（3ca4c559…）不同，故用 mangled name 运行时解析，不硬编码地址。

### 32.2 实现落点（最小改动，复用原函数）
- 在 codec-l2hc echo hook 新增 `_Z19bta_av_ci_setconfighhhbh` 的 hook（与 conn_cback 同层）。
- replacement 签名 `void(uint8,uint8,uint8,bool,uint8)`：命中门控时把 **arg1 改成非0（0x01）**，
  再原样调用 original（原函数负责组包回 error）。不改 codec content / selectable / autoSelect。
- 该回调是 ACP 对**对端主动** SET_CONFIG 的回应路径，不影响本机主动 SET_CFG。
- 5 参数均为标量（w0..w4，无结构体按值传递），hook 签名安全。

### 32.3 门控条件（防误伤，逐条可验证）
全部满足才拒绝：
1. 编译期总开关 `kRejectPeerAacSetConfig`（默认 true，改 false 一键回滚）
2. `g_enabled == true`
3. `echo::negotiated_recent() == true`（本机近期有 L2HC Echo1 握手）
   → 普通非 L2HC 耳机不触发 echo 握手，天然放行，零影响。
- 每次拒绝打日志 `reject_aac_setconfig(status, hdl)`，便于抓包对齐。

### 32.4 两个必须实测回答的未知数（实验目的）
1. 耳机收到 reject(0x1213) 后：退回 DISCOVER/GET_CAP → 手机选 L2HC 发 SET_CFG（理想）？
   还是重试 AAC / 断链 / 卡死（则 B 失败，转子路径 A）？
2. 门控是否只命中目标耳机：非 L2HC 耳机 `negotiated_recent()` 为 false → 不拒绝。

### 32.5 风险与回滚
- 风险：拒绝可能触发 MIUI 另一条私有分支；若耳机死循环重试需立刻停用。
- 回滚：`kRejectPeerAacSetConfig=false` 重编即回当前行为；或装备份 main 包
  （`device_backup/codecinjector_main_cc06385_20261211.apk`）。
- 不动 autoSelect / 偏好 / `kPairingFramesOn=false`。

按此实现。


### 32.3 实验结论（2026-12-11 16:47 装机实测）：拒绝生效，但仍扬声器 —— 失败

**hook 生效（铁证）**：
```
16:47:52.299 ProcessSetConfig status:0, error_code:0
16:47:52.299 reject_aac_setconfig a=65(0x41) b=2
16:47:52.299 bta_av_ci_setconfig bta_av_handle=0x41 err_code=1 category=0 recfg_needed=false avdt_handle=2
16:47:52.299 AVDT_ConfigRsp avdt_handle=2 label=1 error_code=0x1 category=0
```
arg1 从 0 改成 1，成功把耳机侧 AAC SET_CONFIG 拒绝。冷启动首次连接未触发拒绝（首次即 L2HC，无误伤）。

**§31 唯一未知数有答案**：耳机收到 error 后**退回标准协商**（手机 52.431 重新 ConnectReq → 52.543
DiscoverReq → 52.579~640 GetCapReq），**不重试 AAC、不断链**。

**但坏链照旧（用户实听=扬声器）**：
```
16:47:52.304 l2hc_autosel_check sel=false cur=false       ← 重协商那一刻 L2HC 不可选
16:47:52.852 SetActivePeer: codec = name: AAC             ← 手机自己又选 AAC，走 HARDWARE_OFFLOAD
16:47:53.326 BTA_AvReconfig sep_info_idx=3
16:47:53.476 Reconfig done - Ignore calling startSession()
16:47:53.523 A2DP_SOFTWARE_ENCODING_DATAPATH is not ready → 扬声器
```

**结论**：B 单独不成立。拒绝耳机 AAC 会让耳机退回协商，但**手机重协商时 L2HC 槽位不在可选集**
（`sel=false`），于是手机自己再选 AAC，绕回同一条 reconfig 坏链。问题从"耳机抢跑"转移到
"重协商时 L2HC 为何不可选"。

**新线索（待验证，勿下满结论）**：断连重连时 Echo1 握手在 51.538~51.670 已完成（早于 AVDTP connect
0x10），但 51.997 `echo_reset_on_connect`(G1b) 在握手之后又把状态清掉；首次连接则是 41.009 reset
在 41.043~41.175 握手之前，故首次 L2HC 成功。怀疑 G1b reset 时序在重连场景有害。但 main 包无 reset
仍复现（§30 场景4），故 reset 非唯一原因。下一步应先查清 `sel=false` 的成因（L2HC 槽位在重协商时为何
不在 selectable），再决定是否要 B + 修槽位可见性 组合。设备当前=B 实验版，回滚开关 `kRejectPeerAacSetConfig=false`。

## 33. 「重协商时 L2HC 掉出 selectable」的成因与改法研究（16:51，只读，未改代码）

### 33.1 先纠正前提：L2HC 对端能力没丢，本地槽位也没掉

抓 16:47 B 实验全量日志，`bta2dp_audio_config_callback` 逐次打印 selectable：

```
16:47:52.299  SetCodecOtaConfig num_sup_sinks=0, codec=AAC
              config_cb: codec=AAC, selectable codecs: AAC          ← 拒绝那一刻：只有 AAC
16:47:52.675  ProcessSourceGetConfig updated_codecs:3
              retrieved 4 capabilities from peer
              getcap_results: current sep_idx:16 avdt_handle:9
              config_cb: codec=AAC, selectable codecs: Unknown, AAC, SBC  ← getcap 后 L2HC 回来了
```

关键点：

- `selectable codecs: Unknown, AAC, SBC` 里的 **Unknown 就是 L2HC**。栈把 vendor codec (0x027d/0x4c37)
  显示成 Unknown；`dumpsys` 里 mCodecsSelectableCapabilities 明确含 `L2HC/1200000`。
- 也就是说：**对端 GET_CAP 确实通告了 L2HC，`supports_profile()` 通过，L2HC 已进 selectable**
  （updated_codecs:3，getcap 后那条）。本地槽位 1200000 也一直在。
- 所以「槽位掉出可选集」是错的。真正现象是：**拒绝后手机重新 discover/getcap，L2HC 在
  52.675 进了 selectable，但 current codec 仍停在 AAC，且手机在 52.852 已经 SetActivePeer(AAC)
  + startSession(HARDWARE_OFFLOAD)。L2HC 晚了 ~376ms。**

### 33.2 真正的三处落点（按对「首次即 L2HC」的贡献排序）

L2HC「进 selectable」的链路是固定的：对端 GET_CAP 通告 L2HC SEP → `set_peer_capability` →
`supports_profile()` → `ProcessSourceGetConfig` 更新 selectable → 下次 codec select 才会用它。
能改的只有三处：

| 落点 | 做什么 | 可行性 |
|---|---|---|
| **P1 时序前置**（推荐） | 把「耳机 GET_CAP 通告 L2HC」这一步提前到首次 codec select 之前 | 靠 G1b/Echo1 握手时机，但 §31 已证栈 getcap→selectable 有 ~376-630ms 固有延迟，native 够不到，**单独不可行** |
| **P2 让拒绝后不重选 AAC** | 拒绝 AAC SET_CONFIG 后，阻止栈在 52.852 的 `SetActivePeer(AAC)`，等 L2HC 进 selectable 再放行 | 同 §20 barrier：与 L2HC 更新同在 BTA 线程，同步等会死锁；但「拒绝+异步放行」可绕过，需新落点 |
| **P3 codec select 强制选 L2HC** | 在 L2HC 已 selectable 时，hook codec select 直接返回 L2HC，不等栈自己的时机 | 栈私有实现，`SelectSourceCodec` 在 bta_av_co.cc:1521；需反汇编确认入参/返回，风险中 |

### 33.3 关键判断

- 「让 L2HC 进 selectable」这条路（用户原问题的字面意思）**已经通了**，改它没有收益——52.675 已进。
- 真正要改的是 §33.2 的 **P2/P3：让 52.852 那次 codec select 直接选 L2HC**，而不是在 AAC startSession
  之后再用 reconfig 追。否则无论 L2HC 多早进 selectable，都会撞 `Ignore calling startSession` 坏链。
- 这与 §20 barrier 结论一致但落点不同：§20 想拦「本机提交 AAC」，这里要拦的是「拒绝后栈自动重选 AAC 的
  SetActivePeer/startSession」，且必须用异步放行避免 BTA 线程死锁。
- **下一步**：若继续，先反汇编 `SelectSourceCodec`/`SetActivePeer` 确认能否在 L2HC selectable 时强制选 L2HC
  （P3），或设计一个「拒绝→等到 L2HC 进 selectable→再放行 setconfig」的异步 barrier（P2）。两者都要先落
  实验方案给用户过目，遵守「先落盘、不自顾动手」。方案 3 永久屏蔽。

未实施，等用户拍板。

---

## 34. P3 / P2 反汇编结论与实验设计（先落盘，未实施）

用户指令：`P3 和 P2 一起做，先反汇编再设计实验`。本节遵守「先落盘、不自顾动手」：只做只读反汇编 + 设计，不改代码、不装机。

### 34.1 反汇编环境与方法

- **符号来源**：真机 so `/apex/com.android.bt/lib64/libbluetooth_jni.so` 已拉到本地 `.cache/libbluetooth_jni_device2.so`（16.37 MB，MD5 与所有旧副本都不同）。真机 so 段名被抹掉，`strings` 扫不到内部符号。
- **解析路径**：符号地址从旧 so `G:/L2HC/_reverse/libbluetooth_jni.so` 的 `.gnu_debugdata`（xz 解压→ELF symtab，24815 符号）拿到；mangled name 是稳定的，运行时按名解析即可。`elf_symbols.cpp:141` 已支持解压 `.gnu_debugdata`，B 实验证明真机上内部符号（`bta_av_ci_setconfig` 不在明文 dynstr、却成功 hook）这条路径有效。
  - ⚠️ 版本差异风险：旧 so 地址仅供理解逻辑，**真机必须按 mangled name 解析**，不能硬编码地址。装机后先看 `*_installed` 日志确认 hook 是否装上（沿用 B 实验的确认方式）。

### 34.2 P3：强制 `SelectSourceCodec` 选 L2HC —— 反汇编结论

**目标符号**（旧 so symtab 精确命中）：

| 符号 | 旧 so 地址 | 大小 | 作用 |
|---|---|---|---|
| `_ZN7BtaAvCo17SelectSourceCodecEP11BtaAvCoPeer` | `0x6728ac` | 4116 B | **P3 主 hook 点**：选 source codec，返回选中的 config 指针 |
| `_ZN7BtaAvCo31UpdateAllSelectableSourceCodecsEP11BtaAvCoPeer` | `0x671f74` | 1036 B | 刷新 selectable 列表 |
| `bta_av_co_check_peer_eligible_for_aac_codec` | `0x67dd80` | 408 B | 判断对端是否可选 AAC |
| `_ZN16BtaAvCoPeerCache12FindPeerSinkEP11BtaAvCoPeer23btav_a2dp_codec_index_th` | `0x67df18` | 1760 B | 按 codec index 找对端 sink config（**返回 codec config 指针**） |
| `_ZN10A2dpCodecs21findSourceCodecConfigEPKh` | `0x8dfdb0` | 368 B | 按 config 字节找 `A2dpCodecConfig*` |
| `_ZN7BtaAvCo18SaveNewCodecConfigEP11BtaAvCoPeerPKhhS3_h` | `0x67396c` | 440 B | 保存新 codec 配置 |

**函数签名与数据流**（AArch64，w/x0-x4 入参）：

```
SelectSourceCodec(this=BtaAvCo*, peer=BtaAvCoPeer*) -> btav_a2dp_codec_config_t*
  0x672960  bl UpdateAllSelectableSourceCodecs(peer)        # 先刷新 selectable
  0x672b60  peer->sinks @ +0xbe8 链表遍历，逐个判断 codec type / eligible
  0x673560  x21 = FindPeerSink(peer, codec_index=w2, flag=w3)   # ★决定返回哪个 codec config
  0x673628  peer->sink @ +0x28 = 选中的 config
  0x673630  str x21, [peer, #0xba0]                          # 写回 peer 当前 codec config
  0x673648  bl SaveNewCodecConfig(peer, ...)                  # 保存
  0x6736cc  return x21                                       # ★返回 codec config 指针
```

`FindPeerSink(cache, peer, codec_index(w2), flag(w3))`：
- `0x67df4c  cmp w2, #0x1d`（codec index == 29 走特殊分支）
- `0x67e020  cmp w0, w21`：把每个 sink 的 codec index 与 w2 比对，命中即返回该 sink 的 config
- 即 **w2 就是要选的 codec index**。

**P3 可行性结论**：
- ✅ `SelectSourceCodec` 返回值就是 codec config 指针（`FindPeerSink` 产出），hook 它在返回处把 AAC config 换成 L2HC config（或直接在入口强制 w2/peer sink 指向 L2HC）在技术上成立。
- ✅ 内部符号可解析（B 实验已证 `.gnu_debugdata` 路径有效）。
- ⚠️ 难点 1：`SelectSourceCodec` 内 `SaveNewCodecConfig` + 写 `peer+0xba0` 是**副作用**，只在返回处换指针会导致 peer 状态与返回不一致。更稳的做法是在 `UpdateAllSelectableSourceCodecs` 之后、遍历 sink 之前干预，或 hook `FindPeerSink` 的 `codec_index(w2)` 入参。
- ⚠️ 难点 2：需要拿到 L2HC 对应的 `btav_a2dp_codec_index_t` 枚举值（vendor codec index）和它在该 peer sink 链表里的位置。日志里 L2HC 在 selectable 中显示为 `Unknown`（vendor 0x4c37），index 需运行时按 config 字节比对确认，**不能硬编码**。
- ⚠️ 难点 3：与 §20 barrier 同理，不能在 BTA 线程同步等待；P3 是「选的时候就选对」，无等待，反而规避了这个坑——这是 P3 比 P2 干净的核心原因。

### 34.3 P2：拒绝后拦 AAC 重选 + 异步放行 —— 反汇编结论

**目标符号**：

| 符号 | 旧 so 地址 | 大小 | 作用 |
|---|---|---|---|
| `_Z25bta_av_co_audio_setconfighRK10RawAddressPKhhhS3_hh` | `0x678b8c` | 2984 B | setconfig 应用到 codec 层 |
| `_ZN7BtaAvCo18SaveNewCodecConfigEP11BtaAvCoPeerPKhhS3_h` | `0x67396c` | 440 B | 保存新配置 |
| `_Z19bta_av_ci_setconfighhhbh` | `0x67fff4` | — | B 实验已 hook（accept/reject 开关=w1） |

**数据流**：B 实验已证伪「拒绝后手机会退到 L2HC」——拒绝耳机 AAC 后，手机自己 `UpdateAllSelectableSourceCodecs` → `SelectSourceCodec` 又选 AAC（`l2hc_autosel_check sel=false` 时刻）→ `SaveNewCodecConfig(AAC)` → 落回老坏链。所以 P2 要拦的是「拒绝之后紧接着的那次 `SelectSourceCodec`/`SaveNewCodecConfig(AAC)`」。

**P2 可行性结论**：
- ⚠️ P2 与 P3 实际落在**同一个函数**（`SelectSourceCodec`）。区别只是触发时机：P3 是「所有场景都强制选 L2HC」，P2 是「仅拒绝后那一段强制等 L2HC 进 selectable 再放行」。
- ⚠️ 「异步放行」在 BTA 线程上无法同步实现（§20 死锁结论）。可行的唯一形态是：拦截时**不立即回 reject/commit**，而是记录 pending，用另一线程（或 `bta_av_co` 的后续 getcap 回调）在 L2HC 进 selectable 后重新触发一次 codec select。这本质是「延迟重选」，与 §31 子路径 B 的 reconfig 殊途同归——**风险是又撞 `Ignore calling startSession`**。
- ✅ 优势：门控更窄（只在拒绝后窗口生效），对首次冷启动零影响。

### 34.4 实验设计（两个都落开关，可一键回滚）

**共同门控**（不误伤非 L2HC 耳机，遵守「不要白名单」）：
- 用运行时握手标志 `negotiated_recent()` / `negAudioCap`（Echo1 协商结果），普通 AAC 耳机不触发 → `false` → 直接放行，行为与现状一致。
- 两个开关均为编译期 `constexpr bool`，默认 `true`（实验态），关掉即回当前 B 实验行为。

**实验 P3（推荐先做，更干净）**：
1. hook `SelectSourceCodec`（`_ZN7BtaAvCo17SelectSourceCodecEP11BtaAvCoPeer`）：调原函数拿到 config 指针。
2. 若门控命中（握手标志为真）且原选择是 AAC：遍历 `peer->sinks @ +0xbe8`，找 vendor `0x4c37` 的 sink；找到则把返回改成该 L2HC sink config，并同步 `peer+0xba0`/`SaveNewCodecConfig` 一致性（或直接 hook `FindPeerSink` 的 w2 更彻底，需实测哪处副作用更少）。
3. 打点日志 `force_l2hc_select`。
4. 与 B（拒绝耳机 AAC）**可叠加也可单独**：先单独测 P3（不带拒绝），看首次/重连能否直接选 L2HC；不行再叠加 B。

**实验 P2（备选，P3 失败后再上）**：
1. 在 B（拒绝）基础上，hook `SaveNewCodecConfig` / `bta_av_co_audio_setconfig`：若门控命中且即将保存 AAC，不立即放行。
2. 异步等待 L2HC 进入 selectable 后，重新触发 codec select（形态待定，需实测是否撞 §20/§33 的 reconfig 坏路）。
3. 打点日志 `defer_aac_reselect`。

**共同验证指标**（断连重连复现场景 + 冷启动场景都要测）：
1. `force_l2hc_select` / `defer_aac_reselect` 是否命中；hook 是否 `installed`。
2. 断连重连首次 codec 是否即 L2HC（无 `codec_select requested`、`无 BTA_AvReconfig`）。
3. 有无 `Ignore calling startSession` / `datapath is not ready` / 扬声器出声。
4. 非 L2HC 耳机连接是否受影响（门控应放行）。
5. 实听：耳机有声 = 成功。

**互斥与优先级**：
- P3 与 P2 不要同时全开先测——先 P3 单独，再 P3+B，最后 P2。每次只加一个变量，便于归因。
- 方案 3（接受 AAC 降级 / framework_select=false 一直 AAC）**永久屏蔽**，不作为任何回退选项。

未实施，等用户拍板。

---

## 35. P3 实现方案定稿（FindPeerSink 落点 + 实验顺序修订）—— 先落盘，未写代码

> 2026-12-11 20:25 落盘。用户「先做吧」按约定②解读为：**先落方案过目**，不是直接改代码。
> 本节仍是方案，**未写一行产品代码、未装机**。相对 §34 的收敛：
> ① 落点从「返回处换指针」收敛到 `FindPeerSink` 入口改选择；② 实验顺序从「P3 单独 → P3+B」改为「**B+P3 打头**」。
> ③ 20:27 xref 实测补充：`FindPeerSink` 被 5 个函数共用（8 处调用），全局 hook 会误伤，门控须按调用点收窄或改落点——见 §35.7，**此为当前最大风险，写代码前必须先解决**。


### 35.1 为什么改落点：副作用一致性是硬约束

§34.2 反汇编确认 `SelectSourceCodec` 内部是一条副作用链：

```
SelectSourceCodec(this, peer) -> codec_config*
  0x672960  bl UpdateAllSelectableSourceCodecs(peer)      # 刷新 selectable
  0x672b60  peer->sinks @ +0xbe8 链表遍历
  0x673560  x21 = FindPeerSink(peer, codec_index=w2, flag=w3)  # ★选 config
  0x673628  peer->sink   @ +0x28  = x21                   # 副作用 1
  0x673630  str x21, [peer, #0xba0]                       # 副作用 2：peer 当前 config
  0x673648  bl SaveNewCodecConfig(peer, ...)              # 副作用 3
  0x6736cc  return x21
```

三种落点的对比：

| 落点 | 副作用一致性 | 判断 |
|---|---|---|
| 返回处把 AAC 指针换成 L2HC | ❌ 副作用 1/2/3 已按 AAC 写完，只换返回值 → peer 状态与实际 codec 打架，后续 reconfig/start 用错 | **下策，弃用** |
| `UpdateAllSelectableSourceCodecs` 后干预 sink 遍历 | ⚠️ 改动面大、踩结构体偏移风险高 | 备选 |
| **`FindPeerSink` 入口改选择** | ✅ 后面的副作用链照常跑，自动按 L2HC 写 | **上策，采用** |

**结论**：hook 点在 `FindPeerSink` 入口。让原函数（或我们自己的等价逻辑）返回 L2HC 的 config 指针，后续 `peer->sink`、`peer+0xba0`、`SaveNewCodecConfig` 三处副作用**无需手工同步**——这是它比 §34.4「调原函数再换返回指针」更干净的根本原因。§34 文档把两种写法混在一起，本节收敛到 w2/入口方案。

### 35.2 两个子路径（实现时二选一，先试 A）

`FindPeerSink`（`_ZN16BtaAvCoPeerCache12FindPeerSinkEP11BtaAvCoPeer23btav_a2dp_codec_index_th`，旧 so `0x67df18`，1760B）：入参 `x0=cache, x1=peer, w2=codec_index, w3=flag`，返回该 sink 的 config 指针。内部 `0x67e020 cmp w0, w21` 逐个比对 sink 的 codec index，命中即返回。

- **子路径 A（优先）**：hook `FindPeerSink` 入口，门控命中时**自己遍历 `peer->sinks` 找 vendor `0x27d`/codec `0x4c37` 的 sink，直接返回它的 config 指针**，跳过原函数查找。优点：不用知道 L2HC 的 codec index 枚举值；缺点：要理解 sink 节点结构（从 §34.2 知节点内含 codec index 字段与 config 指针）。
- **子路径 B（备选）**：把入参 `w2` 从 AAC 的 index 改成 L2HC 的 index，再调原函数。优点：原函数完整执行；缺点：要运行时解析出 L2HC 的 codec index（见 35.3）。

两条路都保证副作用链按 L2HC 走。A 失败再试 B。

### 35.3 L2HC codec index / sink 必须运行时识别，不能硬编码

- L2HC 在 selectable 里显示为 `Unknown`（vendor codec），它的 `btav_a2dp_codec_index_t` 枚举值**不写死**。
- 识别方式：遍历 `peer->sinks`（`+0xbe8`），按每个 sink 的 config 字节比对 `vendor_id=0x0000027d`、`codec_id=0x4c37`（btsnoop 铁证：`ff 7d 02 00 00 37 4c`）。
- 旧 so 地址（`0x67df18` 等）仅用于理解逻辑；真机**按 mangled name 解析**（`.gnu_debugdata` 路径，B 实验已证有效）。装机先看 `*_installed` 日志确认 hook 装上，没装上如实报告。

### 35.4 门控与开关

- 门控：`state.negotiated_recent()`（Echo1 握手状态，`l2c_echo_state.h:59`，hook 层已有转发 `l2c_echo_hook.cpp:549`）。普通 AAC 耳机不触发握手 → false → 原样放行，零影响。**不写白名单**（约定③）。
- 命中条件：`negotiated_recent()==true` 且 `g_enabled` 且当前请求的选择是 AAC 且已找到 L2HC sink。
- 开关：`constexpr bool kForceL2hcSelect`（默认 `true` 实验态），关掉即回当前 B 实验行为（约定④）。与现有 `kRejectPeerAacSetConfig` 独立，可单变量组合。
- 打点：`force_l2hc_select`（命中次数 + 目标 config 字节）。

### 35.5 实验顺序修订（相对 §34.4）

§34.4 写的是「先 P3 单独 → 再 P3+B」。**本节修订为 B+P3 打头**，理由来自时间戳证据：

| 阶段 | 开关组合 | 预期 | 依据 |
|---|---|---|---|
| **A（先做）** | `kRejectPeerAacSetConfig=true` + `kForceL2hcSelect=true` | B 挡住耳机抢跑 AAC（回 0x1213），逼手机走全新 discover/getcap；P3 在手机自己那次 select 强制 L2HC | 失败链里 L2HC 52.675s 已 selectable、手机 52.852s 才 `SetActivePeer(AAC)`，有窗口 |
| B（对照） | B 关 + P3 开 | **大概率白测**：断连重连首次 select 在 10.307s，L2HC 晚 376ms 才 selectable，hook 找不到 L2HC sink | §5.4/§33 时序 |
| C（备选） | P2 | P3 失败后再上，异步放行、门控更窄 | §34.3 |

每阶段只加一个变量，便于归因。方案 3 永久屏蔽。

### 35.6 验证方式（每阶段都要过）

1. 打点 `force_l2hc_select` 命中、`FindPeerSink`/`SelectSourceCodec` 的 `*_installed` 确认 hook 装上；
2. 断连重连首次 SET_CONFIG 的 codec 字节是 `37 4c`（不是 `02 80` AAC）；
3. 日志**无** `codec_select requested` / `BTA_AvReconfig` / `Reconfig done`；
4. 日志**无** `Ignore calling startSession` / `A2DP_SOFTWARE_ENCODING_DATAPATH is not ready`；
5. 放音乐 → A2DP TxQueue 增长（P0 闭环）+ 实听耳机有声；
6. 回归：冷启动有声；普通非 L2HC 耳机连接不受影响（门控放行）。

抓包/日志命令沿用 HANDOVER.md §7；btsnoop 解析注意原 `avdtp_caps.py` 路径已失效（HANDOVER §6），用 `_audit3/avdtp_sep.py` 等。


### 35.7 xref 实测结论（20:27，待验证 2 已查清）+ 剩余待验证

**xref 方法**：`llvm-objdump -d`（NDK30）全量反汇编旧 so（`G:/L2HC/_reverse/libbluetooth_jni.so`），grep `bl.*67df18`；`llvm-nm -n` 取 `.cache/old_debugdata.elf` 的 24813 个符号，按地址区间把调用点归属函数。

**★ 确凿结论：`FindPeerSink@0x67df18` 共 8 处调用，跨 5 个函数**（不是 §34.2 记的「SelectSourceCodec 内部 1 处」）：

| 调用点 | 所属函数 | w2（codec_index）来源 | 对 P3 的含义 |
|---|---|---|---|
| `0x6722bc` | `UpdateAllSelectableSourceCodecs` | `ldr w2,[x27,#0x30]`（config 内 index） | 刷 selectable 时用，非最终决策 |
| `0x672fd8` | `SelectSourceCodec` +0x72c | `ldr w2,[x8,#0x30]` | select 分支之一 |
| `0x673258` | `SelectSourceCodec` +0x9ac | `ldr w2,[x22,#0x30]` | select 分支之一 |
| `0x67355c` | `SelectSourceCodec` +0xcb0 | `ldr w2,[sp,#0x108]` | **★最终决策**（后跟 `mov x21,x0` → 写 peer+0xba0 → SaveNewCodecConfig → return） |
| `0x67415c` | `SetCodecUserConfig` | `ldr w2,[x22]`，前置 `cmp w2,#0x1c; b.gt` | 用户显式设 codec 路径 |
| `0x67843c` | `bta_av_co_audio_getconfig` | `mov w2,w0`（`findSourceCodecConfig` 按 config 字节解析） | 上层查询 config，非 select |
| `0x678524` | `bta_av_co_audio_getconfig` | `mov w2,wzr`（=0，硬编码 SBC） | 上层查询 config |
| `0x679424` | `bta_av_co_audio_setconfig` | `mov w2,w0`（`findSourceCodecConfig` 解析） | **setconfig 应用路径**，B 实验改的是这条链的上游 |

**结论：全局 hook `FindPeerSink` 入口会误伤 5/8 调用点**（尤其 `SetCodecUserConfig`、`bta_av_co_audio_getconfig`/`setconfig`）——用户在设置里选 codec、上层查询当前 codec、对端 setconfig 应用全会被强制成 L2HC。这是 §35 方案必须修正的硬约束。

**门控修正（按优先级）**：
1. **用调用点地址区分**：hook 入口读 LR（x30），只认 `SelectSourceCodec` 区间内的 3 处（`0x672fd8`/`0x673258`/`0x67355c`，真机按 mangled name 解析函数基址后按偏移判断）。⚠️ **前提待验证**：本项目 inline hook 是外部注入的 `hook(target,replacement,&backup)` 形式（`stack.cpp:691`），hook 函数里 `__builtin_return_address(0)` 可能拿到的是 trampoline 地址而非原始调用点——**先打点实测 LR 值**，不可直接假设可用。
2. 若 LR 拿不到：改用「门控 + w2 语义」收窄——只在 `negotiated_recent()==true` 且 w2 指向 AAC index 时干预，但 `getconfig`/`setconfig` 也会用 AAC index 调进来（见上表 0x67843c/0x679424），仍有误伤窗口，**风险高，仅作后备**。
3. 更稳的替代落点：不 hook 共用的 `FindPeerSink`，改 hook `SelectSourceCodec` 本身，在其**入口**改写 peer 的 selectable/优先级状态，让原函数自己选 L2HC（副作用链完全由原函数跑）。代价：要操作 `peer->sinks` 结构，仍需待验证 3 的偏移核对。

**剩余待验证（原待验证 2 已结案）**：
- **待验证 1**：52.852s 那次 `SelectSourceCodec` 调用时，L2HC 确实已在 `peer->sinks` 里——靠打点实测。若不成立，P3 无窗口 → 回退 P2。
- **待验证 2（新）**：hook 入口 `__builtin_return_address(0)` 是否等于原始调用点地址——打点打印 LR，与 §35.7 表内 3 处偏移核对。决定门控用方案 1 还是 3。
- **待验证 3**：真机 so 的 sink 数组偏移与旧 so 一致——**仅当方案 3 要直接改 peer->sinks 时才需要**；核对办法见 §35.7b（解析函数地址 + 运行时读指令立即数），不硬编码。若走「调用函数探测 index」路线则可绕开。
- **已证伪（别再试）**：同步 barrier（§20 死锁）、B 单独（§32 拒绝后手机又选 AAC）、「L2HC 掉出 selectable」（§33 误判）、加速切换类（Echo1 提前/G1b/关配对帧/F' settle）。

### 35.7b 方案 3 的 sink 偏移核对：用符号解析器取代硬编码（20:31 实测）

用户问「sink 偏移核对具体怎么弄、能否通过符号解析器」。反汇编实测后**修正 §35.7 待验证 3 的性质**：不需要读 sink 结构体里某个固定偏移的 index 字段——栈根本没有固定的 index 字段。

**关键反汇编事实（旧 so）**：
- `FindPeerSink` 遍历 peer->sinks 时，对每个 sink 调 `A2DP_SourceCodecIndex(const uint8_t* cfg)`（`0x8dff20`），**按 config 字节现算 index**，再 `cmp w0, w21`（`0x67e020`）比对目标——不是从 sink 结构读 index。
- `A2DP_SourceCodecIndex`：`cfg[2]==0xff`（vendor）→ 调 `A2DP_VendorSourceCodecIndex(cfg)`（`0x9e97c4`）查 vendor 表；`cfg[2]==2`（AAC）→ 返回 index 1。L2HC `0x4c37` 走 vendor 分支。
- sink 数组：元素步长 `0x33`（`add x20,x20,#0x33` @`0x67e00c`），长度来自 `ldrb w8,[peer,#0xb99]`，起点 `x20-0x2e`。peer->sinks 基址 `+0xbe8`（§34.2）。**这些是旧 so 的值，真机未经核对，不可直接写进代码。**

**符号解析器能做什么 / 不能做什么**（`core/src/main/cpp/elf_symbols.h`）：
- ✅ `port::resolve_symbols(path, load_bias, queries, count)` 按 mangled name 解析**函数入口地址**（`load_bias + st_value`），已支持解压 `.gnu_debugdata`；B 实验证明真机上内部符号可解析。
- ❌ 它**只返回函数地址，不返回函数大小、不返回结构体成员偏移、不解析 AArch64 指令**。所以「sink 结构偏移」不能靠它直接查表得到——没有 `offsetof` 信息可用。

**可行的核对办法（推荐：运行时自描述，不硬编码）**：
1. 用符号解析器解析这几个**函数地址**（都是 mangled name，真机按名解析）：
   - `A2DP_SourceCodecIndex`（`_Z21A2DP_SourceCodecIndexPKh`）→ `p`
   - `A2DP_VendorSourceCodecIndex`（`_Z27A2DP_VendorSourceCodecIndexPKh`）→ `v`
   - `FindPeerSink`、`SelectSourceCodec` → 用于限定调用链
2. **直接调用解析到的函数指针做探测**（最省事、最可靠）：构造 L2HC 的 config 字节（`vendor 0x27d`/`codec 0x4c37`，来自 btsnoop `ff 7d 02 00 00 37 4c`），调 `p(cfg)` 拿它返回的 codec index；再用 AAC 的 config 调 `p(cfg)` 拿 AAC index。**这一步直接在真机上问出 L2HC index，完全绕开「/vendor 表布局/结构体偏移」的所有猜测**。
3. 方案 3 若要动 peer->sinks（改优先级/selectable 让原函数选 L2HC），才需要 sink 数组偏移。核对办法：用解析到的 `FindPeerSink` 地址，运行时读它入口后的机器码，匹配 `A2DP_SourceCodecIndex` 的 `bl` 目标 + `add x?,x?,#IMM`（步长）指令，从指令立即数里**读出真机的步长/基址偏移**，与旧 so 的 `0x33`/`+0xbe8`/`+0xb99` 比对。这是「符号解析定位函数 + 读指令立即数」，不是硬编码。
4. 打点兜底：hook `SelectSourceCodec` 入口，打印 `peer` 指针与解析出的 index，对照 logcat 里的 `l2hc_autosel_check sel=...`，确认识别正确再启用强制逻辑。

**结论**：符号解析器**帮得上忙但不是直接给偏移**——它能定位函数（入口地址），用"调函数探测 index"可完全避开 vendor 表/结构偏移；只有当方案 3 要直接改 peer->sinks 时才需要核对数组偏移，那时用"解析函数地址 + 读指令立即数"在运行时取真机值，仍不硬编码。**优先级：先试"调用函数探测 index"（方案 1/3 都需要它），再决定是否需要动 sink 数组。**

### 35.7c 只读探测实现完成（20:41，已编译，未装机）

用户 20:34 放行「先实现探测 index 和 LR 打点」。已改 `codec-l2hc/src/main/cpp/l2c_echo_hook.cpp`，**只读、不改栈行为、不改 codec 选择**：

- 新增两个编译期开关：`kCodecIndexProbeOn=true`、`kFindPeerSinkLrProbeOn=true`，关掉即完全恢复。
- **探测 a（index）**：解析 `A2DP_SourceCodecIndex`/`A2DP_VendorSourceCodecIndex` 函数指针，构造 L2HC config（`ff 7d 02 00 00 37 4c 02 04 01 60 00`）与 AAC config，调用真机函数问出 index。
  - 打点：`probe_index_symbols(1/0)`、`probe_aac_index(a=index)`、`probe_l2hc_index(a=prefix 0/1/2, b=index)`、`probe_vendor_l2hc_index(a=index)`。
  - **判读**：AAC 应返回 1（`cfg[2]==0x2` 分支）；L2HC 若某 prefix 返回一个不同于 AAC 的 index（预期 vendor 段值），即为真机 L2HC codec index；`probe_l2hc_index` 三行里非 1 的那个 prefix 是正确的入参形状。
  - ⚠️ 风险：`A2DP_SourceCodecIndex` 内部 `bl 0x7f8bc4`，属纯查表函数，但 install 时刻调用是否依赖栈初始化未证——若装机后崩溃/无声，先关 `kCodecIndexProbeOn`。
- **探测 b（LR）**：hook `FindPeerSink` 入口打 `__builtin_return_address(0)`，与 `SelectSourceCodec` 区间（`select_source_addr..end`，终点取紧邻 `SaveNewCodecConfig`）比对。
  - 打点：`probe_fps_installed(a=1,b=区间字节数)`、`probe_fps_lr(a=in_select 0/1, b=LR-select_base)`。
  - **判读**：把多次 `probe_fps_lr` 的 `b` 偏移对照 §35.7 表内 3 处 SelectSourceCodec 调用点偏移（旧 so `+0x72c/+0x9ac/+0xcb0`，真机需按比例换算）；若 in_select 曾为 1 且偏移落在区间内，说明 LR 可用 → 门控走方案 1；若始终 in_select=0 或偏移是 trampoline 地址 → LR 不可用 → 转方案 3。
  - hook 原样转发返回值（config 指针），不改行为。
- 符号解析从 6 个增至 11 个（`kQueryCount` 自动算），新增的都可选，缺失只降级对应探测。
- **编译验证**：`bash build-g.sh` → `BUILD SUCCESSFUL`（4m13s，首次切 GRADLE_USER_HOME 下依赖）；产物 `app-debug.apk` 20:41 生成，MD5 前 16 位 `c0adae021dcde48c`；解包 `lib/arm64-v8a/libcodecinjector.so` 确认 8 个新打点字符串全部存在。
- 开关现状：`kPairingFramesOn=false`、`kRejectPeerAacSetConfig=true`（B 实验保持）、两个探测开关 true。
- **未做（该条已被 §35.7d 更新）**：装机与抓取见下节。

### 35.7d 探测结果实测判读（20:43，装机 + logcat）——两个关键问题全部有解

**装机**：设备 `ed35afed` 在线。装前备份当前包到 `G:/L2HC/work/logs/device_backup/codecinjector_before_probe_20261211_2043.apk`（8.89MB，md5 `90fb36a7…`，B 实验版）。装探测版 APK（md5 `c0adae02…`），`logcat -c`，蓝牙 disable→enable，蓝牙进程 pid 21929。`echo_symbols a=11 b=11`（11/11 符号全部解析成功）、`echo_installed` 出现。

**★ 探测 a — index 铁证（真机）**：
```
probe_index_symbols a=1
probe_aac_index    a=1        ← AAC codec index = 1，与反汇编预测一致
probe_l2hc_index   a=0 b=1    ← prefix 0（无 media type）：读到 AAC，错形状
probe_l2hc_index   a=1 b=29   ← prefix 1（带 1 字节前缀）：L2HC index = 29
probe_l2hc_index   a=2 b=29   ← prefix 2：同样 29
probe_vendor_l2hc_index a=29  ← vendor 函数直接确认 = 29
```
**结论**：真机 L2HC codec index = **29**（= 旧 so 反汇编 `cmp w2,#0x1d` 的 0x1d，完全吻合）；AAC = 1。正确入参形状是带 1 字节前缀（media type），与 btsnoop 的 `00 ff 7d…` 一致。**29 这个 index 现在可用于门控判定，不需要再核对 vendor 表/结构偏移**——§35.7b 担心的风险解除。

**★ 探测 b — LR 铁证（真机，两轮一致）**：
```
probe_fps_installed a=1 b=4288        ← SelectSourceCodec 区间 [base, base+4288)
probe_fps_lr  a=0 b=-1516  ×13/15     ← 区间外，归属 ReportSourceCodecState@0x672380
probe_fps_lr  a=1 b=1840   ×1         ← 区间内 = 旧 so 0x672fd8 的 bl+4（分支1）
probe_fps_lr  a=1 b=2480   ×1         ← 区间内 = 旧 so 0x673258 的 bl+4（分支2）
```
**判读**：`1840`、`2480` 与旧 so 里 `SelectSourceCodec` 的两处调用点 `bl+4` 偏移**逐字节相等**（0x672fd8+4−0x6728ac=1840；0x673258+4−0x6728ac=2480）。证明 `__builtin_return_address(0)` 在真机 inline hook 下拿到的是**原始调用点**，不是 trampoline 地址。→ **§35.7 门控方案 1（按 LR 收窄）可行，无需转方案 3**。第三处最终决策点（旧 so +0xcb4=3252）本次未触发（该路径只在特定 reconfig 时序出现），但区间判断覆盖它。
区间外 13 次的 `-1516`（`base-1516=0x6722c0` 落在 `ReportSourceCodecState`）正是必须按 LR 收窄的实证——无差别干预会误伤这里。

**验证边界**：本次用蓝牙开关触发重连，`Current Codec: L2HC`（健康路径），**不是** HANDOVER §7 要求的「设置里取消连接→再点连接」bug 复现路径。**待验证 1（P3 在坏路径是否有窗口）仍未验证**——需在坏路径下看 `probe_fps_lr` 的 a=1 偏移是否出现、以及 L2HC 进入 selectable 的相对时序。

**结论与下一步**：
- ✅ index 探测成功：L2HC=29、AAC=1、正确入参带 1 字节前缀。
- ✅ LR 门控可行：`__builtin_return_address(0)` 可用，按 `[select_source_addr, +4288)` 收窄即可只影响 `SelectSourceCodec`。
- ⬜ 剩待验证 1（坏路径窗口）与装机实测音质。P3 实现时可去掉探测 b 的 hook（或保留为诊断），把 LR 判断做成真门控：仅 `in_select==1` 且 codec index 要选 AAC(1) 时，改返回 L2HC(29) 的 sink config。

### 35.8 风险与不做的部分

- 风险：**xref 已确认 `FindPeerSink` 被 5 个函数共用、8 处调用，全局 hook 会误伤（见 §35.7）**——门控必须按调用点收窄或改落点，这是当前最大风险；sink 结构偏移版本差异（待验证 3）；P3 无窗口需回退 P2（待验证 1）。
- **不做**：不改白名单；不碰方案 3；不实现 P2（P3 失败再议）；不同时开多个变量；本节不写代码、不装机——代码与装机等用户再次确认。

未实施，等用户确认后再进入代码实现。

### 35.9 坏路径复现实测（20:55，待验证 1 结案）+ P3 门控实现方案（待过目）

#### 35.9.1 坏路径已复现，AAC→L2HC 坏链铁证（dumpsys，不依赖 logcat）
用户按「设置→取消连接→再点连接」操作，确认**扬声器出声 = bug 复现**。`dumpsys bluetooth_manager` 的 codec 事件时间线：
```
20:54:54.002  CODEC_CONFIG_CHANGED: AAC，selectable 仅 AAC       ← 首次落 AAC
20:54:54.288  CODEC_CONFIG_CHANGED: selectable 出现 L2HC（+286ms）← L2HC 迟到
20:54:55.407  AUDIO_STATE_CHANGED
最终 dumpsys audio: "Bluetooth A2DP suspended"、"speakerphoneOn" 被云电脑 App 锁定
audio_flinger: 所有输出线程 AUDIO_DEVICE_OUT_SPEAKER             ← 扬声器出声
```
与 §33 坏链一致：首次 AAC、L2HC 晚到、最终 datapath 起不来。**待验证 1（坏路径下 P3 有无窗口）从数据上已满足**：L2HC 在首次 select 后 286ms 进 selectable，之后必然有一次 `SelectSourceCodec` 重选（否则 codec 不会从 AAC 变到最终值）——那次重选就是 P3 介入点。

**本次 logcat probe 打点丢失**（buffer 仅 2MiB，被 3 小时游戏日志冲掉），所以坏路径下的 LR 偏移没能亲眼看。但 §35.7d 已在健康路径证明 LR 可用且偏移与旧 so 精确吻合；同一个 `SelectSourceCodec` 函数在坏路径同样适用，不必重复验证 LR 机制。

#### 35.9.2 P3 门控实现方案（**待用户过目，本节未写代码**）

基于已确认的三项事实：① L2HC index=29、AAC=1、入参带 1 字节前缀（§35.7d）；② LR=`__builtin_return_address(0)` 可用、SelectSourceCodec 区间 `[base,+4288)`（§35.7d）；③ 坏路径首次 AAC、L2HC 迟到后重选（§35.9.1）。

**落点**（沿用 §35.7 方案 1，不共用函数全局 hook）：保留 `FindPeerSink` 入口 hook，但**门控 = LR 落在 SelectSourceCodec 区间内**，只影响 codec 选择，不动 `SetCodecUserConfig`/`getconfig`/`setconfig`。

**实现步骤**（单变量、一个 `constexpr bool kForceL2hcSelect`）：
1. hook 入口读 LR，只有 `in_select==1` 才继续；否则原样转发（零影响，消除 §35.7 误伤）。
2. 用 `A2DP_SourceCodecIndex`（已解析）对入参 config 算 index：若 `index==1`（AAC）且 `negotiated_recent()==true`（运行时握手门控，非白名单），继续；否则原样转发。
3. 遍历真机 `peer->sinks` 找 L2HC（index=29，按 config 字节 `vendor 0x27d`/`codec 0x4c37` 比对，**不硬编码结构偏移**——用 §35.7b 的"解析函数指针 + 调用探测"思路；若必须读 sink 数组，用运行时指令立即数核对）。找到 L2HC config 指针则作为返回值；找不到则原样转发 AAC（诚实降级，不制造 null）。
4. 原函数 `FindPeerSink` 的副作用链照常跑；我们只替换返回指针——**§35.2 的副作用一致性问题仍需注意**：`peer+0xba0`/`SaveNewCodecConfig` 由 `SelectSourceCodec` 在 `FindPeerSink` 返回后执行，拿到我们的 L2HC 指针后自然按 L2HC 写，一致。
5. 打点 `force_l2hc_select(prefix, old_index, new_index)`；保留 `probe_*` 诊断打点（可关）。

**验收判据**（装机后）：断连重连首次 SET_CONFIG 即 `37 4c`（L2HC）、无 `codec_select requested`/`Ignore calling startSession`、耳机有声；普通 AAC 耳机不受影响。

**风险**：
- sink 结构遍历的真机偏移未核对（§35.7b 待验证 3）——**这是剩余最大技术风险**。缓解：优先尝试"让原函数按 index=29 自己找"（只改入参 w2 为 29，调原函数），而非自己遍历结构；这处若可行就完全绕开偏移问题。
  - **修正落点**：改为 hook `FindPeerSink` 入口，**把 `w2`（codec index）从 1 改成 29**，再调原函数——AArch64 的 w2 通过 hook 函数的对应入参拿到（签名 `void*(void*,void*,uint32_t,uint8_t)`）。这样原函数按 L2HC index 自己找 config，副作用完全一致，且不碰 sink 结构。⚠️ 待确认：inline hook 的 replacement 签名与 w2 传参方式（本项目 hook 都是 C 函数指针直调，参数按 AAPCS64 传，w2 在第 3 个参数位，可行）。
- 若改 w2 后原函数找不到 index=29 的 sink（L2HC 还没进 selectable），返回 null → `SelectSourceCodec` 可能崩：**加保护**——先探测 `FindPeerSink(cache,peer,29,flag)` 是否返回非 null，非 null 才用，否则回退原 index。
- 方案 3 永久屏蔽；不同时开 P2；单变量。

**不做**：本节不写代码、不装机，等用户确认此方案后再进入实现。

#### 35.9.3 P3 门控实现完成（21:00，已编译，**未装机**）

用户 20:58 认可 §35.9.2 方案（改 w2 调原函数）。已改 `codec-l2hc/src/main/cpp/l2c_echo_hook.cpp`（单文件）：

- 新开关 `constexpr bool kForceL2hcSelect = true`（关掉即回探测版行为）。
- `constexpr uint32_t kAacCodecIndex = 1`（标准值，非设备相关）；**L2HC index 不硬编码**——由 `probe_codec_indices` 调真机 `A2DP_VendorSourceCodecIndex` 探测后存入 `g_l2hc_index`（实测 29），探测不到则保持 0 → P3 不放行。
- hook `FindPeerSink` 入口本体扩展为：
  1. LR 落在 `[select_source_addr, +4288)` 才继续（`in_select`），否则原样转发 → 消除 §35.7 的 5/8 误伤；
  2. `codec_index==1`（AAC）+ `g_l2hc_index!=0` + `negotiated_recent()`（运行时握手门控，非白名单）才触发；
  3. **调 `original(cache, peer, g_l2hc_index, flag)`** 让原函数按 L2HC index 找 config；返回非 null → 打点 `force_l2hc_select` 并返回它（副作用链由 SelectSourceCodec 照常按 L2HC 写）；返回 null → 打点 `force_l2hc_fallback` 并回退原 AAC index（不制造 null）。
- 关键正确性：`g_l2hc_index` 在 install 里 `probe_codec_indices()` 阶段设置，早于 FindPeerSink hook 安装；探测版 `probe_*` 打点保留（可用 `kFindPeerSinkLrProbeOn` 关），便于装机后对照。
- **编译验证**：`bash build-g.sh` → BUILD SUCCESSFUL（增量 18s）；APK 21:00 生成，md5 `1ee3b5db…`；so 解包确认 `force_l2hc_select`/`force_l2hc_fallback`/`probe_fps_lr`/`probe_vendor_l2hc_index` 全在。
- 开关现状：`kPairingFramesOn=false`、`kRejectPeerAacSetConfig=true`（B 保持）、`kCodecIndexProbeOn=true`、`kFindPeerSinkLrProbeOn=true`、`kForceL2hcSelect=true`。
- **未装机、未验证音质**。下一步等用户决定装机；装机后走「设置→取消连接→再点连接」坏路径，看 `force_l2hc_select` 命中 + 首次 SET_CONFIG `37 4c` + 无 `Ignore calling startSession` + 耳机有声。

#### 35.9.4 装机验证第一次（21:04-21:07）——日志抓取踩坑 + 待重测

- 备份设备探测版 → `device_backup/codecinjector_probe_20261211_2104.apk`（md5 `c0adae02…`）；装 P3 版 `1ee3b5db…`；启动打点全正常：`probe_vendor_l2hc_index a=29`、`probe_fps_installed a=1 b=4288`。
- **第一次坏路径复现结果（用户口述）**：「耳机一开始锁死 AAC 且手机扬声器均无声，后面变成 L2HC 扬声器响」——bug 仍复现（最终扬声器），且多出"一开始两边无声"的现象。
- **但本次操作打点没抓到**，两次失误（都要避免重犯）：
  1. logcat buffer 仅 2MiB，被游戏日志冲掉——`dumpsys`/buffer 里的 probe 打点全没了；
  2. 后台抓取用了 `adb logcat ... > file &`（shell `&`），主 shell 被工具回收时子进程一起死（后台任务 2s 即 failed，文件停在 21:05:25，未覆盖用户操作）。
- **正确的后台抓取方式**：前台命令 `adb -s ed35afed logcat -v threadtime -s CodecInjector:W > file 2>&1` + 工具参数 `run_in_background=true`（工具管理进程生命周期，**不用 shell `&`**）。已用蓝牙开关验证有效（29KB 完整打点）。
- 冷启动/蓝牙开关健康路径下 `force_l2hc_select` 不命中是**预期**（首次即 L2HC，codec_index≠1）。**待重测**：坏路径下能否命中。设备现为 P3 版、冷启动健康、后台日志持续落盘 `G:/CodecInjector/.cache/p3_verify_logcat2.txt`。

#### 35.9.5 坏路径重测（21:08）—— P3 未命中，定位到握手门控迟到

用户复现（合盖/开盖触发，AAC 阶段扬声器出声、之后 L2HC 仍扬声器）。日志可靠落盘 43KB，完整打点：

- `probe_fps_lr` a=1（in_select）**确实出现**：21:08:35.950，偏移 1840/2480（=SelectSourceCodec 分支1/2）。→ LR 门控条件满足。
- `reject_aac_setconfig` 命中 1 次（B 实验拒绝生效，路径按预期走）。
- **但 `force_l2hc_select` / `force_l2hc_fallback` 都是 0 次** —— P3 门控完全没进。
- **决定性时间线**：
  ```
  21:08:35.950  probe_fps_lr a=1 ×2（SelectSourceCodec 选 codec）；l2hc_rate_select ×3
  21:08:36.114  echo_reset_on_connect / echo_proactive
  21:08:36.242  echo_negotiated_rsp  ← Echo1 握手此刻才完成
  21:08:36.626  l2hc_vendor_open / l2hc_encoder_init（L2HC 已生效）
  ```
  select 发生在 35.950，握手完成在 36.242，**晚 292ms**。

**根因（本次定位）**：P3 门控的 `negotiated_recent()` 条件在 select 时刻（35.950）还是 **false**（握手 292ms 后才完成），所以门控被这个条件挡住 → P3 不触发。这与 §33「AAC 比 L2HC 早到」是同一个时序病根的另一面：**握手门控本身也迟到**，不能拿它当"此刻是 L2HC 设备"的判据。

**门控修正方案（待用户过目，未改代码）**：
1. **移除 `negotiated_recent()` 条件**——它迟到，且在 select 时刻不可靠。
2. 改用不迟到的判据：`in_select`（LR 在 SelectSourceCodec 区间）+ 入参 `codec_index==1`（AAC）+ **`FindPeerSink(cache,peer,g_l2hc_index)` 返回非 null**。第三条本身就是"L2HC 此刻已 selectable"的自证，是比握手标志更精确、更准时的设备判据；且天然满足 §33 的门控不误伤普通 AAC 耳机（普通 AAC 耳机 sink 里根本没有 index=29 的 config，返回 null → 不强制）。
3. 仍需确认一个悬点：入参 `codec_index==1` 是否成立——本次没打点打印实际入参 index，不能排除"栈传的不是 1"。**加诊断打点**：在 in_select 分支无条件打印 `(codec_index, g_l2hc_index, negotiated)` 三元组，一次运行即可确认是条件 4 还是条件 5 挡的（虽然时间线强烈指向条件 5，但要实测坐实）。
4. 顺序：先加诊断打点重测确认 → 再按上面改门控 → 再验证。每步单变量。

**注意**：`negotiated_recent()` 原本是「不要白名单、用运行时状态」约定③的体现。移除后改用「L2HC sink 是否存在于 selectable 集合」同样是运行时状态（更精确），不违反约定——**绝不能用设备地址白名单**。

**不做**：本节不改代码、不装机，等用户过目。方案 3 永久屏蔽。

#### 35.9.6 诊断打点（21:12，用户「继续诊断」授权）

按 §35.9.5 第4步，在 `hook_find_peer_sink_probe` 的 in_select 分支加无条件打点 `probe_select_gate`：
- `a` = 实际入参 `codec_index`（看是否真等于 1，排除条件4 挡门控）；
- `b` = `negotiated*100 + l2hc_ready`（`negotiated`=`state.negotiated_recent()`，`l2hc_ready`=`g_l2hc_index!=0`）。
- 判读：`b=1` → 握手没完成但 L2HC index 探到（印证 §35.9.5 时间线，条件5 挡的）；`b=101` → 握手已完成；`a≠1` → 条件4（AAC index 假设错）。
- 只读、不改行为；定位完删掉。等编译→装机→坏路径重测判读。

#### 35.9.7 ★决定性反证：P3 落点在架构上修不了这个 bug（21:14）

诊断版装机（md5 `66b7c46f…`，备份 P3 版 `1ee3b5db…` 于 `device_backup/codecinjector_p3_20261211_2112.apk`），坏路径复现（用户合盖/开盖 + 取消连接→重连 + 放音乐），**设备 buffer 完整打点 + 栈日志**：

```
21:14:41.784  BT connected codec=AUDIO_FORMAT_AAC          ← 音频层首次落 AAC
21:14:52.141  probe_fps_lr a=1 ×2 (1840/2480)
              probe_select_gate a=16 b=101                 ← SelectSourceCodec 传入 index=16(L2HC)，握手已完成
21:14:52.294  btif_av.cc:2990 Reconfig done - Ignore calling startSession()
21:14:53.052  A2DP_SOFTWARE_ENCODING_DATAPATH is not ready ← datapath 没起
最终 dumpsys audio 输出设备 = AUDIO_DEVICE_OUT_SPEAKER     ← 扬声器出声（bug 复现）
force_l2hc_select / fallback = 0 / 0                       ← P3 门控一次没触发
```

**★ 三条决定性结论**：
1. **`probe_select_gate a=16`**：select 时刻传入的 codec_index 是 **16**（btav 编号的 L2HC），**不是 1（AAC）**。所以 `codec_index==1` 门控永远不满足——这解释了 P3 为何 0 命中（不是握手迟到，§35.9.5 的假设也错了：`b=101` 握手已完成）。
2. **更根本：P3 落点选错了**。音频层在 21:14:41 就已落 AAC（耳机侧抢跑的 SET_CONFIG 直接落到 audio HAL），而 SelectSourceCodec 选 L2HC（16）是 21:14:52 的事——**晚 11 秒，是"事后追认"，AAC 早就占住了**。即使把 codec index 改成任何值，select 都不是"首次配置决策点"，改它来不及阻止 AAC 落地。这与 §5.4 字节铁证（耳机侧先发 AAC SET_CONFIG、手机后发 L2HC）完全吻合。
3. **B 实验（拒绝耳机 AAC SET_CONFIG）在本次没命中**（`reject_aac=0`）——因为耳机抢跑可能发生在 hook 门控未命中时刻，或这条路径 B 也没挡住。

**结论：§34-§35 的 P3/P2（hook `SelectSourceCodec` / `FindPeerSink` 改 codec 选择）整条路线判定无效——病根不在"栈选哪个 codec"，而在"耳机侧抢跑的首次 SET_CONFIG 落 AAC 并直接进 audio HAL"。**

**剩余可行方向（待用户决策，均未落盘为方案）**：
- 回到首次 SET_CONFIG 拦截点本身：B 实验的拒绝要在**耳机抢跑的那一次**生效（本次 reject_aac=0 说明门控漏了），需查为何 `negotiated_recent()` 在抢跑时刻为 false（可能握手在 SET_CONFIG 之后才完成——与 §35.9.5 的 292ms 迟到一致，那个观察在坏路径是对的）。即：**B 实验的门控也要去掉握手依赖**，改成"只要对端是 L2HC 能力（FindPeerSink 里能找到 0x4c37 config）就拒绝耳机的 AAC SET_CONFIG"——但这又和 §32 B 实验"拒绝后手机又选 AAC"的结果冲突，需重审。
- 或回到 codec-switch-fix-plan.md 方案 A+B：接受首次 AAC，但修复 MIUI 在 reconfig 后跳过 startSession 导致的 datapath 不启（这是 AOSP 与 MIUI 的分叉点，§5.1）。**注意：这不等于方案 3（接受 AAC 降级永久屏蔽）——目标仍是 reconfig 到 L2HC 后让 datapath 起来、耳机有声。**
- 先请用户拍板方向，再按约定②落盘方案。**不自动改代码。**

**备份/设备**：设备当前为诊断版 `66b7c46f…`；P3 版 `1ee3b5db…`、探测版 `c0adae02…`、B 版 `90fb36a7…` 均已备份。方案 3 永久屏蔽。
