# L2HC 优先级与 autoSelect 强切关系分析（2026-12-14）

> 状态：**分析文档，不改产品代码**。分支 `fix` @ `e2fe44c`。
> 缘起：用户问"是不是 L2HC 优先级太高导致强切？调成和 AAC 一样还会强切吗？会不会预期 L2HC 却落 AAC？SSC 怎么处理的？"

## 0. 先纠正数字

- L2HC 槽位优先级是 **`1200000`**（120 万），不是 120000。
- 实测 selectable：L2HC `1200000` / AAC `2001` / SBC `1001`（`auto-connect-race-fix-plan.md` §22、`exp` 日志）。

## 1. 核心结论：强切不是 priority 驱动的

`L2hcFeature.java:344-350` 的强切入口 `trySelect()` 判断只有三个量：

```java
sel = isSelectable(status, CODEC);      // L2HC 是否在 selectable 列表
cur = isCurrentCodec(status, CODEC);    // 当前 codec 是否已是 L2HC
if (!sel || !hasMandatory(status)) return;   // hasMandatory = SBC 在 selectable
```

**全程不读 `CODEC.priority`**。触发源是 `conn+500/1500/3500` 定时器 + codec 回调，条件是"L2HC 迟到进 selectable 且当前还不是 L2HC"。

`priority=1200000` 只在两处生效：
1. 首次 `SelectSourceCodec` 按优先级从 selectable 排序选 codec（L2HC 在列表里时压过 AAC）；
2. 写偏好 `BluetoothHost.codecConfig()` 里 `max(CODEC_PRIORITY_HIGHEST=1000000, source.getCodecPriority())`，保证走 vendor 路径。

这解释了开关实验：关组 `sel` 从 F→T、`cur=F` → conn+500 一到就强切，与 priority 无关。

## 2. 调成和 AAC 一样（2001）会怎样

### 2.1 强切照做
强切动作 `setCodecConfigPreference(...)` 只看 `sel=T && cur=F`，和 priority 数值无关。降 priority 不会让强切消失。

### 2.2 双重恶化，撞方案 3 红线
- **首次选择层**：L2HC 降到 2001 与 AAC 持平 → 竞态/耳机抢跑时栈更可能选 AAC。现在 1200000 压倒性优势都挡不住抢跑锁死 AAC，降了只会更差。
- **写偏好层（致命）**：`BluetoothHost.java:209` 的 `max(1000000, source.getCodecPriority())`，一旦 L2HC candidate 的 priority 降到 2001，max 结果 = `1000000 = CODEC_PRIORITY_HIGHEST`。注释（`BluetoothHost.java:202-205`、`CodecInfo.java:11-16`）明确：写成 HIGHEST 会让栈走 **offload 路径，vendor 编码器收不到 PCM，退化成普通 AAC**。

这正是 `fix-vs-main-review-20261212.md` 记录的修复——写死 HIGHEST 改回槽位值 1200000 是"修退化"。降 priority = 主动退回已修掉的 AAC 降级 bug。**此路不通。**

> ⚠️ **证据强度修正（2026-12-14 11:38）**：上面这条"退化 AAC"结论经核查**不是实验铁证，是推断**。依据只有代码注释 + `fix-vs-main-review:385` 的事后审查（该文档 §B1 自己写"判断依据不足"），`20f89ac` 提交说明全文只讲码流对齐、未提 priority/offload。"改 priority 后无声修好 → priority 修了无声"属"改 A、B 也好了"归因，而"无声"现已知主因是抢跑/reconfig（今日开关实验证实），且在未控 L2HC 开关下得出 → 与混杂变量同类。所以本节"写偏好层致命/此路不通"的措辞**降级为待验证**：降 priority 可能触发 offload 退化，但未被独立实验坐实。按单变量约定，若要验证 priority，须独立一轮、不混停强切。

## 3. SSC 的处理方式（关键差异）

| | L2HC | SSC |
|---|---|---|
| 槽位 priority | 1200000 | 1000000（= HIGHEST，`ssc_codec.cpp:125`） |
| conn+500 强切兜底 | 有（`registerAutoSelect`） | **无**（`SscFeature` 无此机制） |
| 首次怎么选中 | 靠 Echo1 迟到 + 事后强切 | `registerUhq` 在 CONNECTING 阶段预置偏好，首次即命中 |
| needs_start_handle_fix | true | false（`5d77777` 隔离） |

SSC 策略是"让首次就选对"，不产生"能力迟到 → 强切 → reconfig 坏路径"这条链。它用 1000000 不退化，是历史实测结论（vendor codec 中 L2HC 特别需要 1200000 避开 offload）。

**为何 L2HC 不抄 SSC 预置**：SSC 能力耳机直接就报，CONNECTING 写偏好栈接受；L2HC 能力靠 Echo1 握手才出现，CONNECTING 阶段耳机还没报 L2HC，栈会拒绝写偏好（`SscFeature.java:233` 注释："A2dpCodecConfig 在强制 codec 可选前拒绝 preference"）。这是 L2HC 被迫走"事后强切"的根因。

## 4. 净结论

priority 轴是死路（降了=方案 3）。真正能消除强切的是让首次 SET_CONFIG 就落 L2HC。但本次实验进一步证明（见 `earbud-l2hc-switch-rethink.md` §7）：**首次 codec 是耳机用抢跑 SET_CONFIG 直接定的**，手机侧只能事后反应。所以更上游的病根在耳机侧决定权，而非手机侧优先级或 autoSelect 参数。
