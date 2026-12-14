# "软重启"能否替代 A2 fullCycle — 评估

> 2026-12-14，分支 `fix` @ `9b49bdd`。回答「软重启呢」。纯分析，未改产品代码。

## 0. 结论先行

取决于"软重启"指哪一层：
- **重启 audioserver / audio HAL**：技术上能重建 APM 的 output/patch，但**是全局核弹**，
  且病根不只在 APM——system_server 的 inventory 仍认为设备 AVAILABLE(AAC)、
  且 `handleDeviceConfigChange(L2HC)` 仍会被 framework 再次调用失败 → state=0 → 又掉扬声器。
  老项目用过这招（watchdog + restart audioserver 续命），本项目正是为**摆脱**它才走原生 output/patch。
  **不推荐**，是历史倒退。
- **重启蓝牙进程（com.android.bluetooth force-stop）**：冷启动确实是健康路径（100% L2HC），
  但代价是物理链路全断、所有设备重连、2-3s、且 LSPosed hook 全部重装——用户多次明令"不重启蓝牙"。
  **不可接受**。
- **让 framework "软重置"单个 A2DP 设备状态**：这就是当前 fullCycle 在做的事
  （unavailable→available = framework 状态机层面的软重置，不碰物理链路）。**已经是答案本身**。

⇒ "软重启"作为新替代，要么等于现有 fullCycle，要么比它更重更危险。**没有更轻的软重启**。

## 1. 分层的"软重启"逐一评估

### 1.1 重启 audioserver（最常被叫"音频软重启"）
- 效果：AudioFlinger/APM 全部重建，a2dp output/patch 重新创建。
- **为什么不够**：病根有两处，重启只解决一处。
  - 处 1（APM output 没用 L2HC 重建）：重启 audioserver 能重建 ✓
  - 处 2（framework 路由决策）：`AudioDeviceInventory` 在 **system_server**，不随 audioserver 重启；
    它的 `mConnectedDevices` 仍记着 AAC，下次 config change 仍按 `handleDeviceConfigChange(L2HC)`
    失败 → `state=0` → 扬声器。重启后如果不再触发 config change 可能暂时好，
    但一旦 codec 事件再来就复发。
- 代价：全系统音频中断（所有 app/设备），比 fullCycle 影响面大得多。
- 历史：老项目 `l2hc-android17` 确有 `tx_watchdog` + `kill(SIGKILL)` / audioserver watchdog
  （注释 "9 s audioserver watchdog restarts the whole audio stack"）续命机制。
  `docs/INVESTIGATION-SUMMARY-20261212.md` §4 明确本项目走原生 output/patch 就是为**摆脱**这套脆弱机制，
  实测 2 分钟长暂停 0 次 audioserver restart 自动恢复。
- 判定：**倒退，不采用**。

### 1.2 重启蓝牙进程（com.android.bluetooth）
- 效果：冷启动健康路径（`AudioDeviceBroker:912` connect → `makeA2dpDeviceAvailable(L2HC)` 成功）。
- 代价：物理链路全断、BLE/SPP/HID 全断、所有配对设备重连、LSPosed hook 重装、2-3s 断音。
- 用户约束：`docs/restore-a2dp-route-plan.md`、`q6-pcm-liveness-plan.md` 多次"不重启蓝牙"，
  `a2dp-route-fix-plan.md:138` "不重启蓝牙，符合现场约束"。
- 且 12-12 的实现已证明不需要重启蓝牙就能修（fullCycle + session_restart 闭环）。
- 判定：**违反约束且过重，不采用**。

### 1.3 软重置 framework 的单设备状态（不碰物理链路）
- 这正是 `fullCycle`：`makeA2dpDeviceUnavailableNow(AAC)` + `makeA2dpDeviceAvailable(L2HC)`。
  它在 framework/inventory/APM 层面"假装拔掉再插上"，物理链路、配对、其它设备都不动。
- 这就是"设备级的软重启"，也是当前唯一已闭环的修复。
- 判定：**已是答案本身**，无需另找。

### 1.4 只让 APM 单方面重建 output（不通知 inventory）
- 阶段 2 试过：只补一次 `setDeviceConnectionState(AVAILABLE, L2HC)` →
  APM 视设备已 AVAILABLE，no-op（返回 1），不拆旧 output → deviceIds 仍 [3]。**已证伪**。
- 判定：**堵死**。

## 2. 为什么"软重启"这个直觉有道理但不适用

直觉来源：冷启动（等于重启后的状态）100% 健康。这个观察是对的。
但冷启动健康的前提是**设备从未 AVAILABLE** → 走 connect 路径。
坏路径是**设备已 AVAILABLE(AAC)** → 走 config-change 路径 → APM 拒 L2HC(-38)。

要复现冷启动的健康，必须让 framework **忘记设备已连/AAC**——这正是 fullCycle 的
unavailable 步骤做的事。任何"软重启"若不做到这一点（如只重启 audioserver），就不管用；
做到了（重启蓝牙、fullCycle），前者太重、后者就是现状。

## 3. 唯一比 fullCycle 更轻的方向（见另一篇）

不是"重启"，而是"骗上报"：让 codec 切换被上报成 connect 而非 config-change
（`docs/a2-fullcycle-lighter-alternatives.md` §4 方案 A）。这仍是唯一值得评估的更轻路径。

## 4. 建议

1. 不引入任何 audioserver / 蓝牙进程的软重启——与项目设计目标和用户约束冲突。
2. 若追求更轻，评估 `a2-fullcycle-lighter-alternatives.md` 的方案 A（骗 connect 上报），
   作为与 fullCycle 互斥的独立开关实验。
3. 维持现状 fullCycle 为已验证基线，不因"软重启"直觉替换它。
