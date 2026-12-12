# CodecInjector 排查结论（2026-12-12）

> 一页总结。设备：小米 17 Pro Max / HyperOS 4 / 2509FPN0BC / Android 17，蓝牙耳机 HUAWEI FreeClip 2。
> 详细推演见 `direction-a2-full-cycle-plan.md`、`direction-a-output-rebuild-plan.md`、`HANDOVER.md`。

## 一句话结论

**核心 P0 bug 已修复并闭环**：坏路径（物理重连 → 首次配置落 AAC → 切 L2HC 撞 MIUI
`Ignore calling startSession()`）下，A2 方案用 L2HC 状态一致地重建 framework 原生
a2dp output/patch。12:44 实测「坏路径复现 + A2 修复 + 用户耳朵确认正常」三者齐全；
2 分钟长暂停后流自动恢复，无需任何续命。

## 1. 问题与根因

- **现象**：断连重连后首次 A2DP SET_CONFIG 落 AAC，再切 L2HC 时无声/扬声器出声；冷启动直连健康。
- **根因链**：首次配置落 AAC → APM 用 AAC 建 output → L2HC 迟到 → framework 走 same-device
  config-change → MIUI 打印 `Reconfig done - Ignore calling startSession()` →
  **AudioFlinger 侧从未建 `[bluetooth] audio patch`** → PCM 无出口 → 路由掉扬声器 `[3]`。
- **已证伪**：P3（改 codec 选择，来不及）、P2、B 实验（拒绝 AAC SET_CONFIG 后仍重选 AAC）、
  「L2HC 掉出 selectable」（真正原因是它比 AAC 迟到）。方案 3（接受 AAC 降级）与 C 方向永久拉黑。
- **决定性认识**：病根不在栈选哪个 codec，在 framework/APM 没用 L2HC 重建 output/patch。

## 2. 修复：方向 A2

`core/.../OutputRebuildProbe.java`，门控在 `getCodecWithFallback` hook（BrokerHandler 线程）：

```java
codec == CODEC_L2HC (0x7f000000) && sLastA2dpCodec == CODEC_AAC && !sInForce
  → makeA2dpDeviceUnavailableNow(address, AAC, false)   // APM DISCONNECT + inventory 清集合
  → makeA2dpDeviceAvailable(btInfo, L2HC, "codecinjector_a2") // APM AVAILABLE + 建 a2dp output/patch
```

- **开关**：`FORCE_FULL_CYCLE=true`、`FORCE_L2HC_AVAILABLE=false`；Q6 `kSessionRestartOn=true`
  （`stack.cpp:145`，不把 `session_started` 当触发前置，因首次 AAC 走 hardware offload 不过 hook）。
- **配套**：双 hook + `onSystemServerStarting` 回调（libxposed 的 `onPackageReady.isFirstPackage`
  在 system_server 恒 false）；scope.list 用 `system` 关键字（非 `system_server`）。
- **门控纯运行时 codec 切换，不写设备白名单**（用户约定）。

## 3. 决定性证据（12:44 完整复现闭环）

```
12:44:14.731  codec_fallback AAC                    ← 首次落 AAC
12:44:15.435  Ignore calling startSession()         ← 坏路径指纹，确认真复现
12:44:15.441  session_restart a=0 b=96000            ← Q6 命中
12:44:15.481  stage=outfix unavailable(AAC)          ← A2 cycle 命中
12:44:15.495  [bluetooth] createAudioPatch            ← patch 建成
12:44:15.503  stage=outfix available_l2hc
12:44:16.581  player deviceIds:[490]                  ← 蓝牙，非 [3]
12:44:17.232  source STARTED 1track + l2hc_frame_bytes 240B ×4  ← PCM 在写
```
**用户耳朵确认「正常」**。这是项目开始以来第一份「复现 + 修复 + 耳朵」三者齐全的样本。

## 4. 流健壮性：2 分钟长暂停 PASS

对照老项目脆弱流（借壳方案手工模拟 AVDTP 状态机，watchdog 每 5–60s 查 patch、
丢了就 `restart audioserver` 续命），本项目走 software datapath + framework 原生 output/patch。

```
12:48:03.539  paused → 12:50:03.710 started（暂停 2 分钟，超老项目 42s 条件）
12:50:04.218  source STANDBY → STARTED 1track（自动恢复，约 0.5s）
12:50:04.208  l2hc_frame_bytes 240B ×4（PCM 立刻在写）
全程 0 次 releaseAudioPatch、0 次 audioserver restart、0 次 BT 重连
deviceIds:[490] 蓝牙
```
**判定：不需要续命，流健壮。** 检测脚本 `.cache/check_stream_health.py` 可复用。

## 5. 扬声器短窗（00:10:08）—— 判定不修

- 现象：A2DP 掉 `[3]` 约 7 秒后 A2 命中恢复。门控当时未激活，因该窗口**无 codec 身份切换**。
- **定性被用户两次纠正后定稿**：00:09:43 `BOOT_COMPLETED` 广播刚投递，这是**开机最初几十秒**。
  蓝牙 `has died: psvc PER (isCrashing=false fromBinderDied=true)` 是开机期 Binder 对等端死亡连带，
  **不是崩溃、不是内存不足、不是模块 hook**（`umms_selfcheck` 是开机例行清理）。
- 不修理由：开机期进程 churn 非常规断连场景，开机时用户不会在放音乐，实际无感知；
  新增高风险管理控维度收益低。方案 A/B/C 见 A2 文档 §8（未落代码）。

## 6. 唯一判据与约定

- **唯一可信判据**：用户耳朵 + `dumpsys audio` 的 player `deviceIds`（非 `[3]`）。
  栈/HAL/Q6/APM 日志单独不算成功。
- 方案 3、C 方向永久拉黑；门控不用白名单；单变量 + 编译期开关可一键回退；
  改代码前先落盘过目。装机前备份在 `.workbuddy/backups/ci_before_a2*.apk`。

## 7. 剩余可选项（非阻塞，默认不做）

1. 关 `FORCE_FULL_CYCLE` 做一次阴性对照（理论上应复现扬声器），把修复 causality 钉到 100%。
2. 若坚持覆盖开机短窗：方案 A（available 补 L2HC 对齐），但需先解决"进程重启后协商状态从哪来"
   （可从 Echo 持久化最后协商 codec 读），另立方案。

**当前状态**：核心 bug 已修 + 流健壮，两条主结论均闭环；未改任何开关、未写新代码。
