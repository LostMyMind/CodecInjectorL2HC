# 耳机 L2HC 开关与坏路径因果重判（2026-12-14 真机对照实验）

> 状态：**分析文档，待过目；不改产品代码、不改门控、不动 A2 机制。**
> 分支 `fix` @ `e2fe44c`。实验设备 ed35afed / 小米 17 Pro Max / Android 17 / HyperOS 4。
> 耳机 FreeClip 2（重置后地址变为 `C0:E5:79:96:48:4E`，原 `5D:32`）。
> 原始日志 `.cache/exp_switch_off_20261214.log`（112MB）、上一批 `.cache/earbud_reset_20261214.log`（33MB）；
> 分析脚本 `.cache/connect_events.py`（可重跑）。

## 0. 一句话结论

**耳机 L2HC 开关决定的不是"有没有 L2HC 能力块"，而是"这个能力块在首次 SET_CONFIG 时是否已经就位"：**
- **开关开** → L2HC 能力首次就在 selectable（`sel=true cur=true`）→ 首次 `SET_CONFIG` 直接落 L2HC → 无 codec 身份变化 → **无坏路径**。
- **开关关** → 首次 `sel=false cur=false`（只有 AAC）→ 约 500ms 后 Echo 握手才把 L2HC 塞进 selectable → 我们的 `l2hc_auto_select(conn+500)` 立即强制切 L2HC → 撞 MIUI reconfig 坏路径 → A2 补救。

因此 11 月早期抓包"L2HC 没出来 = 耳机开关没开 = 耳机不支持 L2HC"的归因**需要修正**：开关关时 L2HC 能力**最终会到**（迟到约 500ms），不是永远没有。A2 修的实质是**我们自己在能力迟到窗口里好心强切的后果**。

## 1. 实验设计（单变量对照，用户拍板执行）

- **变量**：耳机侧 L2HC 功能开关（关 / 开）。
- **控制**：两组均为**入盒自然断 → 重连**，每组 4 次；期间不动手机 UI 的编解码器选择。
- **判据**（只看日志，不听感觉）：
  - 坏路径复现 = 同一连接窗口内出现 `Ignore calling startSession()` + A2 `outfix unavailable/available_l2hc`；
  - 健康 = 首次 `SETCFG/GETCAP sep_idx=16`（L2HC）+ 无 OUT；
  - 有声旁证 = `AHAL_BluetoothAudioPort: start: ... SOFTWARE_ENCODING_DATAPATH`。
- **日志覆盖修正**：第二组采集启动时未清 logcat buffer，意外把上一批（自述"没录到"）操作也抓了回来，故关组实际有 7 个样本，其中 4 个是本轮规范样本。

## 2. 数据

### 2.1 关 L2HC 开关组

| # | 时间 | 断连方式 | 首次落点 | 首次 codec_cb | conn+500 | auto_select | IGNORE | A2 OUT | 判定 |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 10:55:21 | 入盒(上批) | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |
| 2 | 10:55:37 | 入盒(上批) | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |
| 3 | 10:55:47 | **手动断(上批)** | **L2HC sep16** | — | sel=T cur=T | 无 | 无 | 无 | 健康* |
| 4 | 10:57:17 | 入盒 | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |
| 5 | 10:57:32 | 入盒 | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |
| 6 | 10:57:45 | 入盒 | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |
| 7 | 10:58:03 | 入盒 | AAC sep1 | sel=F cur=F | sel=T cur=F | ✓ | ✓ | ✓ | 坏 |

**本轮规范 4 次入盒断：4/4 坏（100%）。** 全组 6/7 坏；唯一健康的 #3 是**手动断**（混杂变量，见 §5）。

### 2.2 开 L2HC 开关组

