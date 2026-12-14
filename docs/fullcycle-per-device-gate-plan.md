# fullCycle 门控按设备身份收窄（对齐 SSC 隔离思路）

> 2026-12-14 落盘，分支 `fix` @ `9b49bdd`。**待用户过目，未改代码**。
> 目标：消除多设备 A2DP 并发时 `sLastA2dpCodec` 全局单例串台导致的误触发，
> 手法与 `docs/l2hc-isolation-plan.md`（隔离 SSC/AAC-ELD）同构——
> **由"设备身份"精确声明状态，而非全局宽泛判断**。

## 1. 与 SSC 隔离思路的同构点

| | SSC 隔离（已实现） | fullCycle 门控收紧（本方案） |
|---|---|---|
| 病根 | `l2hc_encoder_active = (plugin != nullptr)` 宽泛判断，SSC/AAC-ELD 命中也置 true | `sLastA2dpCodec` 全局单例，任何设备的 A2DP AVAILABLE 都覆盖它 |
| 手法 | codec 自己声明 `needs_start_handle_fix`，core 按身份读 | 每个设备地址独立记录 codec，fallback 按**触发设备自己的地址**读 |
| 原则 | 由被作用方声明，不由调用方猜 | 由设备身份声明，不由全局状态猜 |
| 开关 | `kIsolateL2hcHooks` | `kPerDeviceCodecGate` |

## 2. 现状代码（问题所在）

`OutputRebuildProbe.java`：
```java
private static int sLastA2dpCodec;   // :51  全局单例，无设备维度
```
- `:278-280` `probeSetDeviceConnectionState`：`state==1 && dev.contains("bt_a2dp")` 时
  `sLastA2dpCodec = codec` —— **任何 A2DP 设备的 AVAILABLE 都写**，不区分地址。
- `:212-215` `probeCodecFallback`：门控 `codec==L2HC && sLastA2dpCodec==AAC` —— 读全局值。
- `:317` fullCycle 成功后 `sLastA2dpCodec = CODEC_L2HC`（去重）。

串台：设备 B(AAC) 的 AVAILABLE 把全局写成 AAC；设备 A(L2HC) 的任何 L2HC fallback 都被误判成
AAC→L2HC 而对 A 多触发一次 cycle（瞬断）。目标地址虽对（`:307` 用触发设备），但触发本身是误判。

## 3. 方案（单变量 + 可回滚开关）

### 3.1 开关
```java
// false = 恢复改动前的全局单例行为。见 docs/fulleycle-multidevice-analysis.md。
private static final boolean kPerDeviceCodecGate = true;
```

### 3.2 状态容器
```java
// key = 设备地址，value = 该设备最近一次 A2DP AVAILABLE 的 codec
private static final Map<String, Integer> sCodecByAddress = new ConcurrentHashMap<>();
```
（保留 `sLastA2dpCodec` 仅作日志/兼容，开关关闭时仍走旧逻辑。）

### 3.3 地址提取
- `probeCodecFallback`：`BluetoothDevice device = (BluetoothDevice) chain.getArg(0)`，
  `device.getAddress()` 直接拿（已有该对象，`:215`）。
- `probeSetDeviceConnectionState`：hook 目标是 `AudioSystem.setDeviceConnectionState`，
  arg0 是 `AudioDeviceAttributes`。它之间接拿地址的两条路（按优先级）：
  1. 反射调 `getAddress()`（public API 28+，最稳）；
  2. 兜底从 `String.valueOf(device)` 里正则抓 `addr:([0-9A-Fa-f:]+)`（现有日志已证明该字符串含 addr）。
  取不到地址则该事件不写 Map（宁可漏记，不误记）。

### 3.4 改动三处
1. `:278-280` 更新：`if (kPerDeviceCodecGate) sCodecByAddress.put(addr, codec); else sLastA2dpCodec = codec;`
2. `:212-215` 门控：
   ```java
   int last = kPerDeviceCodecGate
       ? sCodecByAddress.getOrDefault(device.getAddress(), 0)
       : sLastA2dpCodec;
   if (FORCE_FULL_CYCLE && codec == CODEC_L2HC && last == CODEC_AAC && !sInForce) fullCycle(...);
   ```
   —— 只读**触发设备自己**的上次 codec，B 的 AVAILABLE 不再污染 A。
3. `:317` 去重：`sCodecByAddress.put(address, CODEC_L2HC)`（同时保留旧的全局写，兼容开关关闭）。

