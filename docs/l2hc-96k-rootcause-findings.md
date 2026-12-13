# L2HC clean-room 96 kHz root-cause findings (固化结论)

状态：调查分支 `clearroom`。产品默认产物仍为基线 `cfcaa2da…`，
所有实验宏默认 0，48 kHz 不受影响（宏均有 `N==960` 守卫）。未装机、未合 main。

本文件是 `cleanroom-playback-test-plan.md` §43-69（约 2900 行实验记录）
的精炼固化版。目标：让后续接手者不用重读全部实验日志即可继续。

## 1. Oracle 基础设施（可信、可复现）

- **设备 oracle**：`tools/cleanroom-encoder/decode_oracle.c` + `oracle_regress.sh`。
  用华为 so 解码 clean 帧，与确定性 PCM 算 corr。华为帧 corr=1.0000，
  clean 基线 96k corr≈0.034，48k corr≈0.99。
- **纯软件 oracle**（无需 Android 设备，Ubuntu 上）：
  `~/l2hc_re/` 下 `gen_frame_host.c`（gcc 生成 clean 帧）+
  `L2hcDecode.java`（unidbg 加载华为 so 解码）。两者与设备 oracle 逐值一致。
- **bit-exact 工具链**（本会话核心资产）：
  - `L2hcPackBits.java`：hook `PackBits64`，导出华为编码一帧的全部写位指令
    `(value,len)`，共 1492 条。
  - `trace_clean.c` + `CLEANROOM_TRACE_BITS` 宏：导出 clean 的写位指令。
  - `replay_bits.c`：重放指令流生成帧。验证：重放华为 1492 条指令 →
    md5 `8e852ec3f06040a9e6bce3c18a22de0c` 与华为真帧逐字节一致。
  - **结论**：只要指令流相同，帧就 bit-exact。所有修复都能逐 bit 验证。

## 2. 已确证的根因（按 corr 贡献排序，全部有实证）

| # | 根因 | 修复宏 | corr (累计) |
|---|---|---|---|
| 0 | 基线 | — | 0.034 |
| 1 | 加窗对齐：华为当前帧放 offset 600 (=N−360历史)，clean 放 960 | `CLEANROOM_FIX_96K_ALIGN=600` | 0.19 |
| 2 | MS 折叠：华为 `gain5bit=(ms<<4)\|(gain+8)`，无独立 ms 位 | `CLEANROOM_FIX_96K_CTRL=1` | 0.47 |
| 3 | 表索引位置：华为每声道 SF 后立即写 3×2bit 表索引 | `CLEANROOM_FIX_96K_TBLORDER=1` | 0.51 |
| 4 | gain 决策：华为 gain=−8（精细量化），clean=11（粗） | 强制值验证 `CLEANROOM_FIX_96K_GAIN_FORCE=2` | 0.80 |
| 5 | psy 模型 + 华为主表 | 硬编码表验证 | 0.82 |

关键中间证据：
- 华为 `Mdct(clean win_in)` == clean cos-MDCT，corr=1.0000 → MDCT 算法等价，
  排除所有"FFT vs cos 算法差异"推测。
- 华为全核心量（SF/BD/q/gain）注入 clean 打包，corr 仅 0.53~0.60 →
  打包层字段顺序不同，非数值问题。
- 华为码流字段顺序（hook 所有 Pack*）：每声道
  `control→SF→1tup→2tup→4tup→sign→residual` 交织。

## 3. psy 模型数学形式（100% 确定，hook 验证）

```
psy[b]        = 从频谱算出的原始 SF 数组（固定，不随 gain 变）
BD[b]         = max(psy[b] − scale_ch, 0)
quant_scale[b]= min(psy[b], scale_ch)
```
验证：ch0 scale=8 → BD=[10,11,11,13,...]；ch1 scale=12 → BD=[4,5,8,9,...]，
与华为逐值一致。**华为左右声道用不同 scale**；clean 用单一 global_gain。

华为最终 `quant_scale` 数组 ≈ 12（全局，高频个别 13）。

## 4. 未解决 / 下一步

1. **每声道 scale 自动收敛**：现靠强制值验证。需在 clean 实现华为的
   per-channel gain 循环（反汇编：初值−8，超预算则 frac++/gain++，
   每轮 CalcPsyScale→CalcQuantScale→UpdatePsyQuantScaleQuater）。
   三个 psy 函数已逆向（§53/66/67）：`CalcPsyScale`=`max(psy_in,sf+add)`clamp−8；
   `CalcQuantScale`=`abs(psy−sf)`；`UpdatePsyQuantScaleQuater`(0x17840,0x368B)
   是最复杂的 band 联合迭代，尚未逐指令翻译。
2. **spec 缓冲对齐**：dump 华为第6次 QuantMDCT 的 spec 与 clean mdct_buf
   corr=0.028，判断是 dump 时机/指针问题（非真实算法差异），需换方法重新定位
   华为量化真正用的 spec 缓冲。
3. 达到 bit-exact / corr≥0.95 的完整产品级修复。

## 5. 复现命令

```bash
# 基线确认（应等于 cfcaa2da…）
bash tools/cleanroom-encoder/build.sh /tmp/base.so && md5sum /tmp/base.so
# 三个已证结构修复
EXTRA_CFLAGS="-DCLEANROOM_FIX_96K_ALIGN=600 -DCLEANROOM_FIX_96K_CTRL=1 -DCLEANROOM_FIX_96K_TBLORDER=1" \
  bash tools/cleanroom-encoder/build.sh /tmp/fix.so
# /oracle 验证见 cleanroom-playback-test-plan.md §45
```

## 6. 结论

96k 问题是**内核级算法缺失**（整套 psy 量化模型 + 3 个结构 bug），
比参数 bug 深得多。已定位到数学层面、工具链完备。完全修复需继续实现
psy 联合迭代 + spec 对齐，是边界清晰但有实质工作量的任务。