| # | 时间 | 断连方式 | 首次落点 | auto_select | IGNORE | codec_fallback 身份 | A2 OUT | AHAL-START | 判定 |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 10:59:52 | 入盒 | L2HC sep16 | 无 | ✓(reconfig) | `codec=L2HC last=L2HC` 未变 | 无 | ✓ | 健康 |
| 2 | 11:00:06 | 入盒 | L2HC sep16 | 无 | ✓ | 同上 | 无 | ✓ | 健康 |
| 3 | 11:00:22 | 入盒 | L2HC sep16 | 无 | ✓ | 同上 | 无 | ✓ | 健康 |
| 4 | 11:00:37 | 入盒 | L2HC sep16 | 无 | ✓ | 同上 | 无 | ✓ | 健康 |

**4/4 健康（0% 坏路径）。**

### 2.3 对称证据：门控为何一组触发、一组不触发

```
关组 10:57:17.643  codec_fallback codec=0x4000000(AAC) last=0x7f000000(L2HC) src=SET_ACTIVE
关组 10:57:18.707  codec_fallback codec=0x7f000000(L2HC) last=0x4000000(AAC)  src=CONFIG_CHANGE
                   → codec 身份真变了 → 门控命中 → OUT-U/OUT-A（A2 修）
开组 10:59:53.430  codec_fallback codec=0x7f000000(L2HC) last=0x7f000000(L2HC) src=CONFIG_CHANGE
                   → codec 身份未变 → 门控正确不触发 → 无 OUT
```

**关键**：开组同样有 `Ignore calling startSession()`（reconfig 照样发生）、同样有 CONFIG_CHANGE fallback，但 codec 身份是 L2HC→L2HC，所以 A2 门控**本就不该触发**，也没有触发。这反证了门控的 `codec 身份变化` 条件是准确的；问题不在门控宽窄，而在**是谁制造了那次身份变化**。

## 3. 因果链（关组，逐毫秒）

```
10:57:17.476  Discover（6 SEP，含 L2HC 0x19）
10:57:17.476  SET_CONFIG sep_idx=1  → AAC（开关关，首次 L2HC 不在 selectable）
10:57:17.479  l2hc_autosel_check codec_cb sel=false cur=false
10:57:18.073  l2hc_autosel_check conn+500 sel=true cur=false   ← Echo 握手迟到，L2HC 此刻才进 selectable
10:57:18.340  l2hc_auto_select index=16 reason=conn+500 select_codec_only=1  ← 我们强制切
10:57:18.696  Ignore calling startSession()                    ← MIUI reconfig 坏路
10:57:20.158  A2 unavailable(AAC) → 20.199 available_l2hc
10:57:20.516  AHAL-START（有声）
```

开组同一时刻轴：首次 `SET_CONFIG sep_idx=16`，`sel=true cur=true`，autoSelect 因 `cur=true` 短路（不动作），无身份变化、无 OUT。

## 4. 对早期结论的修正（需同步进 HANDOVER §5.4/§5.6）

| 旧结论（来源） | 实验裁定 | 修正后表述 |
|---|---|---|
| "L2HC 没出来 = 耳机开关没开 = 耳机不支持" | **方向对、结论错** | 开关关 = L2HC 能力**首次缺席、约 500ms 后补到**；不是永久不支持 |
| "瓶颈在耳机侧按档案选 SEP 的逻辑"（§5.4） | **证据不支持** | 首次落点由**开关状态 + 能力到达时序**决定，与"按档案选 SEP"无关 |
| "加速握手轴（Echo1 提前/G1b/配对帧/F'）全部证伪" | **需重新审视** | 那些实验若在"Echo1 未正确安装"前提下做的（`direction-a-output-rebuild-plan §7` 有此记录），证伪结论不成立。本实验显示**能力到达时机就是关键变量**，值得在"Echo1 确实生效"的前提下重测 |
| "A2 修的是耳机/ROM 的 bug" | **需改写** | A2 修的是**我们 autoSelect 在能力迟到窗口强切 L2HC** 引发的 reconfig 后果 |

## 5. 混杂变量与未决点（诚实边界）

