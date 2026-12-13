# L2HC 编码器开源化可行性调研（2026-12-13）

## 背景与问题

`libl2hcV2.so`（华为专有二进制，216632 字节）打包在仓库里，是 PR #2  upstream 合并的授权障碍：
上游 `wxxsfxyzm/CodecInjector` 是 GPLv3 项目，1.0.5 发布说明明确"不再包含专有二进制"。
本调研回答：能否像 SSC 一样，用开源/clean-room 编码器替换掉这个专有 so。

## SSC 的先例（对照物）

SSC 走了"逆向格式 → 开源重写"的路：
- 逆向确认 SSC 本质是 libopus CELT + 若干改动（22 频段、24-bit range coder、无 postfilter、
  4 字节帧头等），见 `codec-ssc/src/main/cpp/open/ssc_format_rules.h`。
- 打包 `third_party/opus`（BSD）+ 379 行格式改造层，零专有二进制。
- **关键验证**：写了测试解码器逐符号读通三星编码器的流；帧长在每个码率都与三星一致；
  Galaxy Buds4 Pro 全码率真机验证有声。
- 结论：逐位一致是 SSC 去掉专有 so 的前提，验证充分。

## clean-room L2HC 实现的现状

候选：`L2HC-native-linux` v1.1.1（`G:/L2HC/L2HC-native-linux-main`，MIT，作者 darakcheeff）。

- **逆向深度**：`docs/DSP_ALGORITHM.md` 有 21 个函数的 Ghidra 映射表（含 ELF 偏移，如
  `EncodeMDCTCountBits@0x3e084`），连华为的 overflow 截断缺陷都建模了。另有
  `BITSTREAM_FORMAT.md`（176 行逐位帧结构）和 `L2HC_SPECIFICATION.md`（319 行）。
- **规模**：`l2hc_native.c` 1196 行 + 表 1270 行，29 个函数 / 24 张表，状态结构 27344 字节。
  华为 so：`.text` 128KB、`.rodata` 38KB、状态结构 91688 字节（带 magic `0x49825349`
  和多个 `0x5a5a5a5a` 自校验哨兵）。
- **性能**：宣称 >40x realtime（10ms 帧约 0.23ms，x86_64），benchmark 测试现成；
  只有 C stdio/stdlib/string/math 依赖，NDK 可直接编译。
- **它自己的验证标准**：`tests/test_correctness.c` 只检查帧长 400 字节 + sync byte `0x5c`，
  **从不与华为输出做逐字节比对**。README 里所有 "identical to" 指帧结构/发包行为，不是编码字节。

## 逐位对比实验（本次实测）

### 方法

- 用 NDK 30 的 clang 21 把 clean-room 源码编成 aarch64 so，导出与华为 so 同名的
  `AudioL2hcEnc*` 4 个 ABI 符号（`GetSize/Init/SetParam/Apply`），布局与
  `codec-l2hc/src/main/cpp/l2hc_vendor.h` 的 `VendorParams`(16B)/`VendorIo`(88B) 一致。
- 测试程序 `.cache/bitmatch_test.c`（未提交）：dlopen 两份 so，喂**完全相同的确定性 PCM**
  （clean-room correctness 测试用的双正弦波，24-bit packed stereo，480 帧样本），
  48 kHz / 24-bit / 2ch / 480 frame / 320 kbps，各编码一帧，dump 到文件逐字节比较。
- 注意：必须动态链接（`-static` 会把 libdl 编成 stub，dlopen 失败）。
- 环境：真机 2509FPN0BC / Android 17 / arm64-v8a；adb shell 无 root，产物放 `/data/local/tmp/` 可执行。

### 结果

```
[HUAWEI] GetSize=91688  Init=0  SetParam=0  Apply=0  out_bytes=400
[CLEAN ] GetSize=27344  Init=0  SetParam=0  Apply=0  out_bytes=400
DIFF bytes: 391 / 400, first at offset 1
head huawei: 5c 4a 3e 1d da 55 a5 c9 ...
head clean : 5c 49 be 6f b8 4e ea 49 ...
```

逐段差异分布：

```
offset   0- 39: 34/40 diff   ← header + scale factor 区就几乎全不同
offset  40-399: 几乎 100% diff
total same bytes: 9 / 400
header21: huawei=0x0b8947  clean=0x0b8937（只差低位）
```

尾部 padding 模式也不同：华为 `6a 95 6a 95 ...`，clean-room `66 66 66 66 ...`。

### 结论

- 两者都能正常驱动（400 字节、sync byte 正确），但码流内容 **97% 不同**。
- 差异从头 21bit 就开始、全帧均匀、连 padding 模式都不同 → **不是浮点末位精度差，
  是量化/表选择/状态机的系统性决策差异**。
- 印证了老项目 `REVIEW-20261107.md` 的记录："clean-room 码流与华为逐位一致性从未验证"，
  且本次实测结论是**不一致**。

## 选项评估

| 方案 | 做法 | 判断 |
|---|---|---|
| A. bit-exact 开源重写 | 反编译华为 so，逐函数对照改 clean-room | 技术可行（Ghidra 11.2.1 + llvm-objdump 齐全），但 clean-room 作者已逆向过一轮（21 函数映射）仍差 391/400；华为状态结构/表规模大一个数量级。属"重写整个编码器"级项目，无 bit-exact 收敛保证。**过早投入** |
| B. 验证非 bit-exact 能否出声 | 把模块 so 临时换成 clean-room，真机连耳机播一段 | 小时级、一锤定音。**bit-exact 可能不是出声的必要条件**——SSC 追求逐位是为复刻音质，L2HC 只要能出声且音质可接受就够 |
| C. 维持现状 | PR 中写明"编码器请从华为设备自行提取" | 零技术风险；授权问题交给用户和 maintainer（上游 issue #1 作者明确说缺的就是编码器 .so 或开源实现） |

## 建议

先做 B（换 so 真机出声验证）。若不能出声，再逐段定位差异到具体函数；确认是系统性不同后才决定是否投入 A。
老项目记录"回落 clean-room 时没声音"，但那可能与当时 441/882 帧长参数被拒有关，不一定是码流本身问题——需要实测。

## 状态

- 未改任何项目代码/文档（本次纯调研）。
- 真机 `/data/local/tmp/` 留有产物：`bitmatch`、`libl2hcV2.so`、`libl2hc_clean.so`、
  `frame_huawei.bin`、`frame_clean.bin`。
- 测试源码 `.cache/bitmatch_test.c`（未提交，被 .gitignore 忽略）。
- 编译命令（可复现）：
  - clean-room so：`clang --target=aarch64-linux-android24 -shared -O2 -lm -fPIC -I include -I src -fvisibility=default src/l2hc_native.c -o libl2hc_clean.so`
  - 对比程序：`clang --target=aarch64-linux-android24 -O2 -lm -ldl bitmatch_test.c -o bitmatch`（**不要 -static**）
