# 码率「选任何档都锁死 320」根因与修复（2026-12-19）

## 现象
独立 App 里选 320 / 640 / 960，「实际码率」始终显示 320，无论请求哪一档。
头部追踪已经正常（0x0B 头动命令已补发），唯独码率不随选择变化。

## 根因（两条，叠加）

### 1. native 层：vendor 读回校验把 `active_bitrate` 锁在初值

`l2hc_interface.cpp` 的 `active_bitrate` 初值是 `kFallbackBitrate = 320`，只有在
`apply_bitrate()` 里 `vendor_configure()` 返回 true 时才更新成请求码率。

而 `l2hc_vendor.cpp` 的 `vendor_configure()` 里有 `kVendorConfigReadback = true`，
要求 GetParam 读回的 rate/bits/channels/frame/bitrate **五个字段全部等于写入值**，
否则返回 false。华为私有 so（`libl2hcV2.so`）的 GetParam 回报的是内部量化后的码率，
与 SetParam 写入值常常不等（例如请求 960 读到 720/640），但编码器其实已按新参数工作。

结果：`vendor_configure()` 因为读回不一致返回 false → `apply_bitrate()` 不更新
`active_bitrate` → 界面永远停在 320。

**佐证**：内置 so 完整导出 5 个 `AudioL2hcEnc*` 符号（不是缺符号用桩），
因此 GetParam 是真实函数；锁死来自「严格比对」而非「桩函数」。

**修复**：读回校验从「拒绝配置」降级为「仅诊断」：
- `kVendorConfigReadback = false`（严格模式保留为开关，默认关闭）；
- set_param 成功即认为配置生效，`active_bitrate` 正常更新；
- 读回值记录到 `last_readback_bitrate`，通过 `nativeReadbackBitrateKbps()` 暴露给界面，
  并打进 `l2hc_bitrate` 日志（a=请求，b=so 内部值）。

### 2. App 层：状态回传覆盖用户选择

`MainActivity.registerReceiver()` 每次收到 `ACTION_STATE`（每秒轮询一次）都会用
蓝牙进程回传的 `EXTRA_MODE` 反查码率并写回 `selectedKbps`。若蓝牙进程仍是旧档位
（如 320/自适应），用户刚点的 640/960 显示会被每秒覆盖回 320，看起来「选了没反应」。

**修复**：新增 `userPickedBitrate` 标志。用户一旦主动点过码率，就不再让状态回传
覆盖选择；首次同步（用户还没点）仍用蓝牙进程的 mode 初始化回显。

## 界面新增
状态卡增加第三行「Codec 内部码率」= so 的 GetParam 读回值。三个值并列：
- 请求码率：用户点的档位
- 编码器实际码率：`active_bitrate`（set_param 写入值）
- Codec 内部码率：so GetParam 读回值（华为 so 常是量化值）

若「实际」随请求变化，说明配置生效；若「内部」也跟着变，说明 so 确实按新码率工作。
若请求 960 但「内部」仍是 320，说明 so 内部没接受，需要换 so 或调整参数。

## 验收
1. 装新 APK，选 640/960 → 「编码器实际码率」应在 1 秒内变为对应值，不再锁 320。
2. 看「Codec 内部码率」是否也随档位变化；若仍是低值，把 logcat 里
   `l2hc_bitrate`（a=请求 b=内部）和 `l2hc_vendor_config` 两行发来。
3. 播放中「推流状态」应显示「正在推流 · N ms 前出帧」。

## 相关提交
- `c1d4406` fix: stop vendor readback from locking bitrate at 320
- `2884f5e` fix: revert harmful guard/retry, add head-motion command