## 4. 波及面

只改 `OutputRebuildProbe.java` 一个文件；不改 fullCycle 的动作序列、不改物理链路、
不改 SSC/AAC-ELD 隔离逻辑、不改采样率路径。`scope.list` 不变。

## 5. 验证方式

**本轮（设备单连接，静态 + 编译）**
1. `git diff --name-only` 只含 `OutputRebuildProbe.java` + 文档。
2. `assembleDebug` BUILD SUCCESSFUL。
3. 装机重启作用域，确认 `probe_installed` / `codec_fallback` 日志正常。

**单设备回归（坏路径）**
- FreeClip 2 取消连接→重连 → `outfix unavailable/available_l2hc` 仍命中、有声、`deviceIds` 蓝牙、
  `STARTED`（证明新门控没把正常触发弄丢）。

**多设备回归（需两台 A2DP 耳机，根治验证）**
- A(L2HC FreeClip) + B(AAC 耳机) 同时连接：
  1. B 的 AAC AVAILABLE 后，观察 A 是否有**多余的** `outfix unavailable/available_l2hc`
     （应无——A 的 last 仍是它自己的 L2HC，不被 B 污染）。
  2. A 走坏路径 AAC→L2HC 时仍正常触发 cycle、有声。
- 判据仍是耳朵 + `deviceIds`（非 [3]）；日志为辅助，不单独判成功。

## 6. 回滚

首选 `kPerDeviceCodecGate = false`（回到全局单例）；彻底则 `git revert` 单个 commit。

## 7. 不做

- 不改 fullCycle 动作（unavailable/available 序列）、不碰物理链路、不加设备白名单。
- 不做"蓝牙进程声明式门控"（跨进程 system property，见
  `docs/a2-fullcycle-lighter-alternatives.md`）——那是更重的设计，本方案只在 system_server 内按地址收窄。
- 不动 SSC/AAC-ELD 隔离、采样率路径、so 加载。

## 8. 实现偏差修正：槽空回退全局（2026-12-14 09:34）

**背景**：本方案落地后双设备实测（`58:18:62:69:AC:B6` 第二台 + `C0:E5:79:96:5D:32` FreeClip），
稳态按地址隔离生效，但抓到一条暂态污染：
```
09:30:47.066 codec=0x23000000 last=0x7f000000 addr=58:18:62:69:AC:B6
```
第二台地址槽尚未被本机 AVAILABLE 写入 → `perDevice==null` → 实现里的
`if (perDevice != null) last = perDevice;` 保留了 `int last = sLastA2dpCodec` 初值
→ 读到全局（被 A 写的 L2HC）。**这是实现偏离 §3.4 的后果**：方案要求 `getOrDefault(addr, 0)`，
实现却加了"槽空回退全局"兜底，等于给旧串台机制留了后门。

**危害场景**（本次未凑齐，但存在）：AAC 设备先连（全局=AAC）→ L2HC 设备后连，
其 AVAILABLE 写入地址槽之前先 fallback(L2HC) → 读到全局 AAC → 误判 AAC→L2HC → 多余 cycle。

**修正**（单变量，仅 `OutputRebuildProbe.java` 一处）：删掉全局回退，槽空即 0：
```java
int last = 0;
if (kPerDeviceCodecGate) {
    if (target != null) {
        Integer perDevice = sCodecByAddress.get(target.getAddress());
        if (perDevice != null) last = perDevice;
    }
    // 槽空 / target 空 → last 保持 0 → 门控不放行（安全默认）
} else {
    last = sLastA2dpCodec;   // 开关关闭：恢复改动前全局行为
}
```
`last==0` 不满足 `last==CODEC_AAC`，不会触发 fullCycle —— 宁可漏触发（真坏路径下 AAC 的
AVAILABLE 必然先写槽，不会漏），不可误触发。

**自检要点**：① 只改这一处，不动 set_apm_state/fullCycle 的写；② 开关关闭完全回到旧行为；
③ 真坏路径 AAC→L2HC 仍命中（AVAILABLE(AAC) 先写槽=AAC）；④ `git diff` 只含本文件。

**验证**：编译装机 reboot 后，双设备同样连接顺序，那条 `last=0x7f000000`（读到别人的值）
应变成 `last=0x0`（槽空安全默认）；稳态 A/B 各自 last 仍独立；无 outfix 误触发。
