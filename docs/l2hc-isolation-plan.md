# SSC / AAC-ELD 隔离方案（PR review R2）

> 2026-12-14 落盘，分支 `fix` @ `9b49bdd`。目标：把两处 L2HC 专用的栈修复严格限制在 L2HC，
> **对 SSC / AAC-ELD 零行为影响、零源码改动**。对应 TODO 的 R2.1 / R2.2。
>
> 用户铁律：先落盘再动手；单变量 + 可回滚开关；不碰产品之外的 codec；设备离线，本轮只编译不装机。

## 1. 问题回顾（reviewer 意见属实，代码位置）

三 plugin 从 baseline 就在 `app/src/main/cpp/codecs.cpp:9-13` 注册：SSC=18、AAC-ELD=17、L2HC=16。

| 修复 | 现状代码 | 为什么误伤 |
|---|---|---|
| START 句柄重试 | `stack.cpp:195` `l2hc_encoder_active = (plugin != nullptr)`；`:210-246` 用该标志门控 0x1fe/0x8e4 重试 | `codec_for_info()` 遍历全部 plugin，SSC/AAC-ELD 命中时标志也为 true → 门控失效 |
| HAL 会话重建 | `stack.cpp:141` `encoder_rate_pending` 门控；`note_encoder_rate()` 被三处调用 | SSC(`ssc_codec.cpp:77`)/AAC-ELD(`aeld_codec.cpp:88`) 也置 pending → 误触发 end/start |

修复只应在 L2HC 生效。设计原则：**core 不认具体 codec 身份，由 plugin 声明自己需要哪项修复。**

## 2. 方案

### 总开关（一键回退）

`core/src/main/cpp/stack.cpp` 顶部，紧邻 `kSessionRestartOn`：

```cpp
// PR review R2: 把 START 句柄修复与 HAL 会话重建限制在声明需要的 codec。
// false = 恢复改动前的全局行为（任意注册 codec 都会触发）。
constexpr bool kIsolateL2hcHooks = true;
```

翻成 `false` 即完全回到现状，无其它残留。

### 改动 1（R2.1）：START 重试门控改为 plugin 声明式

**a. `core/src/main/cpp/codec_plugin.h`** —— CodecPlugin 末尾（make_config 之后）加一个字段：

```cpp
    // 该 codec 是否需要 AVDTP START 句柄重试修复（新注册 codec 的 SCB 无缓存句柄）。
    // 聚合初始化默认 false —— SSC/AAC-ELD 及测试 fake codec 无需改动即被隔离。
    bool needs_start_handle_fix;
```

加在**末尾**是关键：现有所有聚合初始化（`ssc_codec.cpp`、`aeld_codec.cpp`、`fake_codecs.h`、
`ssc_route_test.cpp`）未写该字段 → C++ 自动补 `false`，源码零改动。

**b. `codec-l2hc/src/main/cpp/l2hc_codec.cpp`** —— 仅 L2HC 的 `kPlugin` 初始化末尾加 `true,`：

```cpp
    make_config_adapter,
    true,   // needs_start_handle_fix
```

**c. `core/src/main/cpp/stack.cpp:route_generic_encoder`** —— 收紧赋值：

```cpp
    const bool needs_fix = plugin && (plugin->needs_start_handle_fix || !kIsolateL2hcHooks);
    __atomic_store_n(&l2hc_encoder_active, needs_fix, __ATOMIC_RELAXED);
```

`route_start_req()` 的门控逻辑（`:210-246`）不动——它仍读同一个标志，只是现在只有 L2HC 会置 true。

### 改动 2（R2.2）：session restart 只由 L2HC 的 rate 上报触发

**a. `core/src/main/cpp/port_api.h`** —— 保留 `note_encoder_rate()`，新增一个仅供 L2HC 的入口：