1. **入盒断 vs 手动断**：关组唯一健康样本 #3 是手动断（10:55:47）。本轮两组规范样本全是入盒断，无法区分"开关"与"断连方式"的交互。若手动断也能让关开关首次落 L2HC，则说明"断连方式"是第二变量——**建议补一组"关开关 + 手动断 ×4"** 收敛。
2. **"用户关开关"的产品语义待拍板**：本实验证明关开关会触发坏路径，但**不能据此推出"尊重开关=不切 L2HC=方案3"**——那撞项目永久屏蔽的红线。开关是用户实验操作，不代表产品要降级到 AAC。A2 仍是目前在"必须 L2HC"约束下唯一闭环的修复。
3. **能力迟到是否可被消除**：如果能让 L2HC 能力应答在首次 SET_CONFIG 前到达（比现在早约 20ms~600ms），则开关关也不走坏路径——这是比 A2 更上游的方向，但属于"加速握手轴"，需按单变量 + 开关先做方案再动代码，且不得引入 EOS 风险。
4. **有声判据**：本轮日志里 `deviceIds` 实时事件稀疏，以 `AHAL-START` 为有声旁证；严格判据仍是耳朵 + `dumpsys audio` player `deviceIds`（非 `[3]`）+ `state=STARTED`。

## 6. 建议下一步（均不碰代码，待用户拍板）

- **A**：补"关开关 + 手动断 ×4"对照，收掉混杂变量 #1。
- **B**：在 `fix` 分支当前代码下，用一份"Echo1 确实安装成功"的日志复核 §4 的加速握手轴证伪结论（需确认当时 hook 已生效的日志证据）。
- **C**：把 §4 的四条修正同步进 `HANDOVER.md` §5.4/§5.6 与 §5.5 已证伪表（纯文档）。
- **不建议**：据此立刻改 autoSelect 门控或 A2 触发面——本实验证明的是"病根更上游"，不是"现有修复错了"；且 bad path 现可通过开关稳定复现，正好补上本轮一直缺的真机验证样本。

## 7. 补充实验证据：首次 codec 由耳机抢跑 SET_CONFIG 决定（2026-12-14 11:10 追加）

用户追问"aac/l2hc 很大程度是耳机决定的，是否耳机有能力让连 aac 还是 l2hc"。从本次日志拿到**比能力块更硬的信令铁证**：

```
关组 10:57:17.476  bta_av_setconfig_rsp sep_idx=1 (AAC)
                   AVDT_ConfigRsp label=7          ← 手机在回应【已经收到的 SET_CONFIG】
     10:57:17.477  AVDT_DiscoverReq                ← 手机晚 1ms 才开始 discover
开组 10:59:52.257  bta_av_setconfig_rsp sep_idx=16 (L2HC, vendor 0x27d/0x4c37)
                   AVDT_ConfigRsp label=13
     10:59:52.258  AVDT_DiscoverReq
```

`AVDT_ConfigRsp` 出现在 `AVDT_DiscoverReq` **之前**，且 label=7/13 是耳机侧 label —— 铁证：**每次都是耳机先发 SET_CONFIG，手机只是回应并锁死配置**，手机的 discover/getcap 都在其后。这与 `auto-connect-race-fix-plan.md §23` 的历史定位完全一致，本轮 8/8 连接全部复现，从"单次假设"升级为"稳定规律"。

**关键是 SET_CONFIG 里带的 codec 由开关决定**：关组带 AAC（`SetCodecOtaConfig ... codec: name: AAC`）、开组带 L2HC（`vendor_id 0x27d codec_id 0x4c37`）。这解释了 4/4 与 4/4 的全部差异：

- 关组：耳机抢跑带 AAC → 首次锁 AAC → L2HC 迟到 → autoSelect 强切 → 坏路径。
- 开组：耳机抢跑带 L2HC → 首次就 L2HC（cur=true）→ autoSelect 短路 → 健康。

**对用户问题的直接回答**：是，耳机有能力决定首次连 AAC 还是 L2HC，而且是通过"抢跑 SET_CONFIG 携带哪个 codec"实现的，比"能力块有无"更前置、更硬。开关就是耳机这一决定的物理开关。手机侧的 autoSelect/A2 都只是对耳机这一决定的**事后反应**。

