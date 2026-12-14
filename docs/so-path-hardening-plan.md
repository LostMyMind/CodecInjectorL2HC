# so 加载路径收紧方案（R1.2）

> 2026-12-14 落盘。**用户已拍板方向：so 继续打包在 app 里，只从 app 自身目录加载，不许翻公共目录和其他模块目录。**
> 触发：仓库管理员（PR #2 reviewer）反馈"模块会去 `/data/local/tmp`、`/data/misc/bluetooth` 甚至别的模块目录里找 so"。
> 本文核实问题、记录决策、给出实施与验收。

## 1. 问题核实（管理员意见成立）

代码证据（当前 `main @ bf3667d`，与 PR code head 一致）：

- `codec-l2hc/src/main/cpp/l2hc_vendor.cpp:30-36` `kFallbackPaths[]` 5 条：
  `/system/lib64/libl2hcV2.so`、`/data/misc/bluetooth/libl2hcV2.so`、
  `/data/adb/modules/l2hc17/system/lib64/libl2hcV2.so`、
  `/data/adb/modules/l2hc/system/lib64/libl2hcV2.so`、`/data/local/tmp/libl2hcV2.so`。
  → 含 `/data/local/tmp`、系统目录、两个**他人模块**目录，正是 reviewer 点名的范围。
- `:40-52` `sibling_path()` 用 `dladdr` 拿自身 native library（libcodecinjector.so）的加载目录，
  拼出同目录的 `libl2hcV2.so` → 这是**从 app 自身目录加载**，是本次要保留的唯一路径。
- `:101-109` `vendor_open()`：先 sibling，再按顺序试 5 条 fallback，最多 6 次 `dlopen`。
- `:54-59` `try_open()` 失败只打 `l2hc_vendor_dlopen <0/1>`（错误码标志），**日志里不带路径**，
  事后无法从 logcat 判断到底翻了哪些目录。

另：华为 so 本体 `app/src/main/jniLibs/arm64-v8a/libl2hcV2.so`（216632 B）在 `git ls-files` 里。
reviewer 的 R1.1（so 不得进仓库）**本次不做**——用户决定 so 保留在 app 里。

**结论：管理员说的"乱翻目录"属实，且不是 PR 独有，当前 main 同样如此。本轮 A2/system scope 移除没碰 so 链路。**

## 2. 决策记录（2026-12-14 用户拍板）

| 项 | 决定 |
|---|---|
| R1.1 so 去留 | **保留**在 `app/src/main/jniLibs/arm64-v8a/`，打包进 APK。洁净室替代 so 归独立项目，不在本 PR 范围。 |
| R1.2 加载路径 | **只从 app 自身目录加载**（保留 `sibling_path()`）；删除 `kFallbackPaths[]` 全部 5 条公共/他人目录。不引入外部固定路径。 |
| R1.3 so 缺失降级 | so 打包在 APK 内，只要 APK 完好 so 必存在；native 侧 `bind_codecs()` 已有过滤兜底。**Java 侧降级本次不做**（详见 §4）。 |

取舍说明：此决策满足 reviewer 的核心诉求（不再翻 `/data/local/tmp`、系统目录、他人模块目录），
但不满足其字面要求"so 不进仓库 / 用户自己放固定路径 / 找不到就跳过"。这是用户在知情下的选择。

## 3. 实施（R1.2，单变量 + 可回滚）

只改 `codec-l2hc/src/main/cpp/l2hc_vendor.cpp` 一个文件：

1. 加开关 `constexpr bool kAppLocalSoOnly = true;`（false = 恢复现状，保留 5 条 fallback）。
2. `vendor_open()` 里：
   - 保留 `sibling_path()` → `try_open(sibling)`（从自身 native lib 目录加载）。
   - 仅当 `!kAppLocalSoOnly` 时才执行 `kFallbackPaths[]` 循环（回退分支，默认不进）。
   - 更干净的做法（可选）：把 5 条路径数组连同循环体一起置于 `if (!kAppLocalSoOnly)` 内，
     编译期常量折叠后 `kAppLocalSoOnly=true` 的构建里公共路径字符串不进 so。
3. `try_open()` 失败日志带上路径：`info("l2hc_vendor_dlopen", ...)` 改为输出所尝试的路径标识，
   便于事后从 logcat 确认只尝试了自身目录一条。需确认 `port::info` 的签名是否支持字符串参数；
   若只支持 int，则改为打点 `l2hc_vendor_dlopen_local=1` 区分自身目录尝试。

**改动面**：1 个 native 文件，约 10 行。不动 Java、不动 scope、不动 SSC/AAC-ELD。

## 4. 为什么 R1.3 的 Java 侧降级本次不做

关键架构事实（已核实）：Java 与 native 是**两套独立注册**。

| 层 | 注册点 | 是否看 so 可用性 |
|---|---|---|
| native | `stack.cpp:584-598 bind_codecs()` → `l2hc_codec.cpp:27-42 bind_encoder()` → `vendor_open()` | **会**：`vendor_open()` 失败 → `bind()` 返回 false → L2HC 不进 `set_codecs()` |
| Java | `PortRuntime:50 CodecTypes.installCreateFromType()`、设置进程 `SettingsCodecBridge` | **不会**：无条件注册 L2HC codec type / 列表项 |

- so 打包在 APK 内（`jniLibs`），只要 APK 正常安装，so 必然存在 → "找不到 so"在本次方案下几乎不会发生。
- 万一真缺失（APK 损坏/so 被删），native 侧 `bind_codecs()` 已保证 L2HC 不注册编码器，栈不会选到无编码器的 L2HC。
- Java 侧让设置隐藏 L2HC 需跨进程信号（设置进程不 `loadLibrary`，`PortRuntime:71-73` 仅 BLUETOOTH 分支），
  要改 `CodecFeature` 接口 + 两处 install，改动面远大于本次诉求，收益仅在"APK 自带 so 也缺失"的边缘场景。
- 结论：本次只做 R1.2；R1.3 的 Java 降级作为可选后续，若 reviewer 坚持再单独做。

## 5. 验收

- 静态：`grep -E '/data/local/tmp|/data/adb/modules|/system/lib64|/data/misc/bluetooth' l2hc_vendor.cpp`
  在无 fallback 的构建里应无命中（若保留在回退分支内，需说明开关默认关闭）。
- logcat：`l2hc_vendor_open` 正常（so 从自身目录加载成功），不出现公共目录尝试打点。
- 真机：当前设备（APK 自带 so）L2HC 首连/重连 48k/96k 有声不回归，`deviceIds` 蓝牙、`state=STARTED`。
- 回退验证：`kAppLocalSoOnly=false` 编译后行为与改前一致（可选，仅验证开关有效）。

## 6. 实施状态

- [ ] R1.2 代码改动（待用户确认后动手）
- [ ] 编译装机 + 真机回归
- [ ] TODO.md R1.2 勾选、R1.1/R1.3 标注本次决策