```cpp
// 通用 rate 上报：只记录，不再触发 HAL 会话重建（SSC/AAC-ELD 调这个）。
void note_encoder_rate(uint32_t rate);
// L2HC 专用：记录并置 pending，触发 HAL 会话重建。
void note_l2hc_encoder_rate(uint32_t rate);
```

**b. `core/src/main/cpp/stack.cpp`** —— 两个实现：

```cpp
void note_encoder_rate(uint32_t rate) {
    encoder_rate = rate;
    // 隔离后非 L2HC 的 rate 上报不再触发会话重建；关闭开关时恢复旧行为。
    if (!kIsolateL2hcHooks) encoder_rate_pending = true;
}
void note_l2hc_encoder_rate(uint32_t rate) {
    encoder_rate = rate;
    encoder_rate_pending = true;
}
```

`observe_setup_codec()` 的 session restart 逻辑（`:125-146`）不动——它仍读 `encoder_rate_pending`，
只是现在只有 L2HC 上报会置位。

**c. `codec-l2hc/src/main/cpp/l2hc_interface.cpp:303`** —— 一处调用点改名：

```cpp
    port::note_l2hc_encoder_rate(sample_rate);
```

**SSC / AAC-ELD 的调用点完全不动** —— 它们继续调 `note_encoder_rate()`，隔离后不再置 pending。

## 3. 波及面（改动文件清单，共 5 个）

| 文件 | 改动 |
|---|---|
| `core/src/main/cpp/stack.cpp` | 加总开关；收紧 `l2hc_encoder_active`；拆分两个 note 函数 |
| `core/src/main/cpp/codec_plugin.h` | 末尾加 `needs_start_handle_fix` 字段 |
| `core/src/main/cpp/port_api.h` | 新增 `note_l2hc_encoder_rate` 声明 |
| `codec-l2hc/src/main/cpp/l2hc_codec.cpp` | kPlugin 末尾加 `true` |
| `codec-l2hc/src/main/cpp/l2hc_interface.cpp` | 一处调用点改名 |

**不碰**：`codec-ssc/**`、`codec-aeld/**`、`app/src/main/cpp/codecs.cpp`、
`OutputRebuildProbe.java`（R3 单独决策）、华为 so 打包（R1.1 待决）。

## 4. 验证方式

**本轮（设备离线，静态 + 编译）**
1. `git diff --name-only` 不含 `codec-ssc/` 或 `codec-aeld/` —— 零改动的硬证据。
2. `grep -n note_encoder_rate codec-ssc/ codec-aeld/` 调用点未变。
3. `assembleDebug` BUILD SUCCESSFUL（JDK21 + Gradle 9.9.2 + proxy init 脚本）。
4. native host 测试尽量跑（无 host clang 则记录跳过，不强求）。

**换设备后（真机回归，判据）**
- SSC：Buds4 Pro 48k / UHQ 96k 各连一次、切一次采样率 → logcat **无** `start_retry`、
  `handle_writeback`、`session_restart`、`startSession A2DP_SOFTWARE_ENCODING_DATAPATH`（我方打点）；
  耳朵有声、`deviceIds` 蓝牙。
- AAC-ELD：AirPods Pro 3 建链 + 播一段 → 同上无打点，有声。
- L2HC（不回归）：FreeClip 2 坏路径（取消连接→重连）→ `session_restart` + A2 fullCycle 仍命中，
  `deviceIds` 蓝牙 + `STARTED 1track` + 有声；48↔96 切换仍按 `docs/codec-switch-fix-plan.md` 成功。

## 5. 回滚

首选：把 `kIsolateL2hcHooks` 翻 `false`，两处修复都恢复改动前全局行为。
彻底：`git revert` 本方案单个 commit（单变量提交，便于 revert）。

## 6. 不做（避免范围蔓延）

- 不动华为 so 是否进仓库（R1.1，待 maintainer 决策）。
- 不动 system_server 的 A2 full cycle（R3，待决策）。
- 不改任何 SSC / AAC-ELD 源码。
- 不装机（设备离线）。