**边界**：耳机抢跑 SET_CONFIG 的触发条件（`auto-connect-race-fix-plan §23` 待验证假设）仍未钉死——"什么让耳机认为这是已建立会话的重连，于是复用上次缓存 codec 抢跑"尚未定位。本实验只证明了"开关 → 抢跑带的 codec → 首次落点/坏路径"这一段因果，未证明"能否从手机侧阻止耳机抢跑"。

## 7.1 早期文档的混杂变量污染（2026-12-14 11:18 用户指出）

**用户警告**：早期文档（11 月~12-11 的 §22–§27）大多是在**没有在意华为 App 里 L2HC 开关**的前提下测的——当时默认"既然看到了 L2HC 能力块，肯定是开了开关的"。因此凡是对比"有/无 L2HC 能力"的早期实验，开关状态是**未记录、未控制的混杂变量**。

**核实结果（grep 三份主文档）**：`auto-connect-race-fix-plan.md` / `codec-switch-fix-plan.md` / `HANDOVER.md` 里所有"开关"均指编译期开关（`kRejectPeerAacSetConfig`/`kPairingFramesOn` 等）或手机蓝牙开关，**零处**把"耳机 L2HC 功能开关"当实验变量记录。警告成立。

**被污染的具体结论（需复核，不当现状）**：

| 早期结论 | 污染点 | 今日实验的替代解释 |
|---|---|---|
| §22 "优先级没在首次生效，因 L2HC 不在 selectable" | "不在 selectable"未区分是**开关关**还是 Echo1 时序迟到 | 关组 sel=F 源自开关关；开组 sel=T 首次就位。优先级结论不变，但归因要改 |
| §26 "耳机看到完整 L2HC 能力仍选 AAC" | 当时开关状态未知 | 若当时开关关，则"能力块有"与"抢跑选谁"是**两层**：能力块不决定抢跑 codec，开关才决定 → 印证今日 8/8 结论 |
| §26 "会话缓存=AAC 是驱动选择的直接原因" | 原文自己标注"**强推断，无直接字节证据，耳机固件内部状态读不到**" | 所谓"缓存状态"很可能就是**开关状态**的代理：开→抢跑 L2HC、关→抢跑非 L2HC（本次为 AAC），8/8 可逆可复现。缓存模型不是唯一解释 |
| §27 "清/写耳机缓存无能力 → 死循环" | 依赖"会话缓存不可写"这个强推断 | 若状态实为**开关**（用户 App 可控、且已证实可一键翻转抢跑 codec），则"死循环"结论需松绑——不是不可写，是手机侧够不着开关 |

**方法论教训**：早期把"能力块有无"当核心自变量，但真正的自变量（开关）从未被控制，导致"能力层"与"选择层"的结论张冠李戴。今日实验首次显式控制开关，才把"开关 → 抢跑带的协议 → 首次落点 → 坏路径"这条因果单独拎出来。

**判据强度分级（避免误伤仍成立的铁证）**：
- **仍成立**：§25 btsnoop 字节铁证（抢跑 content=ACPi codec_type 0x02=AAC、手机 678ms 后发 L2HC reconfig）、§23/§25 的信令方向（ConfigRsp 早于 DiscoverReq）——这些是字节级事实，不依赖开关解释。
- **降级为待复核**：所有"有/无 L2HC 能力块"的对比实验及其推演（§22 时间归因、§26 缓存模型、§27 死循环），因开关状态未知。
- **措辞修正**：用户指出"抢跑 AAC"应更准确表述为"**抢跑非 L2HC**"——开关关意味着不选 L2HC，具体落到哪个 codec 取决于耳机侧默认/缓存（本次三 codec 共存落到 AAC）。

## 8. 附注：这次实验顺带补上的验收缺口

A2 fullCycle 本体在 `e2fe44c` 上**首次在真坏路径完整跑到**（此前耳机缓存稳定落 L2HC 复现不出）：关组 4 次均出现 `Ignore calling startSession()` + `OUT-U/OUT-A` + `AHAL-START`，且 `codec_fallback last=AAC` 门控命中路径正确。这是 A2 机制在**本轮代码版本**上的闭环证据，配合双设备门控实测，PR #2 reviewer 关心的"不误伤公共代码"与"A2 真有效"两条都可据此回答。
