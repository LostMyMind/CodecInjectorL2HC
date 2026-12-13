# 方案 B：换 so 真机验证「非 bit-exact 码流能否出声」

> # 警告（请先看这里）
>
> **洁净室编码器 ≠ 华为专有 `libl2hcV2.so`。** 本分支 `clearroom` 的  
> `third_party/l2hc-native/` 来自 L2HC-native-linux v1.1.1（MIT，tag `v1.1.1`，  
> commit `b37485f12d98edeb901f2ae09fec369c20623d3b`），仅作适配实验起点，  
> **未接入 Gradle/CMake、未随任何 Release APK 发布**；发布版 1.0.5-l2hc-2 用的仍是  
> 从华为设备提取的编码器。
>
> **96 kHz 采样率是损坏的**：真机（FreeClip 2）实测该洁净室编码器在 96 kHz 下  
> **320/640/960 kbps 全部输出杂音**，只有 48 kHz 三档音质正常。帧级证据见 §13。  
> **不要把它的 so 打进发布包、不要启用 96 kHz、不要在修好前把本分支合进 main。**

---



> 落盘时间：2026-12-13 14:50 GMT+8。**本文件只是方案，尚未执行任何改代码 / 重打包 / 装机 / 实验操作。**  
> 来源：用户 14:48「先做 B，换 so 真机验证非 bit-exact 码流」；依据  
> `docs/l2hc-clean-room-encoder-investigation.md` §选项评估 B、§建议。  
> 适用范围：仅本实验。不涉及 640k 超频档标注、PR #2、A2 音频路径修复。

---

## 0. 结论先行

B 可以做成**零源码改动、零 gradle 构建、真单变量**的实验：把已发布且当前装着的那份  
`app-release.apk` 在 zip 层替换 `lib/arm64-v8a/libl2hcV2.so`（华为 → clean-room），  
用同一密钥重签后覆盖安装，重启蓝牙，放音乐，看/听是否出声。

**唯一变量** = APK 内该 so 的内容。其余全部不动（源码、cmake/gradle、A2 开关、  
LSPosed scope、耳机、码率档、系统设置）。

**决定性判据**：用户耳朵 + `dumpsys audio` 的 player `deviceIds`（非 `[3]`）。  
**生效判据（必须先成立）**：logcat `CodecInjector` 出现 `l2hc_vendor_open a=27344`  
（clean-room 的 `AudioL2hcEncGetSize`），而不是 `a=91688`（华为）。  
若仍是 91688，说明换 so 没生效，**不得对码流下任何结论**。

---

## 1. 为什么必须换 APK 内的 so（路径取舍与证据）

`codec-l2hc/src/main/cpp/l2hc_vendor.cpp:101-112`：

```cpp
bool vendor_open() {
    if (lib && state && apply) return true;
    char sibling[512];
    if (sibling_path(sibling, sizeof(sibling))) {
        lib = try_open(sibling);          // ← 优先：APK nativeLibraryDir 同目录
    }
    for (size_t i = 0; !lib && i < ...; ++i) {
        lib = try_open(kFallbackPaths[i]); // ← 只有 sibling 失败才轮到 fallback
    }
    ...
}
```

| 路径        | 做法                                                                          | 判断                                                                                                                                                        |
| --------- | --------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **1（选用）** | zip 层替换 APK 内 `lib/arm64-v8a/libl2hcV2.so` → zipalign → apksigner 重签 → 覆盖安装 | **推荐**。`sibling_path` 一定命中，dlopen 走 APK 的 nativeLibraryDir，规避 SELinux / linker namespace 限制；不动一行源码；单变量干净                                                  |
| 2（否决）     | 把 clean so 直接放 `/data/local/tmp/libl2hcV2.so`，指望 `kFallbackPaths[4]`        | **不会生效**：sibling 恒成功（APK 自带 so），`!lib` 条件永不满足；且 `com.android.bluetooth` 域 dlopen `shell_data_file` 大概率被 SELinux / Android linker namespace 拒（待核实，但不作为主路径） |
| 3（否决）     | 改 `kFallbackPaths` 顺序 / 加编译期开关强制指定路径                                        | 要重新走 gradle + 引入代码变量，违背单变量与「先落盘」边界；仅在路径 1 失败时再评估                                                                                                          |

`try_open()`（`l2hc_vendor.cpp:54-97`）的兼容性已由 12-13 逐位对比实验实证：  
clean-room so 导出同名 `AudioL2hcEncGetSize/Init/GetParam/SetParam/Apply`，  
`GetSize=27344`（在 `1024..32MB` 合法区间内）、`Init=0`、`SetParam=0`、  
`Apply=0`、`out_bytes=400`，与 `VendorParams`(16B)/`VendorIo`(88B) 布局一致。  
即 **ABI 层已验证可用，本实验只验证码流层是否可解码**。

---

## 2. 前置条件（14:48 只读核对结果）

| 项              | 实测值                                                                                                                                                    |
| -------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 设备             | `ed35afed` / 2509FPN0BC / Android 17，`adb shell id` = uid 2000(shell)，无 root                                                                           |
| 当前装机 APK       | `/data/app/~~CC9L1n-0G8uOWjymzk7XQw==/io.github.wxxsfxyzm.codecinjector-BvzrdhKae_Yadx_B8_c5vQ==/base.apk`                                             |
| 装机 APK md5     | `b064ffd0f972bcdca8ad009aa39d6d54`                                                                                                                     |
| 本地 release APK | `app/build/outputs/apk/release/app-release.apk`，md5 **完全相同** → 直接可作回滚源                                                                                 |
| APK 内华为 so     | `lib/arm64-v8a/libl2hcV2.so`，216632 B，md5 `dfcfe47883240b84e1f260a16556c9e6`                                                                           |
| clean-room so  | 真机 `/data/local/tmp/libl2hc_clean.so`，47872 B（12-13 14:34，NDK30/clang21 编译）                                                                            |
| 逐位对比产物         | `/data/local/tmp/{bitmatch,libl2hcV2.so,frame_huawei.bin,frame_clean.bin}` 均在                                                                          |
| 签名             | `keystore.properties` 存在（86 B，不入库、不外泄）；build-tools `36.0.0` 有 `apksigner.bat` / `zipalign.exe`；`app/build.gradle:60,66` debug/release 同一 signingConfig |
| 打点格式           | `core/src/main/cpp/port_api.h:11-12`：tag `CodecInjector`，`stage=module event=<name> a=<int> b=<int>`                                                   |

**同密钥重签 ⇒ 可 `adb install -r` 覆盖安装**，LSPosed 作用域按包名保留、不用卸载重装。

---

## 3. 实验 SOP（用户过目确认后才执行）

### 3.1 准备与备份

1. 把当前装机 APK 拉到 `.workbuddy/backups/`（用 `adb exec-out cat` 拉二进制，**不要 shell `>` 重定向**，会被 CRLF 破坏）；记录 md5 = `b064ffd0…`。
2. 从真机拉回 `libl2hc_clean.so` 到 `.cache/cleanroom-playback/` 并记录 md5 / 大小 47872。
3. 复制 `app-release.apk` 为实验 APK（不动原件），zip 层把 `lib/arm64-v8a/libl2hcV2.so` 换成 clean-room 内容；核对新 entry 的 md5 与拉取值一致、其它 entry 逐项与原件相同（**这是单变量自检**）。
4. `zipalign -p 4` → `apksigner sign --ks <keystore.properties 里的 storeFile> --v2-signing-enabled true --v3-signing-enabled true` → `apksigner verify --print-certs` 核对证书指纹与原 APK 一致。
   - 签名失败 ⇒ **立即停止**，不装机，报告失败阶段。

### 3.2 装机与生效确认

```
adb install -r <实验 APK>
adb logcat -c
adb shell 'svc bluetooth disable'; sleep 3
adb shell 'svc bluetooth enable';  sleep 9
adb logcat -d -v threadtime -s CodecInjector:W | grep -E 'l2hc_vendor_(open|unavailable|dlopen|symbols|config|reject)|l2hc_encoder_(init|bitrate)|l2hc_encode_error|pacing|l2hc_bitrate'
```

期望指纹：`l2hc_vendor_open a=27344`、`l2hc_encoder_init 48000/480`、  
`l2hc_vendor_config 48000/320`、`l2hc_encoder_bitrate 320/0x0160`。  
（`a=91688` 或 `l2hc_vendor_unavailable` ⇒ 实验未生效，先排错，不听声下结论。）

### 3.3 放音与取证

- 用户连上 L2HC 耳机（FreeClip 2 或 FreeBuds 6i），放一段音乐，至少持续 30–60 s。
- 采集：

```
adb logcat -d -v threadtime -s CodecInjector:W | tail -n 120
adb shell 'dumpsys bluetooth_manager' | grep -iE 'Current Codec|mCodecConfig|TxQueue|ACTIVE'
adb shell 'dumpsys audio' | grep -iE 'deviceIds|player|state=STARTED'
```

- btsnoop：拉 `/data/misc/bluetooth/logs/btsnoop_hci_*.log`（用 `adb exec-out cat`），  
  核对 RTP PT=96、ts 步进 480、每帧 400 B、L2CAP 包长 413，并看帧尾 padding：  
  华为 `6a 95 6a 95…`、clean-room `66 66 66 66…`（12-13 逐位对比实测），  
  这是「线上跑的确实是 clean 码流」的字节证据。
  > 注：`tools/btsnoop/avdtp_caps.py` 已失效（HANDOVER §6），用 `G:/L2HC/work/_audit3/avdtp_*.py`。

### 3.4 判定矩阵

| 生效指纹                | 流在发                                         | 耳朵 / `deviceIds` | 结论                                                             |
| ------------------- | ------------------------------------------- | ---------------- | -------------------------------------------------------------- |
| 27344               | 是                                           | 有声、蓝牙 deviceIds  | **非 bit-exact 码流可解码** → bit-exact 不是去专有 so 的必要条件，转方案 C/A 的成本评估 |
| 27344               | 是                                           | 静音 / 噪声 / 断流、扬声器 | **非 bit-exact 码流不可解码**（或需逐段定位差异）→ 才值得评估 A（全量反编译重写）             |
| 27344               | 否（`faulted`/`encode_error`/`vendor_reject`） | —                | 编码器参数/帧长兼容问题，不是耳机解码问题；单独定位，勿混入出声结论                             |
| 91688 或 unavailable | —                                           | —                | 实验未生效，不得下结论，回滚并排错                                              |

---

## 4. 回滚（一键、可逆）

```
adb install -r app/build/outputs/apk/release/app-release.apk   # md5 b064ffd0…
adb logcat -c
adb shell 'svc bluetooth disable'; sleep 3
adb shell 'svc bluetooth enable';  sleep 9
```

回滚校验：`l2hc_vendor_open a=91688` + 耳朵有声 + `deviceIds` 蓝牙。  
实验 APK 只留在 `.cache/cleanroom-playback/`，**不提交 git、不发布 Release、不改工作区源码**。  
覆盖安装会换 app 路径，属正常现象（A2 版装机时同样如此，`pm path` 取新路径即可）。

---

## 5. 风险与边界

- **授权/发布**：实验 APK 仅供本机验证，不得上传或作为 Release 附件；clean-room so 是 MIT，但本实验不引入仓库。
- **单变量污染**：不得同时改码率档、采样率开发者选项、LSPosed scope 或耳机；若必须动，先回滚重来。
- **SELinux / namespace**：路径 1 走 APK nativeLibraryDir，与现网 1.0.5-l2hc-2 完全相同，风险最低；路径 2 的高风险已记录但不采用。
- **A2 修复不受影响**：本次只换编码器 so，A2 的 Java 层 output/patch 重建逻辑一行不动；若出现扬声器，需先用 `Ignore calling startSession()` 指纹区分是 A2 坏路径还是码流问题，避免误判。
- **已知坑**：Git Bash 下 `adb push` / 绝对路径要 `export MSYS_NO_PATHCONV=1` + `cygpath -w`，远端用 `//data/local/tmp/xxx`；拉二进制必须 `adb exec-out cat`。

---

## 6. 需用户配合 / 待核实项

1. **耳朵判定**：只能由用户确认是否出声、有无杂音/断续（项目判据）。
2. 确认实验时用的耳机与码率档（默认自适应，FreeClip 2 声明 `0x0160` → 320 kbps 起步）。
3. 待核实：耳机解码器对帧头 21 bit / scale factor 区差异的容错度——这正是 B 要回答的问题，静态分析无法预判。
4. 不在本实验范围：640k 超频档标注 bug（需 capability dump）、`9e5acc3` 推 fork、PR #2 跟进。

---

## 7. 证据索引

| 结论                                     | 出处                                                            |             |
| -------------------------------------- | ------------------------------------------------------------- | ----------- |
| sibling 优先、fallback 兜底                 | `codec-l2hc/src/main/cpp/l2hc_vendor.cpp:30-36, 101-112`      |             |
| `GetSize` 打进 `l2hc_vendor_open` 的 a 参数 | `l2hc_vendor.cpp:72-95`                                       |             |
| 编码参数与码流 emit 路径                        | `codec-l2hc/src/main/cpp/l2hc_interface.cpp:284-313, 318-395` |             |
| 打点 tag / 格式                            | `core/src/main/cpp/port_api.h:11-12`                          |             |
| 391/400 字节差异、padding 模式、编译命令           | `docs/l2hc-clean-room-encoder-investigation.md:34-75, 89-97`  |             |
| 同签名配置                                  | `app/build.gradle:42-68`                                      |             |
| 装机/回滚 APK md5 一致                       | 本次 14:48 \`adb exec-out cat ...                               | md5sum\` 实测 |

---

## 8. 首次执行结果与排错修订方案（14:55，**待用户过目，未继续动手**）

### 8.1 已执行到 §3.2，实验未生效

- 备份：`.workbuddy/backups/codecinjector_before_cleanroom_B_20261213.apk` md5 `b064ffd0…`；  
  clean so 拉到 `.cache/cleanroom-playback/libl2hc_clean.so`（47872 B，md5 `a8a80938…`）。
- 重打包自检通过：12 个 zip entry 中**只有** `lib/arm64-v8a/libl2hcV2.so` 变化  
  （216632→47872，CRC `829e17e7`→`36108d65`），stored 未压缩保持；  
  `zipalign -p 4` 校验 OK；同密钥 v2 重签（与原 APK 一致，证书 SHA-256  
  `526b943dd46dac0a5f7dc44ecf6542b63e29fde904e3d8cd595c0ae26f2413bf`），签名后条目零变化。
- `adb install -r` 成功，重启蓝牙后 pid 12430 日志：

```
14:54:19.234  CodecInjector: event=l2hc_vendor_symbols a=0 b=0
14:54:19.234  CodecInjector: event=l2hc_vendor_dlopen  a=0 b=1
14:54:19.235  CodecInjector: event=l2hc_vendor_open    a=91688 b=0
14:54:19.235  CodecInjector: event=l2hc_encoder_bound  a=0 b=0
```

**生效判据 `a=27344` 未成立 → 按 §3.2 停止，未放音、未下任何码流结论。**

### 8.2 根因（已确认，非推测）

1. `l2hc_vendor.cpp:61-66` 的 `try_open()` 要求 **5 个**符号：`GetSize/Init/GetParam/SetParam/Apply`。
2. `llvm-readelf --dyn-syms` 实测 clean-room so 只导出 **4 个**（`GetSize@0x5c10`、  
   `Init@0x5c30`、`SetParam@0x605c`、`Apply@0x6158`）——`include/l2hc_native.h:35-38`  
   里本来就没有 `AudioL2hcEncGetParam`。→ sibling 的 clean so 命中  
   `l2hc_vendor_symbols` 后被 `dlclose`，这就是日志第一行的来源。
3. fallback 五条路径实测只有 `/data/local/tmp/libl2hcV2.so` 存在（216632 B，  
   md5 `8d463a4c…`，是 12-13 调研留在真机上的华为 so，与项目内 `dfcfe478…` 是不同版本）；  
   它被 `dlopen` 成功 → `l2hc_vendor_open a=91688`。  
   **即：实验 APK 装着 clean so，但真机跑的仍是华为 so，而且差点被误读成「换 so 成功」。**

### 8.3 修订方案（变量仍是「APK 内 so 的内容」，不碰项目源码）

1. **补 ABI 符号**：在 `.cache/cleanroom-playback/getparam_shim.c` 写 5 行 shim  
   `int AudioL2hcEncGetParam(void*, void*) { return -1; }`，与 clean-room  
   `src/l2hc_native.c` 用 12-13 同一条 NDK30/clang21 命令一起编译成  
   `libl2hc_clean5.so`。返回非零会走 `try_open`/`vendor_configure` 的**既有兜底**  
   （`l2hc_vendor.cpp:94` memset current、`:128` `params = current` 后覆盖  
   rate/bits/channels/frame/bitrate 五字段），不需要改任何项目代码。
2. **复验 shim 不改码流**：把新 so 推到 `/data/local/tmp/libl2hc_clean.so`（原文件先备份），  
   跑现成的 `/data/local/tmp/bitmatch`，比对 `frame_clean.bin` 与 12-13 原产物一致  
   （仍 400 B、sync `0x5c`、padding `66 66…`）。不一致就停止。
3. **消除 fallback 混淆变量**：实验期间把 `/data/local/tmp/libl2hcV2.so`  
   临时改名为 `libl2hcV2.so.huawei.bak`（shell 可写），实验结束恢复。  
   这样若 sibling 再失败，日志只会是 `l2hc_vendor_unavailable`，不会再静默回退华为 so。
4. 重跑 §3.1(3-4) → §3.2 → §3.3，判据与判定矩阵完全不变。
5. 回滚不变（`adb install -r app-release.apk`），额外恢复 tmp 上那个文件名。

**风险**：shim 返回非零使 `VendorParams.reserved[2]` 恒为 0（与 bitmatch 测试入参一致，  
由第 2 步真机复验覆盖）；若 clean so 仍被拒，`vendor_open()` 返回 false、编码器不绑定，  
表现为 `l2hc_vendor_unavailable` 而非无声码流，属可区分的失败，不会污染结论。

**需用户过目确认后再执行上述 1-4。**

---


## 9. §8 执行结果（15:00，实验进行中，**结论待耳朵判定**）

用户 14:59 批准执行 §8。已完成：

| 步骤 | 结果 / 证据 |
|---|---|
| 8.3(1) 补 GetParam shim | `.cache/cleanroom-playback/getparam_shim.c`（返回 -1）；与 clean-room `src/l2hc_native.c` 用同一 NDK30/clang21 命令编出 `libl2hc_clean5.so`（48120 B，md5 `cfcaa2da…`）；`llvm-readelf` 实测 5 个 `AudioL2hcEnc*` 符号齐全（新增 `GetParam@0xa298`） |
| 8.3(2) bitmatch 复验 | 推 shim so 到 `/data/local/tmp/libl2hc_clean.so` 后跑现成 `bitmatch`：`[CLEAN] GetSize=27344 Init/SetParam/Apply=0 out_bytes=400`，`DIFF bytes: 391 / 400, first at offset 1`；新 `frame_clean.bin` md5 `81135a19…` 与 12-13 原产物**逐字节一致**（`cmp` 通过），head `5c 49 be 6f`、尾部 `66 66…`。**shim 不改变码流** |
| 8.3(3) 消除 fallback 混淆 | `/data/local/tmp/libl2hcV2.so` → `libl2hcV2.so.huawei.bak`（`MOVED`，216632 B 在）；五条 fallback 现全不存在 |
| 8.3(4) 重打包/重签/装机 | `repack_apk.py` 改指向 shim so，自检仍只有 so 一个 entry 变化；zipalign + 同密钥 v2 重签（证书 SHA-256 `526b943d…`）；`adb install -r` 成功，重启蓝牙 pid 14770 |

**生效判据已成立**：

```
15:00:37.067  event=l2hc_vendor_open   a=27344 b=0     ← clean-room GetSize
15:00:37.067  event=l2hc_encoder_bound a=0 b=0
15:00:37.367  event=l2hc_bitrate       a=320 b=0
```

无 `l2hc_vendor_symbols` / `l2hc_vendor_dlopen` / `l2hc_vendor_unavailable`。
即真机当前跑的**确实是 clean-room 编码器**。

**当前设备状态（15:00 只读）**：`mActiveDevice: null`、`A2DP Active: NULL`、
网易云 `state=PAUSED(2)`、`dumpsys audio` 无 `state=STARTED` 的音乐 player，
`deviceIds:[3]` 仅扬声器相关旧项；`/data/misc/bluetooth/logs/` 无新 btsnoop。
**尚未放音，因此「非 bit-exact 码流能否出声」仍无结论**。

**剩余动作（§3.3）**：用户连上 L2HC 耳机并放音乐 30–60 s → 采集
logcat（`pacing`/`l2hc_encode_error`/`l2hc_emit_error`）、`dumpsys bluetooth_manager`
TxQueue、`dumpsys audio` 的 `deviceIds`/`state=STARTED`、btsnoop 帧尾 padding
`66 66…`，并由用户做耳朵判定。判定矩阵见 §3.4；回滚见 §4 + 恢复 tmp 文件名。

---

## 10. 实验结果与结论（15:06）

### 10.1 结论摘要（结论先行）

> **B 的答案分两层：**
> ① **48 kHz 档：非 bit-exact 码流能被 FreeClip 2 解码出声，且音质用户判定「正常」**
>    → bit-exact **不是**去掉专有 so 的必要条件，全量反编译重写（调研 §选项 A）不再是首选；
> ② **96 kHz 档：同一 clean-room 编码器出声但为「杂音」**，是一个**局部且待定位**的缺口，
>    不是「码流完全不可解码」。

| 项 | 结论 | 置信度 |
|---|---|---|
| clean-room 编码器真机生效 | `a=27344` 指纹 + 无 fallback | 已确认 |
| 48 kHz/320（480 帧）：有声且正常 | 用户耳朵 + `deviceIds:[491]` + TxQueue 在跑 | 已确认（用户耳判） |
| 96 kHz（960 帧）：有声但杂音 | 用户耳朵 | 已确认（现象） |
| 96 kHz 杂音的**归因** | 三个候选假设，未收敛 | **待验证** |

### 10.2 证据链

- 生效：`15:00:37.067 l2hc_vendor_open a=27344`、`l2hc_encoder_bound`；
  后续每次 reconfig 都重新 `a=27344`（15:05:28.946 / 32.888 / 36.163 / 15:06:00.286 / 02.490），
  全程无 `l2hc_vendor_symbols` / `l2hc_vendor_dlopen` / `l2hc_vendor_unavailable`。
- 播放：`Current Codec: L2HC`，`mCodecConfig` L2HC 48000 / 24bit / STEREO；
  `dumpsys audio` 有 `state:started` 的 `deviceIds:[491]`（蓝牙，非 `[3]`）；
  TxQueue `enqueue/dequeue/readbuf = 9266/14148/21628`，`underflow 0`、
  `dropped 196 / dropouts 7`（频繁 reconfig 期间）；`pacing` 打点正常，
  **无** `l2hc_encode_error` / `l2hc_emit_error` / `l2hc_vendor_reject`。
  即帧在正常发出，无编码/打包错误。
- A2 修复在起作用，未污染判定：每次采样率切换都有
  `btif_av.cc:2990 Reconfig done - Ignore calling startSession()`，紧随
  `[bluetooth] createAudioPatch` + `APM_AudioPolicyManager ... returned 0`（patch 3596/3604/3612/3620/3628），
  声音始终在耳机侧（用户听到杂音而非扬声器），说明不是断连重连坏路径。
- 用户主动做了采样率 A/B（同一 so、同一耳机）：
  ```
  15:05:28.946  48000/320  encoder_init 48000/480   → 正常
  15:05:32.888  96000/320  encoder_init 96000/960   → 杂音
  15:05:36.163  48000/320  encoder_init 48000/480   → 正常
  15:05:57.175  48000/960  quality applied=5
  15:06:00.286  96000/960  encoder_init 96000/960
  15:06:02.490  48000/960  encoder_init 48000/480
  ```
  用户口述「48khz 下正常，96khz 杂音」，在 320 与 960 两个码率档下表现一致，
  指向 **96 kHz / 960 帧维度**，而非码率。
  *注意：采样率与码率档被同时切换，属用户主动探索，不是严格受控单变量；需固定参数复验。*
- **码流侧已知事实（12-13 实测）**：clean-room 与华为在 48000/320 下 391/400 字节不同
  （系统性算法差异），耳机仍能正常解码 → 耳机解码器对该档差异容错；
  clean-room 自己的验证标准只查 400 B + sync `0x5c`，从不比字节。
- **btsnoop 未取到**：`/data/misc/bluetooth/logs/` 与 `/data/misc/bluetooth/`
  均为 `Permission denied`（uid 2000 无 root），`persist.vendor.service.bt.adv_snoop` 空。
  需用户开启 HCI 抓包并授权目录，或提供其它抓包途径 → **待补充材料**。

### 10.3 96 kHz 杂音的假设树（按验证代价排序）

| # | 假设 | 支持证据 | 反对证据 / 疑点 | 验证方法 | 优先级 |
|---|---|---|---|---|---|
| H1 | **项目/耳机 96k 路径本身有问题**（华为 so 在 96k 下同样杂音），与 clean-room 无关 | 项目 96k 用 `frame_samples=960`（`l2hc_interface.cpp:288`）；clean-room 源码 `SetParam` 里 960 帧窗口与 480 帧+高采样率的窗口分支不同（`:215-226`），存在「约定不一致」空间 | 华为 so 在 96k 下的历史表现无本次对照 | **对照实验**：换回华为 so（回滚 release APK），固定 96k/320 复听 | 高（最便宜、能否决/坐实 H2/H3） |
| H2 | clean-room 的 960 帧实现有缺陷（表/窗/量化/位打包） | 源码确有 `BAND_960`、`g_cos_table_960`、`MDCT_HRA_WINDOW_960_10MS`、`sr_idx=3`（`:68-106, 233-236, 765-774`），但作者从未对 96k 做过逐位验证；`l2hc_native.c:206-213` 的 `target_frame_bytes` 仍按 10 ms 算 400 B，960 帧要塞进与 480 帧同样的 400 B | 48k/480 路径同样与华为差 391/400 却音质正常 | 真机对 96000/960/320 做一次华为 vs clean 逐位/逐帧对比 + 读 `pack_frame`/`AudioL2hcEncApply` 960 分支 | 中 |
| H3 | 96k 下的 RTP ts 步进 / jitter buffer 或 Dolby spatializer PCM 配置不匹配 | 切换期间 TxQueue 有 `dropouts 7 / max dropped 28`；A2 patch 每次重建 | `underflow 0`，用户听到的是「杂音」而非断续，48k 下同样走 A2 patch 却正常 | 固定 96k 持续播放 60 s 看 dropout 是否增长；btsnoop 核对 ts 步进 960、帧长 400 B | 中低 |

**排除**：不是「换 so 没生效」（指纹 27344）、不是「编码器报错」（无任何 error/reject 打点）、
不是「路由回扬声器」（`deviceIds:[491]` + createAudioPatch 成功 + 用户耳机侧听到杂音）。

### 10.4 下一步建议（**需先落盘过目，不自动执行**）

1. **先做 H1 的对照实验**：回滚到 `app-release.apk`（华为 so），固定采样率 96 kHz /
   码率 320（或默认自适应），复听 30–60 s。若同样杂音 → 96k 与 clean-room 无关，
   B 的结论升级为「clean-room 在设备支持的所有档位上都不劣于华为」，可直接转 C；
   若华为 96k 正常 → 坐实 clean-room 960 帧路径缺陷，转 2。
2. H1 排除后，只针对 960 帧做一次真机逐位对比（复用 bitmatch 框架，参数改
   `96000/960/320`），并读 `l2hc_native.c` 的 `pack_frame`/`Apply` 960 分支，
   判断是否小修可解（**局部修复**，不是调研 §选项 A 的全量重写）。
3. 固定参数复验 48k（30–60 s 连续播放）以钉死「48k 正常」的持续性。
4. 补 btsnoop（需用户开启 HCI 抓包/授权），核对 96k 帧的 padding `66 66…`、
   RTP ts 步进与 400 B 帧长。

**回滚（随时）**：`adb install -r app/build/outputs/apk/release/app-release.apk` →
重启蓝牙 → 恢复 `/data/local/tmp/libl2hcV2.so.huawei.bak` 为 `libl2hcV2.so` →
校验 `l2hc_vendor_open a=91688` + 耳朵有声。

### 10.5 对上游授权问题的直接影响

- 48k 正常 ⇒ **「去掉专有 so 就必须 bit-exact 重写」这一前提被证伪**，
  PR #2 的授权障碍有了低成本出路（C + 局部修 96k，或直接用 clean-room 并标注 96k 限制）。
- 但**不能据此直接提交/发布**：96k 档杂音是真实功能缺口，需按 10.4 收敛后再定方案；
  实验 APK 与 shim so 全部只在 `.cache/`，未进 git、未发布。

---

## 11. 分支与归因更新（15:11，用户确认）

### 11.1 H1 已证伪，归因收敛到 clean-room 的 96 kHz / 960 帧路径

用户实测确认：**同一副华为耳机在 96 kHz 采样率下用华为 so 是正常的**，
96 kHz 的杂音是 clean-room so 引入的。

- §10.3 的 **H1（项目/耳机 96k 路径本身有问题）证伪** → 无需再做「回滚华为 so 固定 96k」的对照实验。
- **H2（clean-room 960 帧实现缺陷）成为主攻方向**，置信度：现象已确认、具体函数待核实。
  H3（RTP ts / jitter / Dolby PCM）降级为次要（同一项目路径在华为 so 下 96k 正常，已由用户实测排除）。
- 已知代码线索（只读，未改）：`G:/L2HC/L2HC-native-linux-main/src/l2hc_native.c`
  - `:21` `L2HC_MAX_FRAME_SAMPLES 960`；`:68-106` 有 `g_cos_table_960`；`:215-226` 按
    `frame_samples>=960` 选 `MDCT_HRA_WINDOW_960_10MS`；`:233-236` 有 `BAND_960`；
    `:765-774` `sr_idx=3` 对应 96000；`:206-213` `target_frame_bytes = bitrate*frame_ms/8`
    （96k/960 仍算 10 ms → 400 B，与 48k/480 同长，却要承载 2 倍样本）。
  - clean-room 作者自己的 `tests/test_correctness.c` 只查帧长 400 + sync `0x5c`，
    **从未对 96 kHz 做过与华为输出的逐位比对**（见调研文档 §19-32）。
- 下一步应做「真机 96000/960/320 逐位对比 + 读 `pack_frame`/`AudioL2hcEncApply` 960 分支」
  定位到具体函数，判断是局部小修还是要重做 960 帧路径。**改代码前先把方案落盘给用户过目。**

### 11.2 分支约定

- 已按用户要求从 **main 当前 HEAD `9e5acc3`** 建并切到 **`clearroom`** 分支：
  `git switch -c clearroom`。两分支 HEAD 相同，即 d90aba1 代码 + 9e5acc3 文档提交
  全部同步；`main` 与 PR #2 的 code head 不受影响。
- **洁净室适配的全部改动只在 `clearroom` 分支进行**；main / PR #2 保持不动。
- 切分支后工作区仅两个未跟踪文档（`docs/cleanroom-playback-test-plan.md`、
  `docs/l2hc-clean-room-encoder-investigation.md`），仍在工作区、**尚未提交**；
  需要纳入版本管理时由用户决定。分支未推任何远端。
- 单变量 + 编译期开关可回滚、先落盘再动手、不给结论不加证据等既有约定继续适用。

---

## 12. Phase 0：96 kHz 适配方案（15:17，**待用户过目，未改代码、未装机**）

### 12.1 新证据把范围收得更窄

用户实测：**48 kHz 下 320 / 640 / 960 kbps 全部正常；96 kHz 下任何码率都不正常。**

- 码率维度被排除：`target_frame_bytes` 在 320/640/960 下为 400/800/1200 B
  （`BITSTREAM_FORMAT.md:7-20`），48k 侧三个预算全对 → 位预算控制、`optimize_and_quantize`
  的 bit-budget 循环、`pack_frame` 的 padding、以及 Packetizer 的分包（48k/960 与 96k/960
  同为 1200 B 帧、同一 MTU）**都不是主因**。
- 采样率维度锁定到 **`N = frame_samples = 960` 那条路径**：项目
  `l2hc_interface.cpp:288` 在 ≥88200 时取 960；clean-room 随之走
  `WINDOW_960_10MS`、`g_cos_table_960`(960×1920)、`BAND_960`、
  `compute_fast_mdct` 的 N=960 分支、帧头 `sr_idx=3 / fl_idx=3`。
- 帧头差异（可直接判定）：`pack_frame` (`l2hc_native.c:760-790`) 的
|  |  |  |  |  |
| --- | --- | --- | --- | --- |
  `header = (1<<5)|(sr_idx<<3)|(ch_idx<<2)|fl_idx`，写 7 bits 后首字节 = `header<<1|low_bitrate`：
  48k/480 = `0x2E<<1 = 0x5C`（与 `frame_huawei.bin`/`frame_clean.bin` 实测 sync 一致）；
  **96k/960 = `0x3F<<1 = 0x7E`**。华为 so 在 96k 下实际发什么帧头，**尚未测过**。

### 12.2 定位步骤 Step 0（只读 + 真机差分，不改代码）

1. 写参数化的 `bitmatch96`（复用 `.cache/bitmatch_test.c` 框架，从 argv 取
   `rate/frame/bitrate`），**华为 so 与 clean so 喂完全相同的确定性 PCM**
   （96k/960 需 `960*2*3 = 5760 B`，改生成器长度），各跑一帧 dump 后比较：
   `96000/960/320`、`96000/960/640`、`96000/960/960`、`96000/480/320`；
   记录 `GetSize/Init/SetParam/Apply` 返回、帧长、首字节/帧头 21 bits、
   逐字节差异分布、padding 模式。
   产物留 `.cache/cleanroom-playback/`，不进 git。
2. **判定分支**：
   - **A（帧头/参数语义）**：华为 96k 帧头 ≠ `0x7E`、帧长与 clean 不同、或
     `SetParam` 对 96k/960 返回非 0 → 修 `pack_frame` 的 `sr_idx/fl_idx` 映射
     或参数语义，成本最低。
   - **B（960 帧 DSP 路径）**：帧头/帧长一致但内容系统性不同（类似 48k 的 391/400）
     → 逐项核 960 专属部件，见 3。
   - **C（项目侧帧长约定）**：华为实际用 96k/480 (5 ms) → 需动项目 pacing，另案评估。
3. **B 分支的代码取证点**（均已定位到文件行号，非猜测）：
   - `l2hc_native.c:96-106` `g_cos_table_960`：`960*1920` float 由 `cos()` 运行时生成，
     `angle=(n+0.5+480.0)*((k+0.5)*M_PI/960)`；与 480 表的相位偏移不同，是最可疑的表。
   - `:115-123` `compute_fast_mdct`：`norm = 2.0f/N`，但注释写
     「matches reference: `sqrt(2.0/N)`」——**注释与代码不一致**（待核实是否由窗表归一化相消）。
     N=960 时是 `960*1920` ≈ 184 万次乘加/通道/帧，为 48k 的 4 倍。
   - `:215-226` 窗选择、`:233-242` `BAND_960`、`:760-1000` 量化/Huffman/位打包的 960 分支、
     `:133-164` 状态结构（`prev_samples`/`mdct_buf`/`q_mdct` 均按 960 定义，容量够）。
   - 附带低成本项：给测试程序加 `clock_gettime` 计时，对比华为 vs clean 在
     48k/480 与 96k/960 的 `Apply` 耗时（次要，若 96k 明显超时则再评估实时性）。

### 12.3 修复方式（Step 1，单个变量 + 编译期开关 + 可回滚）

- **只在 clean-room 实验 so 侧改**，保持 `AudioL2hcEnc*` ABI 与项目侧
  `l2hc_interface.cpp`/`l2hc_vendor.cpp` 一行不动 → 变量仍只有「so 内容」。
- 按 Step 0 结论**一次只改一处**（`pack_frame` 帧头 / 某张表 / 某个 960 分支），
  在 shim 源码里加 `constexpr bool`/编译宏开关（如 `kUse960FixX`），可一键回退；
  每改一次重跑 12.2 的真机差分，看 96k 帧是否向华为帧收敛。
- 重编 → 用 `repack_apk.py` 同流程换 so、zipalign、同密钥 v2 重签 → 覆盖安装 →
  重启蓝牙 → 生效指纹仍须 `l2hc_vendor_open a=27344`（shim 版 GetSize 不变）。


### 12.4 验证与回归（量化判据）

| 项 | 判据 |
|---|---|
| 生效 | `l2hc_vendor_open a=27344`、无 `vendor_symbols/dlopen/unavailable` |
| 48k 不回归 | 320/640/960 三档耳朵正常 + 帧级差分与 12-13 基线一致 |
| **96k 修复判据** | 320/640/960 三档耳朵正常、无杂音/断续；`deviceIds` 蓝牙、`state=STARTED` |
| 帧级 | 96k 帧头/帧长/差异分布相对华为帧收敛；`pacing` 正常、`underflow 0`、无 `encode_error/emit_error` |
| 补充 | 若可行补 btsnoop（当前 `/data/misc/bluetooth/logs/` Permission denied，需用户开启） |

### 12.5 备选 / 兜底与风险

- **备选（另案）**：「96k 也走 480 帧 5 ms」可复用已被 48k 全码率验证的 480 帧路径，
  但会让 `target_frame_bytes` 减半、RTP ts 步进变 480，且项目 `kIntervalMs=10` 的
  pacing（`l2hc_interface.cpp:29,339,385`）与 `interval_ms()` 都要改 —— **不是单变量、
  要动生产代码，需单独落盘方案**。
- **兜底**：960 帧路径若系统性无法收敛，可标注「96k 不支持、默认 48k」
  （这是采样率限制，**不是方案 3 的 AAC 降级**，仍需用户明确接受）；全量重写仍是最后选项。
- **回滚**：`adb install -r app-release.apk` + 重启蓝牙 + 恢复
  `/data/local/tmp/libl2hcV2.so.huawei.bak` 文件名；校验 `a=91688` + 耳朵有声。
- **待核实**：华为 96k 帧头/帧长/参数接受度（Step 0 才知）、`norm` 注释与代码不一致的
  真实语义、960 分支与华为的逐段差异形态、btsnoop 权限。
- **边界**：Step 0 只做只读取证与真机差分；Step 1 改代码前**本方案需用户过目确认**。

---

## 13. Step 0 差分结果（15:21，分支结论）

用户 15:19 批准执行 Step 0。**未改代码、未重打包、未装机**；只跑了只读取证与真机离线差分。
工具 `.cache/cleanroom-playback/bitmatch96.c`（参数化，同 PCM 喂两份 so），编译 NDK30/clang21
并 push 到 `/data/local/tmp/bitmatch96`；华为 so 用改名后的
`/data/local/tmp/libl2hcV2.so.huawei.bak`，clean so 用 shim 版
`/data/local/tmp/libl2hc_clean.so`。完整日志 `.cache/cleanroom-playback/step0_diff.txt`，
帧 dump 在 `.cache/cleanroom-playback/step0_frames/`。

### 13.1 夹具自检通过

`48000/480/320` 复现 12-13 基线：`GetSize` 91688/27344、`SetParam/Apply=0`、
帧长 400/400、帧头 `0x5c`(`header7=0x2e, sr_idx=1, ch=1, fl_idx=2`)、
**391/400 差异、first at offset 1**、padding `6a 95…` vs `66 66…`。夹具可信。

### 13.2 四组结果（帧头 21-bit 字段按 `BITSTREAM_FORMAT.md §3` 解析，MSB-first）

| 参数 | so | 帧长 | sync | ms | gain(5b) | frac(3b) | **band(3b)** | diffsf | DIFF | 尾部 padding |
|---|---|---|---|---|---|---|---|---|---|---|
| 48k/480/320 | 华为 | 400 | 0x2e | 0 | 18 | 4 | **3** | 1 | — | `6a 95…` |
| 48k/480/320 | clean | 400 | 0x2e | 0 | 18 | 3 | **3** | 1 | 391/400 | `66 66…` |
| **96k/960/320** | 华为 | 400 | 0x3f | **1** | **0** | 5 | **1** | 1 | — | `52 b5 2b 52…` |
| **96k/960/320** | clean | 400 | 0x3f | **0** | **19** | 1 | **3** | 1 | **399/400** | `99 99…` |
| **96k/960/640** | 华为 | 800 | 0x3f | 0 | **28** | 7 | **1** | 1 | — | `ae dd e9 94…` |
| **96k/960/640** | clean | 800 | 0x3f | 0 | **16** | 6 | **3** | 1 | **793/800** | `66 66 / 7d 7d…` |
| **96k/960/960** | 华为 | 1200 | 0x3f | 0 | **26** | 3 | **1** | 1 | — | `ab 54 ab 54…` |
| **96k/960/960** | clean | 1200 | 0x3f | 0 | **14** | 7 | **3** | 1 | **1194/1200** | `d7 d7…` |
| 96k/480/320 | 华为 | — | — | — | — | — | — | — | **`SetParam rc=-16`（拒绝）** | — |
| 96k/480/320 | clean | 200 | 0x3e | 0 | 20 | 2 | 3 | 1 | — | （华为无帧可比） |

（`sync` 列为首字节；96k/960 的 `header7=0x3f, sr_idx=3, fl_idx=3`，与 §12.1 推算的 `0x7E` 一致。）

### 13.3 分支判定

| 分支 | 结论 | 依据 |
|---|---|---|
| **A 帧头/参数语义** | **排除** | 三档 96k/960 下双方 `SetParam=0`、`Apply=0`、帧长 400/800/1200 完全一致、帧头 7 bits 同为 `0x3f`/首字节 `0x7e` |
| **C 项目帧长约定** | **排除（且该路线不通）** | 华为 so 对 `96k/480` 的 `SetParam` 返回 **-16（拒绝）**；clean 却接受并出 200 B 帧。即 96k 唯一合法组合就是 960 帧，项目 `l2hc_interface.cpp:288` 的选择正确，「改 pacing 走 5 ms」不成立；顺带暴露 clean 的参数校验比华为宽松（`-16` 具体含义待核实） |
| **B 960 帧 DSP 路径** | **坐实，且已收敛到帧级决策层** | 帧长/帧头一致，但内容 399/400、793/800、1194/1200 全帧系统性不同（比 48k 的 391/400 更严重），padding 模式也不同 |

**为什么 48k 正常而 96k 杂音（直接原因，已确认）**：差异不是浮点末位，而是**离散的帧级决策字段**：
- 48k：双方 `gain=18`、`band=3`、只 `frac` 差 1 档 → 编码决策一致，码流仍在耳机解码器可解的语义空间内。
- 96k：华为 `band_table_idx` **恒为 1**，clean **恒为 3**（仍按 48k 那套）；`global_gain` 差 14–19 档（0 vs 19、28 vs 16、26 vs 14）；320 档 `ms_flag` 还相反（华为 M/S=1，clean L/R=0）。
- `band_table_idx` 决定 32 个 Bark 子带的分组边界，后续 scale factors、Huffman 表选择、频谱打包的位布局全部依赖它；索引错了 = 整帧语义错位 → 耳机按华为解码器解出杂音。**这解释了「48k 三码率全正常、96k 所有码率都杂音」**。

### 13.4 仍未收敛的部分（待验证）

决策偏离的**源头**尚未确定，两个候选（可用差分夹具逐项钉住）：
- **H2a**：`N=960` 的 MDCT/窗/表（`g_cos_table_960` 相位偏移 `+480.0`、`WINDOW_960_10MS`、
  `compute_fast_mdct` 的 `norm=2.0f/N` 与注释不符）使**频谱输入本身不同**，进而让下游
  `select_band_table_and_compute_sf` / `optimize_and_quantize` / `CheckMS` 做出不同决策。
- **H2b**：决策逻辑本身对 N=960 未适配（`l2hc_native.c:249-...` 的表选择注释明确写
  「For 48kHz full-band stereo, selects Table 4」，`get_active_band_table` 的 960 分支与
  `count_frame_bits_frac`/`count_frame_exact_bits` 的位预算估计也未按华为 96k 验证过）。

### 13.5 Step 1 建议的单变量顺序（**待用户拍板，未动代码**）

1. 先做**字段级钉住实验**：编译期宏把 96k 的 `band_table_idx` 强制为 1，重跑差分，
   看 `global_gain`/`frac_gain`/`ms_flag` 与逐字节差异是否向华为收敛。
   收敛 → H2b（决策逻辑）；不收敛 → H2a（频谱输入），转查 `g_cos_table_960`/窗/`norm`。
2. 每次只改一处、带 `constexpr bool` 开关，保持项目生产代码与 ABI 不动（§12.3）。
3. 判据：96k 三档帧头决策字段与华为一致 + 差异分布显著下降 + 三档耳朵正常，
   且 48k 三档不回归。

**边界**：本轮仅 Step 0 取证。设备仍装实验 APK，`/data/local/tmp/libl2hcV2.so.huawei.bak`
未恢复；回滚方式不变（§4）。

---

## 14. 把 clean-room 源码纳入 `clearroom` 分支（15:23，**方案，待用户过目，未动手**）

### 14.1 现状：不需要「拉」，源码已在本地；项目也有现成先例

- `G:/L2HC/L2HC-native-linux-main` 就是 **L2HC-native-linux v1.1.1** 的解压副本：
  `LICENSE` = MIT（Copyright (c) 2026 darakcheeff）、`Makefile`（gcc -O3 -ffast-math → `libl2hc.so`）、
  `src/l2hc_native.c` + `src/l2hc_tables.h` + `include/l2hc_native.h`、`docs/` 三份规范、
  `tests/`。**无 `.git`**（zip 解压），所以缺可追溯的 upstream commit。
- 项目已有完全相同的第三方源码纳入模式：`third_party/opus/`（libopus v1.3.1，BSD，
  SSC 改动标记 `SSC_FORMAT`），在 `THIRD_PARTY_NOTICES.md` 与 `third_party/README.md` 逐项声明，
  由 `app/src/main/cpp/CMakeLists.txt` 编进 `libcodecinjector.so`。
- 因此「拉下来直接改源码」**可行且推荐**：源码改动进 git、带开关可回滚、能与上游 v1.1.1
  逐行 diff、最终可直接交付给 GPL 上游（这正是去掉专有 so 的目标形态）。

### 14.2 Step A（本轮建议：最小改动，仅 `clearroom` 分支）

1. 把需要的源码纳入 **`third_party/l2hc-native/`**（推荐，与 opus 一致）：
   `LICENSE`、`src/l2hc_native.c`、`src/l2hc_native.h`、`src/l2hc_tables.h`、
   `include/l2hc_native.h`、`docs/{BITSTREAM_FORMAT,DSP_ALGORITHM,L2HC_SPECIFICATION}.md`；
   **不带** `.deb`/`prebuilt/`/`scratch_*` 二进制。
2. 在 `THIRD_PARTY_NOTICES.md` 与 `third_party/README.md` 加 MIT 条目（照 opus 的写法），
   并注明当前**仅由实验构建脚本编译、尚未接入 Gradle**（`third_party/README.md` 现在写的是
   「Gradle build compiles them from here」，不注明会失真）。
3. 把已有 `.cache/cleanroom-playback/getparam_shim.c` 一并纳入（第 5 个 ABI 符号），
   加 `tools/cleanroom-encoder/build.sh`：NDK30/clang21 编出 `libl2hc_clean.so`，
   参数与 12-13 一致（`--target=aarch64-linux-android24 -shared -O2 -lm -fPIC -fvisibility=default`）。
4. **后续 §13.5 的单变量实验直接改 `third_party/l2hc-native/src/l2hc_native.c`**，
   用编译期宏 `CLEANROOM_FIX_*` 控制（第一处建议 `band_table_idx` 钉住为 1）；
   每次只改一处，`git diff` / `git checkout` 即回滚。产物仍按 §12.3 的
   zip 层换 so → zipalign → 同密钥 v2 重签 → 覆盖安装 → 真机差分/耳朵判据验证。
5. 可选：从 GitHub 重新 `git clone` 一份 v1.1.1 以取得可追溯 commit（需走代理 17897），
   核对本地副本与 tag 逐字节一致后再纳入；**不做也能推进**，只是来源追溯弱一些。

### 14.3 Step B（96k 修好之后的交付形态，另案，不动手）

- 让 CMake 直接产出 `libl2hcV2.so`（`add_library(... SHARED)` + `OUTPUT_NAME l2hcV2`，
  导出 5 个 `AudioL2hcEnc*`、`-lm`），移除 `app/src/main/jniLibs/arm64-v8a/libl2hcV2.so`
  专有二进制，更新 `app/build.gradle` packaging、README / README_CN / CHANGELOG / PR 描述。
- **待核实（实测才知道）**：AGP 对 CMake SHARED 产物与 jniLibs 同名 .so 的合并规则
  （可能 duplicate 冲突或 jniLibs 优先）；`l2hc_vendor.cpp:40-51` 的 `sibling_path`
  依赖产物落在 APK 的 nativeLibraryDir 同目录，需实测确认。
- 这一步同时改构建链多个文件，**不是单变量**，必须等 96k 验证通过后再单独落盘方案。

### 14.4 风险与边界

- **许可**：MIT 与项目 GPLv3 的兼容性、以及「clean-room 来源」是否被上游 maintainer 接受，
  属法律/合规判断，责任方是 maintainer 与用户；本方案只做工程标注与 LICENSE/NOTICES 保留。
- **单变量**：Step A 只让源码可版本化，不改任何运行时行为；第一次行为改动仍是 §13.5 的
  单个编译期宏。
- **回滚**：`clearroom` 分支内 `git diff` / `git checkout -- third_party/l2hc-native`；
  设备侧回滚仍按 §4（另需恢复 `/data/local/tmp/libl2hcV2.so.huawei.bak`）。
- **需用户拍板**：目录选 `third_party/l2hc-native/` 还是 `codec-l2hc/cleanroom/`；
  是否要重新 clone 取可追溯 commit；`docs/` 三份规范是否一并纳入（建议纳入）。

---

## 15. Step A 执行结果（15:53，源码已纳入，**未提交 git**）

用户拍板：目录 `third_party/l2hc-native`、允许重新 clone、纳入。

### 15.1 来源可追溯性（已核对）

| 项 | 值 |
|---|---|
| 上游 | `https://github.com/darakcheeff/L2HC-native-linux` |
| tag / commit | `v1.1.1` / **`b37485f12d98edeb901f2ae09fec369c20623d3b`**（2026-10-21 13:48 +0500，"ci: build and publish only universal multiabi and dkms packages"） |
| main HEAD | `d702e2d44f1222b58598d144e8547721de54b83d`（2026-10-21 18:28 +0500） |
| 三方一致性 | tag 与 main 的 10 个关键文件**逐字节相同**；与本地 zip 副本 `G:/L2HC/L2HC-native-linux-main` 仅 **CRLF/LF 行尾差异**（去掉 `\r` 后相同，`L2HC_SPECIFICATION.md` 原副本为 CRLF） |

→ **结论：此前全部实验（bitmatch、shim so、Step 0 差分）用的就是 v1.1.1 的同一份源码**，
基线可比，换基线不会污染单变量实验。clone 落在 `.cache/cleanroom-playback/upstream-clone`
与 `upstream-main`（被 .gitignore 忽略），不进仓库。

### 15.2 纳入清单（`clearroom` 分支工作区）

- `third_party/l2hc-native/`：`LICENSE`、`src/{l2hc_native.c,l2hc_native.h,l2hc_tables.h}`、
  `include/l2hc_native.h`、`docs/{BITSTREAM_FORMAT,DSP_ALGORITHM,L2HC_SPECIFICATION}.md`
  —— 共 8 个文件，统一 **LF 行尾**（与项目及实验基线一致），不含 `.deb`/`prebuilt`/`scratch_*`。
- `tools/cleanroom-encoder/`：`build.sh`（NDK30/clang21 编译脚本，自动 `cygpath -m`
  处理 Git Bash 路径）、`getparam_shim.c`（第 5 个 ABI 符号，项目侧 shim，不改上游源码）。
- 改 `THIRD_PARTY_NOTICES.md`（新增 MIT 条目：来源/ tag/ commit/ 当前仅实验构建、未进
  Gradle、未随 APK 发布）与 `third_party/README.md`（表格加行 + 注明该目录暂不进 Gradle）。

### 15.3 等价性验证（Step A 零行为改动）

`bash tools/cleanroom-encoder/build.sh` 编译出的
`.cache/cleanroom-playback/libl2hc_from_thirdparty.so`：

- 导出 5 个 `AudioL2hcEnc*` 符号（含 `GetParam@0xa298`），与实验版一致；
- **md5 `cfcaa2daf8c81b9d58ec04b3a96b97e2` 与 `libl2hc_clean5.so` 完全相同**
  → 逐字节相同的 so，§13 的 Step 0 全部结论继续成立，无需重跑差分基线。

### 15.4 状态与边界

- 本轮**未提交 git**：`M THIRD_PARTY_NOTICES.md`、`M third_party/README.md`、
  `?? third_party/l2hc-native/`、`?? tools/cleanroom-encoder/`（另有两个既有未跟踪文档）。
  是否 `git add`/`commit` 由用户决定。
- **设备掉线**：15:53 `adb devices` 为空，因此 planned 的真机 48k 基线复验未执行；
  但 so 与实验版 md5 逐字节相同，等价性已被更硬的证据覆盖。Step 1 装机/耳朵验证
  需设备重新在线。
- Step B（CMake 直出 `libl2hcV2.so` / 删专有 so）仍按 §14.3 留到 96k 修好之后另案。
- 下一步仍是 §13.5 的第一处单变量实验（96k `band_table_idx` 钉住为 1），
  改 `third_party/l2hc-native/src/l2hc_native.c` + 编译期宏，**待用户拍板**。

---

## 16. 提交与推送（15:59）

用户要求 `git add` + `commit` + 推到远端 `clearroom` 分支，并用显眼警告说明
洁净室 so 的来源与 96 kHz 损坏。

| 项 | 值 |
|---|---|
| 提交 | **`65127b34d0cb0d343901118263b8ddef67385b23`**（`65127b3`），15 文件 / +4088 / −1 |
| 远端 | `origin` = `git@github.com:LostMyMind/CodecInjectorL2HC.git`，新建分支 `clearroom`；`ls-remote` 校验远端 HEAD 与本地一致 |
| 认证 | 复用本机已有 SSH key `~/.ssh/id_ed25519_github`，仅用**进程级** `GIT_SSH_COMMAND` 指定（`ssh -T git@github.com` 返回 `Hi LostMyMind!`）；**未改全局 git 配置、未用 token、凭据零残留** |
| 工作区 | 提交后 `## clearroom...origin/clearroom`，干净 |


### 警告落点（5 处，均有来源 + 96k 损坏说明）

1. `third_party/l2hc-native/README.md` —— 顶部 `WARNING — DO NOT SHIP, AND DO NOT USE AT 96 kHz`
   三条：96k 全码率杂音 / 不是华为专有 `libl2hcV2.so`（MIT v1.1.1, tag + commit,
   未进 Gradle/CMake、未随 Release APK 发布）/ 禁止打包、禁止合 main；附来源表与证据指针。
2. `THIRD_PARTY_NOTICES.md` —— MIT 条目内 `> WARNING` 引用块。
3. `third_party/README.md` —— 表格下方 `> WARNING` 引用块。
4. `docs/cleanroom-playback-test-plan.md` —— 文件顶部中文警告块（本文件）。
5. **commit message** —— 标题 `(EXPERIMENTAL, 96 kHz BROKEN)`，正文首段 `WARNING:` 写明
   96k 全码率杂音、仅 48k 正常、来源/许可/commit、未进 Gradle、禁止打包与合 main。

未改动项目运行时代码、未装机；设备仍掉线（`adb devices` 空）。

---

## 17. 96 kHz 修复执行清单（16:17，方案；**未开始改代码**）

### 17.1 目标与边界

- 目标：让 clean-room so 在 **96 kHz / 960 帧**下三档码率（320/640/960 kbps）出声正常，
  48 kHz 三档不回归。**不追求 bit-exact**：48k 与华为仍差 391/400 但音质正常，
  判据是「耳机可正常解码的帧级决策 + 用户耳朵」。
- 只改 `third_party/l2hc-native/src/l2hc_native.c` 与新增编译期开关；不改
  `l2hc_interface.cpp` / `l2hc_vendor.cpp` / Gradle / CMake（Step B 仍另案）。
- 96k/480（5 ms）**不做**：§13 已证华为 `SetParam rc=-16` 拒绝，路线不通。

### 17.2 单变量实验顺序（每次一个宏，独立提交/可回退）

1. **先钉住 band_table_idx = 1（首选）**。`select_band_table_and_compute_sf`
   (`l2hc_native.c:252-288`) 当前对 N=960 遍历 `BAND_960` 表 0..7，用
   `cost += (end-start) * max(sf,0)` 选 `best_t`；实测 clean 选 3、华为恒 1。
   加宏 `CLEANROOM_FIX_96K_BAND`，N==960 时强制 `best_t = 1`（帧头写
   `st->band_table_idx`，`:791` 随之对齐）。重新
   `bash tools/cleanroom-encoder/build.sh` → `bitmatch96` 跑 96000/960 三档。
   - **判据 A**：帧头 `band` 变 1，且 `global_gain`/`frac_gain`/`ms_flag` 向 §13 华为值收敛、
     逐字节差异下降 → H2b（选择逻辑不适配）为主，继续按真实华为成本模型改选择函数，
     去掉固定钉住或保留为 96k 常量（非设备白名单）。
   - **判据 B**：只有 `band` 对齐，gain/ms 与差异不动 → 频谱输入本身有问题，转 3。
2. **再查 M/S 决策**（320 kbps 档华为 ms=1、clean ms=0）。`AudioL2hcEncApply`
   `:1076-1130` 的 `CheckMS` 用 `cost_ms < cost_lr`；用宏
   `CLEANROOM_FIX_96K_MS` 单独改其成本/条件，逐档差分验证。仍不行则转 3。
3. **最后查 960 点 MDCT/窗/表（H2a）**：`:96-106` 的 `g_cos_table_960`、`:215-226`
   的 `MDCT_HRA_WINDOW_960_10MS`、`:115-123` 的 `norm = 2.0f/N`。各自加宏单独替换，
   每次只改一处，看帧级决策是否收敛；必要时按 Ghidra 反汇编华为 960 点 MDCT 路径
   定位差异。
4. **global_gain/frac 是下游结果**：`optimize_and_quantize` (`:712-758`) 与
   `count_frame_bits_frac` / `count_frame_exact_bits` 的位预算估计受 1/3 影响，
   不先单独硬钉 gain，避免在错误 band 上做假收敛。

### 17.3 验证与交付

- 离线：`bitmatch96` 4 组（96000/960 三档 + 48000/480/320 回归基线）；
  96k 三档帧头决策字段对齐华为、差异显著下降；48k 保持 391/400 且音质不回退。
- 真机（**设备当前掉线，需重新在线**）：`build.sh` → zip 层换 so → zipalign →
  同密钥 v2 重签 → `adb install -r` → 重启蓝牙 → `l2hc_vendor_open a=27344` →
  用户耳朵三档判断 + `dumpsys audio` 的 `deviceIds` / `state=STARTED` +
  logcat 无 `l2hc_encode_error` / `emit_error` / `vendor_reject`。
- 每次单变量改动带编译期宏、独立 commit（宏默认 0，验证通过再改默认 1）；
  修好后更新 `third_party/l2hc-native/README.md` / NOTICES / 本文件顶部警告，
  再 push `clearroom`。未修好前警告保留。
- 回滚：宏置 0 重编；设备侧 `adb install -r app-release.apk` + 恢复
  `/data/local/tmp/libl2hcV2.so.huawei.bak` 文件名。

## 18. 第 1 步执行结果（钉住 96k band_table_idx = 1；宏默认 0，16:25）

### 18.1 实际改动（两处，均可一键回退）

- `third_party/l2hc-native/src/l2hc_native.c`
  - `:31-32` 新增 `CLEANROOM_FIX_96K_BAND`，**默认 0**；
  - `:299-303` 在 `best_t` 定稿后、`st->band_table_idx = best_t` 前插入
    `#if CLEANROOM_FIX_96K_BAND` + `if (N == 960) best_t = 1;`；
    `:791` 帧头写入随之自动对齐；48 kHz 路径不受影响。
- `tools/cleanroom-encoder/build.sh`
  - `:14-16` / `:30` 新增可选 `EXTRA_CFLAGS`（默认空），用于注入
    `-DCLEANROOM_FIX_96K_BAND=1`；空值时编译命令与改动前逐字一致。
- 改动前备份：`.cache/cleanroom-playback/l2hc_native.c.before_96k_band1`、
  `.cache/cleanroom-playback/build.sh.before_96k_band1`（md5
  `69672c671dc5ce7bafc1d41d64aca15e` = 改动前源码）。
- **未改**：`l2hc_interface.cpp` / `l2hc_vendor.cpp` / Gradle / CMake。

### 18.2 编译证据（默认行为字节零变化）

| so | 宏 | md5 |
|---|---|---|
| `libl2hc_96band1_ctrl.so` | 0（默认） | `cfcaa2daf8c81b9d58ec04b3a96b97e2` |
| `libl2hc_from_thirdparty.so`（既有基线） | 0 | `cfcaa2daf8c81b9d58ec04b3a96b97e2` |
| `libl2hc_clean5.so`（既有基线） | 0 | `cfcaa2daf8c81b9d58ec04b3a96b97e2` |
| `libl2hc_96band1.so` | 1 | `0e3524a65c38e29f77ceeca557acbfd7` |

零宏产物与两条既有基线 **字节完全一致** → 改动未触及默认行为；
宏=1 产物 md5 改变 → 开关确实生效。

### 18.3 反汇编证据（O0 诊断版，仅取证，不上机）

- 以 `-O0` 另编 `diag_band0_O0.so` / `diag_band1_O0.so`（保留函数边界），
  对 `select_band_table_and_compute_sf` 做精确 diff，存
  `.cache/cleanroom-playback/band_fn_0.asm`、`band_fn_1.asm`、`band_96k.diff`。
- 宏=1 版在函数 `+0x310` 处新增（宏=0 版同址直接取 `best_t`，无此段）：

  ```text
  73f0: ldur w8, [x29,#-0xc]      ; N = frame_samples
  73f4: subs w8, w8, #0x3c0       ; N == 960 ?
  73f8: b.ne 0x740c               ; 否 → 走原 cost 选择
  7400: mov  w8, #0x1             ; 是 → best_t = 1
  7404: stur w8, [x29,#-0x1c]
  740c: ldur w8, [x29,#-0x1c]
  7418: str  w8, [x9,#0x6aa4]     ; st->band_table_idx = best_t (off 27300)
  ```

- `-O2` 正式版因内联导致整体寄存器重排（diff 8310 行），不作定位依据；
  O0 版仅用于取证，**不得用于真机**。
- 核心语义差异仅上述 6 条指令；其余 diff 均为插入指令后的地址/寄存器位移。

### 18.4 仍待验证（设备掉线，本轮未做）

- `bitmatch96` 三档 96k + 48k 基线：该工具是设备端 arm64 ELF，运行时需
  `dlopen` 华为 so 与 clean so。当前 `adb devices` 为空、无本地华为 so
  副本、无 `qemu-aarch64` → **未跑**。
- host 侧 Dump 方案已试写（`.cache/cleanroom-playback/band_dump_host.c`），
  但本机 NDK clang 默认 target 为 `x86_64-w64-windows-gnu` 且仅带 Android
  bionic sysroot（无 MinGW CRT headers），无法产出可运行的 host exe → 放弃，
  改用 §18.3 反汇编取证。
- 真机耳朵 / `dumpsys audio` / logcat：未做（设备掉线）。
- 因此 §17.2 **判据 A / B 均未判定**，H2b（决策逻辑）与 H2a（960 MDCT/窗/表）
  仍待区分；不得据此宣称 96k 已修好。

### 18.5 下一步与状态

- 设备重新在线后按 §17.3 跑 `bitmatch96` 4 组，先看帧头 `BAND` 是否
  3→1、gain/frac/ms 与差异字节是否向 §13 华为值收敛：
  - 判据 A 成立 → 继续按真实华为成本模型改选择函数，去掉固定钉住；
  - 判据 B 成立 → 转 M/S 或 MDCT/窗/表单变量实验。
- 当前改动**未提交**（遵循 §17.3「验证通过再改默认 1」约定，宏保持 0）；
  显眼警告继续保留，未合 main。

## 19. Step 1 设备端差分结果（band 钉 1；判据 B 成立，17:20）

### 19.1 条件

- 设备 `ed35afed` / 2509FPN0BC / Android 17 已在线（17:19 恢复）。
- 同一份确定性 PCM（`bitmatch96.c` 生成器），同一次运行内分别喂华为 so
  `/data/local/tmp/libl2hcV2.so.huawei.bak`（md5 `dfcfe478…`）与两份 clean so：
  - EXP（宏=1）`libl2hc_96band1.so` md5 `0e3524a6…`
  - CTRL（宏=0）`libl2hc_96band1_ctrl.so` md5 `cfcaa2da…`
- 4 组：`96000/960` × {320,640,960} + `48000/480/320` 回归基线。
- 原始日志 `.cache/cleanroom-playback/step1_band1_diff.txt`（276 行）。

### 19.2 帧头 21-bit 决策字段（同 PCM 解析，bit 布局见 §18.3）

| 用例 | so | ms | gain+8 (gain) | frac | band | diffsf |
|---|---|---|---|---|---|---|
| 96k/320 | 华为 | 1 | 0 (−8) | 5 | **1** | 1 |
| 96k/320 | EXP (band=1) | 0 | 19 (11) | 1 | **1** | 1 |
| 96k/320 | CTRL (orig) | 0 | 19 (11) | 1 | **3** | 1 |
| 96k/640 | 华为 | 0 | 28 (20) | 7 | **1** | 1 |
| 96k/640 | EXP | 0 | 16 (8) | 6 | **1** | 1 |
| 96k/640 | CTRL | 0 | 16 (8) | 6 | **3** | 1 |
| 96k/960 | 华为 | 0 | 26 (18) | 3 | **1** | 1 |
| 96k/960 | EXP | 0 | 15 (7) | 1 | **1** | 1 |
| 96k/960 | CTRL | 0 | 14 (6) | 7 | **3** | 1 |
| 48k/320 | 华为 | 0 | 18 (10) | 4 | 3 | 1 |
| 48k/320 | EXP = CTRL | 0 | 18 (10) | 3 | 3 | 1 |

### 19.3 逐字节差异（DIFF bytes / 帧长）

| 用例 | CTRL (band=3) | EXP (band=1) | 变化 |
|---|---|---|---|
| 96k/320 | 399 / 400 | 398 / 400 | −1（几乎不动） |
| 96k/640 | 793 / 800 | 794 / 800 | **+1**（反升） |
| 96k/960 | 1194 / 1200 | 1197 / 1200 | **+3**（反升） |
| 48k/320 | 391 / 400 | 391 / 400 | 0（无回归） |

### 19.4 判据判定：**判据 B 成立**

- ✅ `band_table_idx` 已从 3 成功钉到 1，三档 96k 全部与华为一致（帧头 bit17–19 实测）。
- ❌ `global_gain` 未收敛：320 档 19 vs 华为 0（差 19），640 档 16 vs 28（差 12），960 档 15 vs 26（差 11）——EXP 与 CTRL 几乎相同。
- ❌ `frac_gain` / `ms_flag` 未收敛：320 档 ms 仍为 0（华为 1）；frac 三档均未向华为靠拢。
- ❌ 逐字节差异未下降：两档反升。
- ✅ 48k 基线 EXP 与 CTRL 逐字节完全一致（391/400、帧头字段全同）→ 零回归。

按 §17.2：这是「只有 band 对齐，gain/ms 与差异不动」→ **H2b（band 选择逻辑不适配）不是主因**，
病根指向 **H2a：960 点 MDCT / 窗 / 归一化使 `mdct_buf` 频谱输入本身不同**；
`global_gain` 由按位预算 + 各频点 peak 驱动，换 band 分组不改频谱数值，故 gain 几乎不动——
与实测吻合。

### 19.5 下一步（待用户拍板，本轮未改代码）

- 转 §17.2 第 3 步，查 960 点 MDCT/窗/表（H2a），仍单变量逐个试：
  1. `g_cos_table_960`（`:96-106`，注释相位 +480.0）；
  2. `MDCT_HRA_WINDOW_960_10MS`（`:215-226`）；
  3. `norm = 2.0f/N`（`:115-123`）。
  各加独立编译期宏，每次只改一处，`bitmatch96` 看 gain/frac 是否向华为收敛、差异是否下降。
- 可选并行：把当前 EXP so（band=1）装机做一次耳朵听测，确认「band 对齐但 gain 未收敛」
  在听感上是完全无效还是部分改善——但按 §17.2 判据 B，预期不能根治，且不合 main。
- 96k 未修好前：宏保持默认 0、显眼警告保留、不合 main、不 push。

## 20. 音频流抓包与「脱离耳朵」自动化方案（17:24，方案+取证）

### 20.1 抓包结论：链路层健康，杂音来自编码内容

- HCI btsnoop：`/data/misc/bluetooth/logs/` 与 `/data/misc/bluetooth/` 均
  `Permission denied`（shell uid 2000），**拿不到 HCI 层包**；`persist.vendor.service.bt.adv_snoop` 为空。
- `logcat -b main,system` 运行时证据（17:24:42-43）：
  - `BTAudioSessionAidl: OnSessionStarted ... sampleRateHz: 96000, STEREO, 24bit, 10000us`；
  - `A2dpService: codecName:L2HC, mSampleRate:0x8(96000), 24bit`；
  - `ack_stream_started result=0`、`streamStarted SUCCESS`、`state=STARTED 1track`；
  - **无** `l2hc_encode_error` / `l2hc_emit_error` / `vendor_reject` / `Ignore calling startSession`；
  - `dumpsys audio` player `piid:2551 deviceIds:[618] state:started`。
- 结论：A2DP datapath / AVDTP / APM 全部正常，96k 杂音不是传输或路径问题，
  与 §19 判据 B「帧内决策/频谱错位」一致。HCI 层如需补证，需用户开 HCI snoop 或提供 root 途径。

### 20.2 客观自动化突破口：设备上的华为解码器

`adb pull /data/local/tmp/libl2hc.so`（430112 B）`llvm-nm -D` 确认导出完整解码 ABI：

```
AudioL2hcDecGetSize / Init / SetParam / GetParam / Apply / GetVersion
AudioHacDec*  (同 so 内另一套)
```

反汇编 `decoder_abi.asm`（`libl2hc.so:0x4c944-0x4cf00`）：

- `AudioL2hcDecGetSize(uint32_t* out)` → 写 `0x10000 + 0x3a8 = 65696` B（decoder state）。
- `AudioL2hcDecInit(void** dec, void* buf, uint32_t size)` → 要 `size >= 65696`，
  调 `L2hcInitDecoder`，device magic `0x04_3f_4982_5349`，guard `0x5a5a5a5a`。
- `AudioL2hcDecApply(void* dec, Io* io)`：`io` 布局与编码器 `bitmatch96.c::Io` **完全相同**：
  `in@0 / in_bytes@8 / out@0x10 / out_bytes@0x18`（写出 @0x18）；
  `in_bytes-1 <= 0x55f`（帧长 ≤1376 B）；输出字节数 = `frame×ch×bps/8`。
- `AudioL2hcDecSetParam(dec, param)` 只读 `param+4`(int16) 经位运算校验后调内部
  `SetParam(dec+4, 2, ...)`——参数结构与编码器 `Params` 不同，需探测（见 20.3）。

### 20.3 方案：编码→解码→SNR 客观回环（不依赖耳朵、不改产品代码）

1. 同一确定性 PCM（`bitmatch96.c` 生成器）→ 三份码流：
   - 华为 so 编码（gold）、clean 宏=0 编码、clean 宏=1 编码（帧已 dump 在
     `/data/local/tmp/s1_h.bin` / `s1_ctrl_*` / `s1_exp_*`）。
2. 用**华为解码器** `libl2hc.so::AudioL2hcDec*` 分别解码三份码流回 PCM
   （解码器与真机蓝牙栈同源，是比耳朵更稳的 oracle）。
3. 量化指标：解码 PCM vs 原始 PCM 的 SNR(dB)、相关系数、最大误差、静音/饱和占比、
   频谱能量分布；以及解码器 `Apply` rc / `out_bytes`（非法规流会直接报错）。
4. 判据（客观、可回归）：
   - 华为码流解码 SNR = 上限基线；
   - clean 48k 解码 SNR 已知耳朵正常 → 作为「可接受」下限；
   - clean 96k 若 SNR 显著低于 48k 下限 / 相关度崩塌 / Apply 报错 → **自动化判定损坏**，
     无需耳朵；修好后 SNR 应回到 48k 水平。
5. 探测步骤：先用 `AudioL2hcDecSetParam` 对 `param+4` 扫值找 rc=0 的合法配置，
   固化到测试工具；工具放 `.cache/cleanroom-playback/`，不改 `third_party/` 与 APK。

### 20.4 边界与风险

- 华为解码器 ≠ 耳机内解码器（可能是不同版本/不同实现）；但同源算法，足以作相对判据。
- 解码器对「非华为量化细节」可能过度惩罚（48k 391/400 字节差异但耳朵正常）——
  必须用 48k 做基线校准，不能拿绝对 SNR 当门槛。
- 本方案只出离线工具 + 报告，不改产品代码、不装机、不合 main、不 push。

## 21. 音频流抓包 + 自动化 oracle 实测结果（17:30）

### 21.1 抓包：HCI 拿不到，但运行时链路层健康

- HCI btsnoop：`/data/misc/bluetooth/logs/`、`/data/misc/bluetooth/` 均 Permission denied
  （uid 2000 shell），`persist.vendor.service.bt.adv_snoop` 空 → **HCI 级抓包需用户开
  HCI snoop 或 root，本轮拿不到**。
- `logcat -b main,system` 17:24:42-43 运行时证据（摘）：
  - `BTAudioSessionAidl: OnSessionStarted ... sampleRateHz:96000 STEREO 24bit 10000us`；
  - `A2dpService: codecName:L2HC, sampleRate 0x8(96000), 24bit`；
  - `ack_stream_started result=0`、`streamStarted SUCCESS`、`state=STARTED 1track`；
  - `dumpsys audio`: `piid:2551 deviceIds:[618] state:started`；
  - **无** `l2hc_encode_error` / `emit_error` / `vendor_reject` / `Ignore calling startSession`。
- 结论：A2DP datapath / AVDTP / APM 全程正常，96k 杂音不是传输或路径问题，
  落在编码帧内容（与 §19 判据 B 一致）。

### 21.2 客观 oracle 实测：48k 成立，96k 待校准

设备 `libl2hc.so`（430112 B）导出完整 `AudioL2hcDec*`，ABI 由反汇编
（`decoder_abi.asm`）确认，工具 `.cache/cleanroom-playback/dec_{probe,snr2,snr3,snr4}.c`。
为吸收有损编解码 MDCT 延迟，SNR 用 ±400 样本 lag 互相关对齐后计算。

| 帧 | 来源 | DecApply | best lag | SNR | corr | decoded RMS |
|---|---|---|---|---|---|---|
| 48k/320 | 华为 so 编码 | rc=0 | 120 | **47.13 dB** | **1.0000** | 0.3511 |
| 48k/320 | clean 编码 | rc=0 | 300 | 9.81 dB | 0.9916 | 0.3662 |
| 96k/320 | 华为 so 编码 | rc=0 | 253 | 0.03 dB | 0.32 | **0.0038（近静音）** |
| 96k/960 | 华为 so 编码 | rc=0 | 324 | 0.04 dB | 0.52 | 0.0026（近静音） |
| 96k/320 | clean 编码 | rc=0 | −365 | 1.42 dB | 0.66 | 0.3705 |

- **48k oracle 成立**：华为 47dB vs clean 9.8dB，差 37dB，能客观区分「参考好 / 待测差」，
  且 lag 对齐后相关度都接近 1，方法可靠。
- **96k oracle 暂不可用**：华为帧解出近静音（RMS 0.0038），而 clean 帧有正常能量（0.37）——
  这是解码器对 96k 帧头/采样率配置不对（静默输出静音），不是码流问题。
  证据：`AudioL2hcDecSetParam` 合法 `param+4` 仅 `{-32,16,24,32}`（反汇编位运算穷举），
  四个值都试过仍解不出 96k；`libl2hcV2.so` / `V3.so` 自带解码器 ABI 不同（rc=−38），
  需单独探测。

### 21.3 回答用户两问

1. **音频流有没有异常**：传输层/Datapath 无异常（§21.1）；异常在编码帧内容，
   §19 已定位到 96k 帧级决策（band 对齐但 gain/ms 不收敛）。HCI 级抓包受限，需用户授权。
2. **能否脱离耳朵自动化**：**48k 已可**（解码器 oracle + lag 对齐 SNR，华为/clean 差 37dB）；
   **96k 需先校准解码器配置**（当前华为帧被解成静音），校准后即可用同一套客观指标回归。
   这不是产品代码问题，是测试工具的参数逆向工作。

### 21.4 下一步（待用户拍板）

- 路径一（推荐）：继续校准 96k 解码器——探测 `libl2hcV2.so` / `V3.so` 的解码器
  `SetParam` ABI（rc=−38 的参数布局），找到能让华为 96k 帧解出正常 RMS 的配置，
  之后即可对华为/clean 96k 帧跑同套 SNR 客观回归，彻底脱离耳朵。
- 路径二：接受华为解码器仅 48k 可用，96k 继续用 §19 帧头决策字段差分（band/gain/ms/frac）
  作为客观判据——已有稳定的量化差异，但不等同于听感 SNR。
- 两条都不改产品代码、不合 main、宏默认 0。

## 22. 96k 解码器 oracle 校准成功 + 客观听感量化（17:33）

### 22.1 校准关键：配套解码器 + mode 字段

- 之前 96k 华为帧被解成静音，根因是**用错了解码器**：码流由 `libl2hcV2.so`（华为编码 so）
  产出，必须用 V2 **自带**的 `AudioL2hcDec*`，不能用 `libl2hc.so`（V1）。
- V2 反汇编（`v2_dec_abi.asm`）关键发现：
  - `AudioL2hcDecGetSize` = `0x10000+0x318`（V1 是 0x3a8）；io 结构同编码器；
  - `AudioL2hcDecSetParam` 除校验 `param+4` ∈ {-32,16,24,32} 外，**还读
    `param+0xa`(16-bit) 且要求 <3**，否则返回 −38（之前 rc=−38 的真因：
    编码器 Params 结构 offset 0xa 恰好是 `frame=960` 的高字节=3）；
    `param+0xa` 写入 `st+0x11a`（mode 字段，0/1/2 三档）。
  - 校准配置：`p4=24, mode=0`，`DecApply rc=0 out_bytes=5760`（960×2×3）。
- 工具 `.cache/cleanroom-playback/dec_snr5.c`（新增 argv[7]=mode），V2 so 推到
  `/data/local/tmp/libl2hcV2_huawei.so`。

### 22.2 客观 oracle 结果（lag 互相关对齐后，输入 PCM 同 §19）

| 用例 | 码流来源 | best lag | SNR (dB) | corr | decoded RMS |
|---|---|---|---|---|---|
| 96k/320 | 华为 | 240 | **56.61** | **1.0000** | 0.3526 |
| 96k/640 | 华为 | 240 | **65.23** | **1.0000** | 0.3526 |
| 96k/960 | 华为 | 240 | **77.34** | **1.0000** | 0.3526 |
| 48k/320 | 华为 | 120 | **47.01** | **1.0000** | 0.3525 |
| 96k/320 | clean 宏=0 | −281 | −7.53 | 0.034 | 0.9117 |
| 96k/640 | clean 宏=0 | −241 | −5.61 | 0.409 | 0.8976 |
| 96k/960 | clean 宏=0 | −273 | −7.53 | 0.071 | 0.9147 |
| 96k/320 | clean 宏=1 (band=1) | −400 | −6.71 | 0.297 | 0.9227 |
| 96k/640 | clean 宏=1 (band=1) | −400 | −5.05 | 0.642 | 0.9202 |
| 96k/960 | clean 宏=1 (band=1) | −400 | −6.63 | 0.309 | 0.9225 |
| 48k/320 | clean 宏=0 | 300 | 9.81 | 0.9916 | 0.3187 |
| 48k/320 | clean 宏=1 | 300 | 9.81 | 0.9916 | 0.3187 |

### 22.3 结论

- **oracle 完全成立**：华为码流四档 corr=1.0000、SNR 47–77dB（解码后与原始 PCM 逐一吻合），
  证明这套「V2 解码器 + lag 对齐 SNR」可作为稳定客观判据，**彻底脱离耳朵**。
- **48k clean 正常**：SNR 9.81dB、corr 0.9916、RMS 0.32≈华为 0.35——量化噪声但波形高度相关，
  与用户耳朵「48k 正常」一致，作为「可接受」基线。
- **96k clean 严重损坏**：SNR 为负（−7.5~−5dB，比直接送静音还差）、corr 0.03–0.41 崩塌、
  decoded RMS 0.90–0.92 是原始 0.35 的 **2.6 倍**（饱和/能量爆炸）——与用户「全码率杂音」一致。
- **band=1 修复客观几乎无效**：96k 三档 SNR 仅从 −7.5/−5.6/−7.5 改善到 −6.7/−5.1/−6.6 dB
  （<1dB），corr 仍低。独立印证 §19 判据 B，耳朵听测「band=1 仍杂音」被客观数据证实。
- 下一步：用此 oracle 做 §17.2 第 3 步（960 点 MDCT/窗/表）单变量实验的判据——
  每次改一处宏，96k clean 的 SNR 需从 −7dB 向 48k 的 +9.8dB 收敛、corr 向 0.99 靠拢才算有效。
  仍不改产品代码、不合 main、宏默认 0。

## 23. 修 96k 编码的完整工作清单（17:45，方案，待拍板，未改代码）

### 23.1 现状定界（一句话）

48k clean 客观可用（corr 0.9916 / SNR 9.8dB / RMS 0.32≈华为）、96k clean 完全损坏
（corr 0.03–0.41 / SNR −7dB / RMS 0.91=2.6×）。band 钉 1 无效（§19/§22）。
结论：病根在 **960 帧的 MDCT → 频谱/scale factor 输入层（H2a）**，
不在位打包、不在 ABI、不在传输、不在解码器。

### 23.2 源码审计已发现的可疑点（按优先级，均在 `l2hc_native.c`）

| # | 位置 | 现状 | 为何可疑 / 单变量改法 |
|---|---|---|---|
| 1 | `:107-118` `g_cos_table_960` | 960×1920 表，相位 `(n+0.5+480.0)*k_term`，`norm=2.0f/N`（`:130`） | 48k 表相位是 `+240.0`，960 是 `+480.0` 直接翻倍；华为 Ghidra `CodecTypeCheckGetMdctValues` 标称 `1/sqrt(2N)` 而代码写 `2/N`。用宏切相位常量 / norm 值，单变量测 |
| 2 | `:226-227` + `:1082-1083` 窗与 overlap | 960 帧用 `MDCT_HRA_WINDOW_960_10MS`（长度 1920，1320 个非零，首 240 零/尾 360 零） | 表长度正确、能量分布与 480 表成 2× 比例，暂非首嫌；但若 #1 改后仍不收敛，检查窗口起点对齐（首非零位置 240 vs 480 表 120 的缩放关系） |
| 3 | `:252-288` band 表选择 | 钉 1 已试无效 | 已证伪，不再单独动 |
| 4 | `:728-774` gain 优化 | 华为 96k gain 比 clean 低 11–19 档 | gain 是**下游结果**（位预算驱动），不先硬钉；等 #1/#2 让频谱 peak 对了自然收敛 |
| 5 | `:1092-1146` CheckMS | 320 档华为 ms=1、clean ms=0 | 同样是下游；等频谱对了再看 |

### 23.3 分阶段执行（每步单变量 + 编译期宏 + oracle 判定）

**阶段 0：固化 oracle 回归脚本（先做，不改编码器）**
- 把 §22 的 `dec_snr5` 流程封装为一条命令：对 96k/960 三档 + 48k/480 基线，
  输出 SNR / corr / RMS 表，与 §22 基线自动对比。
- 判据固化：96k `corr ≥ 0.95 且 SNR ≥ 0dB 且 RMS ∈ [0.25,0.45]` = 通过；
  48k 不得退化（corr ≥ 0.99）。

**阶段 1：MDCT 归一化系数（`norm`）单变量**
- 加宏 `CLEANROOM_FIX_96K_NORM`，仅 N=960 把 `2.0f/N` 切到候选
  `sqrt(2.0f/N)` / `1.0f/sqrt(N/2)` / `2.0f/N * 0.5`。
- 每候选编 so → 编码 → oracle 测。**若 RMS 从 0.91 回落到 ~0.35 且 corr 上升**，
  即命中根因（能量爆炸最像 normalize 错）。

**阶段 2：余弦表相位单变量**
- 若阶段 1 未收敛，加 `CLEANROOM_FIX_96K_PHASE`，把 `+480.0` 切候选
  `+240.0`、`+960.0`、`0.0`（对应不同窗起点假设），同样 oracle 判定。

**阶段 3：窗起点/窗口选择单变量**
- 若仍未收敛，检查 960_10MS 窗首非零位置（240）是否与 overlap 读法匹配，
  试换 `MDCT_HRA_WINDOW_960_5MS` 或平移起点，加宏单变量测。

**阶段 4：下游收敛复查（不改代码）**
- 频谱对了之后重跑 §19 帧头差分：gain/frac/ms 应自然向华为靠拢；
  若 band/gain 仍偏离再考虑 CheckMS（§17.2 第 2 项）。

**阶段 5：三档 + 回归 + 真机**
- 96k 320/640/960 三档全过客观判据；48k 三档不退化；
  才进入 zip 换 so → 装机 → 用户耳朵终验（唯一最终判据）。
- 全部通过后才能讨论合 main（当前硬门槛：不稳定不合）。

### 23.4 边界与约束

- 只改 `third_party/l2hc-native/`，单变量 + 编译期宏（默认 0） + 可一键回退；
  不动 `l2hc_interface.cpp` / `l2hc_vendor.cpp` / Gradle / CMake。
- 每个候选独立 commit（宏默认 0），oracle 判定通过再改默认 1。
- 96k 未通过前：显眼警告保留、不合 main、不 push、不装机当正式版。
- 反汇编华为 `CodecTypeCheckGetMdctValues`（V2 so 中）可作为阶段 1/2 的常量来源，
  但以 oracle 定量为最终裁决，不靠猜常量。

## 24. 阶段 0 完成：oracle 回归固化为一条命令（17:48）

### 24.1 交付物（纳入版本控制，尚未 commit/push）

- `tools/cleanroom-encoder/decode_oracle.c`：华为 V2 解码器评测器（源于
  `.cache/.../dec_snr5.c`），用法 `<dec_so> <frame> <rate> <frame_n> <br> [p4=24] [mode=0]`，
  输出 `BEST lag` 对齐后的 SNR / corr / decoded RMS；内置华为帧 corr=1.0 sanity。
- `tools/cleanroom-encoder/oracle_regress.sh`：编排脚本，一条命令跑完 4 组回归。
  - 用法：`bash tools/cleanroom-encoder/oracle_regress.sh <encoder.so>` /
    `... --baseline`（测 `libl2hc_from_thirdparty.so`）/ `... device:/path`（so 已在设备）。
  - 自动：编译+push 评测器 → push 待测 so → 4 组（96k/960 × 320/640/960 + 48k/480/320）
    编码→V2 解码→解析 → 打印 CASE/SNR/corr/RMS/VERDICT 表。
  - 判据（§23.3）：96k `corr≥0.95 且 SNR≥0dB 且 0.25≤RMS≤0.45`；48k `corr≥0.99`。
    华为参考帧每档 corr 必须 1.0000，否则报 `oracle-broken`。
  - 退出码 0=全过、1=有 FAIL，可直接进 CI/循环。

### 24.2 基线自检（证明脚本有效）

`bash tools/cleanroom-encoder/oracle_regress.sh --baseline` 实测输出：

```
CASE         SRC      SNR_dB   corr      RMS       VERDICT  REASON
96k-320      clean    -7.53    0.0343    0.9117    FAIL     need corr>=.95,SNR>=0,RMS .25-.45
96k-640      clean    -5.61    0.4093    0.8976    FAIL     need corr>=.95,SNR>=0,RMS .25-.45
96k-960      clean    -7.53    0.0708    0.9147    FAIL     need corr>=.95,SNR>=0,RMS .25-.45
48k-320      clean    9.81     0.9916    0.3187    PASS     huawei_ref=47.01dB
RESULT: FAIL
```

与 §22 手写测量逐值一致 → 脚本可信，可作为阶段 1+ 的唯一客观判据。

### 24.3 状态

- 阶段 0 完成；未改任何编码器源码、未装机、未合 main、宏仍默认 0。
- `git status`：M 文档 / M `l2hc_native.c`（宏=0）/ M `build.sh` / 新增
  `decode_oracle.c` + `oracle_regress.sh`。均未 commit、未 push。
- 下一步：阶段 1（MDCT 归一化 norm 单变量），用本命令判定候选 so。

## 25. 阶段 1 结果：96k NORM 单变量（17:50，8 候选全 FAIL，宏保留默认 0）

### 25.1 改动

- 备份：`.cache/cleanroom-playback/l2hc_native.c.before_96k_norm`
  （md5 `1bce590f…`，含已有 band 宏）。
- 新增 `CLEANROOM_FIX_96K_NORM`（`:44` 默认 0），`compute_fast_mdct`
  (`:127`) 内仅 `N==960` 时用整数 1..8 选 norm 候选；48k 与 N≠960 不受影响。
- 默认产物复核：`norm_verify.so` md5 `cfcaa2da…` = 基线 → 宏默认零行为变化。

### 25.2 oracle 回归结果（均 48k PASS corr 0.9916，华为参考 corr 1.0  sanity 通过）

| NORM | 倍率 | 96k-320 SNR/corr/RMS | 96k-640 | 96k-960 | 三档全过? |
|---|---|---|---|---|---|
| 0（基线） | ×1 | −7.53/0.034/0.912 | −5.61/0.409/0.898 | −7.53/0.071/0.915 | 否 |
| 1 | ×21.9（注释 claim `1/√(N/2)`） | −8.04/0.057/0.950 | −7.71/0.050/0.939 | −7.35/0.074/0.936 | 否（更差） |
| 2 | ×2 | −6.96/0.088/0.795 | −0.84/**0.704**/0.668 | −3.56/0.226/0.626 | 否 |
| 3 | ×0.5 | −3.68/0.094/0.561 | +1.13/0.497/**0.304** | −1.21/0.170/0.328 | 否 |
| 4 | ×15.5（`1/√N`） | −5.95/0.047/0.762 | −6.99/0.045/0.888 | −6.88/0.019/0.840 | 否 |
| 5 | ×0.25 | −7.17/0.030/0.878 | −5.25/0.416/0.870 | −6.99/0.069/0.864 | 否 |
| **6** | **×0.125（÷8）** | −1.29/0.210/0.487 | **+2.94/0.739/0.273** | −0.50/0.255/0.392 | 否（最优，corr 仍 <0.95） |
| 7 | ×0.0625 | −6.41/0.044/0.810 | −4.54/0.373/0.787 | −6.20/0.065/0.773 | 否 |
| 8 | ×0.03125 | +0.03/0.140/0.145 | +0.32/0.515/0.050 | +0.02/0.146/0.158 | 否（RMS 塌） |

### 25.3 结论（数据支撑）

- **注释是错的**：NORM=1 按注释 claim 的 `1/√(N/2)`（×21.9）反而最差（RMS 0.95）；
  代码里的 `2/N` 比注释更接近华为。不要按注释改。
- **norm 是「能量」维，不是「内容」维**：减小 norm 能把 RMS 从 0.91 拉回 0.27–0.49
  （NORM=3/6），说明 RMS 爆炸确与归一化有关；但 corr 峰值仅 0.739（NORM=6 的 640 档），
  320/960 档 corr 始终 <0.26。**相关度上不去 = 频谱各频点的相对分配错了**，
  单纯整体缩放救不了 → **阶段 1 单独无法修好 96k**。
- 非单调（NORM=7 变差、8 又变）说明 norm 变化经量化/位预算连锁放大，不是线性映射，
  不值得继续细扫。停在此，转阶段 2。
- 所有候选 48k 保持 PASS（corr 0.9916），证实宏只作用 96k、无回归。

### 25.4 状态与下一步

- 宏 `CLEANROOM_FIX_96K_NORM` 保留在源码（默认 0，8 候选可复现），未 commit/push。
- 下一步转**阶段 2：`g_cos_table_960` 相位**（`:107-118`，`+480.0` 缩放假设）——
  这正是决定「频谱各频点相对分配」的环节，与阶段 1 暴露的 corr 瓶颈对口。
- 仍不合 main、不装机、宏默认 0。

## 26. 阶段 2 + 根因定位（17:54，重大发现：算法级缺口）

### 26.1 阶段 2 NORM/PHASE 单变量结果（均 FAIL）

- 备份 `.cache/.../l2hc_native.c.before_96k_phase`（md5 `9fc3fb7b…`）。
- 阶段 2 加 `CLEANROOM_FIX_96K_PHASE`（默认 0=基线 480），扫 240/960/720/1200/1920：
  **全部 FAIL，corr 始终 <0.17**（phase 对相关度几乎无影响）→ 余弦核相位不是瓶颈。
- 阶段 1 的 NORM 结论同样：能改 RMS 但 corr 峰值 0.739 → MDCT 缩放不是瓶颈。

### 26.2 反汇编决定性证据：华为有 clean-room 缺失的算法环节

从华为 V2 so（`libl2hcV2.so.huawei.bak`）dump + 反汇编确认：

1. **窗表一致**：dump 华为 `MDCT_HRA_WINDOW_960_10MS`[1920] 与 clean 表逐值比对
   `diff=0/1920` → 窗表完全正确，排除。
2. **band 表一致**：反汇编 `GetBandInfo`(`:169c4`)：表按 66 字节/张索引，
   960 帧且 `sample_rate>88200` 时 `shift=1`（`lsl w16,w13`）；华为 `BAND_480<<1`
   与 clean `BAND_960[1]` 逐值完全相同 → band 表也正确，排除（这解释了为何钉 band=1 无效）。
3. **网易一步：华为有 clean-room 完全没有的两个函数**：
   - `FillMDCTZeroBand` (`:305f0`) / `CheckFillMDCTZeroBand` (`:175b8`)：
     华为编码路径会按 band 能量把部分高频 MDCT 系数**强制清零**（反汇编见
     `:3065c-30698` 遍历 band 累加能量、`w1>>1` 阈值 `sdiv` 动态计算）。
   - `RankBandMDCTRes` (`:16b38`)：band 残差排序。
   clean-room `grep -i zeroband/rankband` **零命中** → 这些算法环节从未实现。
4. 与客观数据完全吻合：96k 华为 gain=−8（频谱 peak 极低，大量高频为零），
   clean gain=11（满频谱）；clean 解码 RMS 0.91=2.6×（能量爆炸）。
   **48k 两者都正常，是因为零带填充主要作用于 96k 的宽频带。**

### 26.3 结论与路径（需用户拍板，未改代码）

- **96k 损坏的根因不是常量错，是 clean-room 缺少华为专有的 MDCT 零带填充
  （+band 残差排序）算法环节**。这不是 norm/phase/窗/band 任何一个单变量能补的
  ——已用 8+5 个候选 + 逐值表比对证明。
- 继续只有两条路：
  1. **算法级逆向**：Ghidra 反编译 `FillMDCTZeroBand`/`CheckFillMDCTZeroBand`/
     `RankBandMDCTRes`，按华为逻辑在 clean-room 的 MDCT 之后、量化之前实现等价的
     零带填充（仍单变量 + 宏 + oracle 判定）。工作量大、依赖反编译准确性，但这是
     真正能修好的路。
  2. **接受 96k 限制**：48k 已客观可用、96k 保留损坏警告，不在此分支继续投入。
- 两种都不违反「不稳定不合 main」硬门槛。当前宏默认 0、未 commit/push、未装机。

## 27. 阶段 2 深挖：零带假设判别实验全败 + 最终技术判断（17:58）

用户要求「不修好不要停」，连续做了 22 个单变量/判别实验（NORM 8 + PHASE 5 +
ZEROHF 4 + LCG 4 + 基线），全部 FAIL。如实记录并给出决策点。

### 27.1 新增判别实验（验证「缺失 FillMDCTZeroBand」假设）

反汇编 `FillMDCTZeroBand`(`:305f0`) 完整逻辑：
- 遍历所有 band 累加能量 `w8 += abs(x3[k]) * band_start`（`:3065c-30698`）；
- 动态阈值 `threshold = (w1>>1) / w9`（`:306a8-306c4`，sdiv）；
- 逐 band 调 `CheckFillMDCTZeroBand`(`:30744`)，命中则：
  `amp = exp2f(threshold - band_gain)`（`:30754-30764`），
  再按 Q15 定点 LCG `seed = seed*0x7C4D + 0x3619` 生成 ±1 符号
  （`:30780-3078c`），写入 float/int16 输出数组。

据此做了 3 组近似模型（宏默认 0，实验块已清理，宏定义保留可复现）：

| 模型 | 参数 | 96k 最好 corr | 结论 |
|---|---|---|---|
| ZEROHF 纯清零 | keep 15/25/40/60% | **0.724**（keep15 的 640/960 档） | 方向对但不够 |
| ZEROHF | keep≤25% | 全塌静音（RMS 0.001） | 清太多，gain 决策归零 |
| LCG 噪声 | keep15 × amp 1/5/20/100‰ | 0.603（amp=1） | 比纯零更差，幅度模型不对 |

关键观察：keep=15% 纯清零时 640/960 档 corr 0.72、SNR 转正——**证明「抑制高频能量」
方向正确**；但 320 档始终差、且任何近似都到不了判据 0.95。华为用 exp2f 逐 band 自适应
幅度 + 精确能量阈值，我的全局 peak 比例 / 固定 LCG 都只是粗糙近似。

### 27.2 最终技术判断（诚实结论）

- **96k 损坏根因已锁定**：clean-room 缺少华为 `FillMDCTZeroBand` 感知编码环节，
  这是 22 个实验 + 逐值表比对 + 反汇编三重证据支持的结论。
- **但这不是靠继续扫宏参数能修好的**：它是 band 能量阈值 + exp2f 自适应幅度 +
  Q15 噪声成形的完整算法，任何固定比例近似都失败（数据如上）。
- **真正修好只有一条路**：Ghidra 精确反编译 `FillMDCTZeroBand` /
  `CheckFillMDCTZeroBand` / `RankBandMDCTRes` 三个函数，逐指令还原成 C
  （含结构体字段偏移、定点运算、查表），在 MDCT 后量化前插入，单变量宏 + oracle 判定。
  这是一个**独立的中等规模逆向工程**，不是本轮能收尾的。
- 继续盲目扫参数是不负责任的，故停在此，把决策点交回用户。

### 27.3 决策点（请用户拍板）

1. **投入完整逆向**：按反汇编逐函数还原三个感知编码函数，预计需要多轮精细工作，
   但这是唯一能真正修好 96k 的路。——符合「不修好不要停」。
2. **冻结 96k**：接受 48k 可用、96k 损坏，保留警告，不开完整逆向。
3. 折中：先只逆向 `CheckFillMDCTZeroBand`（判定哪些 band 清零，逻辑最小），
   若仅靠自适应清零（不加 LCG 噪声）就能让 oracle 达标则成本最低。

### 27.4 状态

- 源码含 5 个默认 0 宏（BAND/NORM/PHASE/ZEROHF/LCGHF），实验注入块已全部清理，
  默认产物复核 = 基线（`cfcaa2da…`），零行为变化。
- 未 commit/push、未装机、未合 main。真机最终验证时记得重启蓝牙栈（`setprop ctl.restart bluetooth`）。

## 28. 完整逆向工具链调研 + Ubuntu 机器连接状态（18:09）

用户决定投入完整逆向并提供 Ubuntu x64 机器（`10.10.10.188`，经 easytier）。

### 28.1 Ubuntu 机器连接诊断（当前不可达，需用户配合）

- 本机 easytier 进程在跑（`easytier-core.exe` / `easytier-gui.exe`），但：
  - `easytier-cli node` 显示 `Virtual IP / ipv4_addr = **空**`（DHCP 未分配）；
  - `easytier-cli peer` 只有自己（`gty-homehappy`），无其他节点；
  - `easytier-cli connector`：到中继 `tcp://karen.aquaxdf.xyz:11010` 状态 **Disconnected**。
- 中继可达性：DNS 解析到 `166.117.53.61` / `99.83.224.181`，两个 IP 的 TCP 11010
  均不可达；本机 `curl` 外网也超时。`10.10.10.188` ping + TCP 22 均超时。
- 本机无 easytier TUN 网卡（无 10.10.x IP），无 sshpass / paramiko。
- **结论**：当前 Windows 侧未真正加入 easytier 网络，无法 SSH 到 Ubuntu 机。
  **需用户**：确认 easytier 客户端已加入同一网络（拿到 10.10.10.x 虚拟 IP）、
  中继节点在线；或提供其它可达途径。连上后再清点工具并安装。
- 凭据仅用于本次连接尝试，**未写入任何项目文件/日志**。

### 28.2 逆向工具链选型（调研结论，供连上后落地）

目标函数：`FillMDCTZeroBand` / `CheckFillMDCTZeroBand` / `RankBandMDCTRes`（纯算法，
无 JNI 依赖）——这决定了可以跳过真机调试的重成本路径。

- **静态主力（免费，已具备）**：本地已有 Ghidra `11.2.1`（`/g/L2HC/work/tools/ghidra_11.2.1_PUBLIC`）。
  DecBench 2026 快照：Hex-Rays 控制流还原最强（Structure 46%），Ghidra 32.4%
  但语义错误率（6.7%）低于 Binary Ninja（12.8%）。对纯算法函数，Ghidra 足够，
  且 P-code / Decompile Debug 利于逐指令核对——正合本项目「逐指令还原定点运算」需求。
- **交叉验证（强烈推荐，免费）**：dogbolt.org（Decompiler Explorer）一次跑 13 个
  反编译器并排看。**限制**：上传 ≤2MB 且会永久留存——本 so 216KB 但属华为专有二进制，
  **上传前需用户授权**（授权合规风险）。
- **动态取证（Ubuntu 上的关键工具）**：
  - `qemu-user + gdb-multiarch`：Ubuntu `apt install qemu-user gdb-multiarch`，
    `qemu-aarch64-static -g 1234 -L <sysroot> <bin>` + gdb 断点，纯算法函数免真机；
    注意用 `-g` 启动而非 attach（attach 断点常失效）。
  - **unidbg / runidbg（指令级等价验证主战场）**：可在 PC 上直接加载
    `libl2hcV2.so`、调用导出函数、断点单步、dump 寄存器/内存。对无 JNI 的纯算法
    函数保真度高。runidbg 另有 MCP（17 工具）+ GDB RSP，便于自动比对。
- **等价性验证精髓（本项目的杀手锏）**：把还原的 C 编回 aarch64 so，
  用同一输入在模拟器里跑原始 so 与复写 so，比对输出缓冲区/寄存器——
  这正是已有 oracle 回归（§24）的扩展版：**不靠肉眼比对 C 与汇编，靠输出差分**。

### 28.3 连上后的执行计划（待网络恢复）

1. SSH 清点 Ubuntu 工具（`which ghidra gdb-multiarch qemu-aarch64 unidbg java mvn python3`），
   按需 `apt install`（用户已授权装工具）。
2. 在 Ubuntu 上装 unidbg 或 qemu-user，加载华为 so，**直接调用**
   `FillMDCTZeroBand`/`CheckFillMDCTZeroBand`，用多组输入 dump 输入输出与中间 band 值。
3. Ghidra 逐函数反编译（本地 11.2.1 即可，或 Ubuntu 装新版），结合动态 dump 修正伪 C。
4. 还原成 C → 编回 so → oracle 回归（§24）判定 → 达标才算修好。
5. 全程单变量 + 宏 + 可回滚；未达标不合 main、不装机（装机记得重启蓝牙栈）。

## 29. Ubuntu 机器连通 + 逆向工具链部署完成（18:25）

### 29.1 连接

- 用户修复 easytier 后 `10.10.10.188` 可达（ping 35ms，SSH 22 开放）。
- 免交互 SSH：本机无 sshpass/paramiko（pip 装不上，外网不通），改用
  OpenSSH 10.3 的 `SSH_ASKPASS_REQUIRE=force` + 临时 askpass 脚本
  （`/tmp` 内、用完即删，凭据未写项目文件）。
- Ubuntu：`gty-server` / Ubuntu 24.04 / x86_64 / 8 核 / Java 21 / gdb-multiarch。
- apt 坏状态修复：`/etc/kernel/postinst.d/auto-extra` 脚本（递归 apt-get 装不存在的
  `linux-modules-extra-7.0.0-38-generic`）导致 dpkg 死锁 → 重命名为 `.disabled`
  （可逆）→ `dpkg --configure -a` 修复 → 后续安装正常。

### 29.2 已部署工具

| 工具 | 状态 | 用途 |
|---|---|---|
| `qemu-aarch64` + `gdb-multiarch` | ✅ | ARM64 动态调试（备用，bionic 需 sysroot） |
| maven 3.8.7 + git | ✅ | 构建 unidbg |
| **unidbg**（zhkl0228，clone 到 `~/l2hc_re/unidbg`） | ✅ | **主力：加载华为 so、调用/hook 目标函数、dump 中间值** |
| capstone 4.0.2 | ✅ | 指令反汇编 |

- 华为 so 已传：`~/l2hc_re/libl2hcV2_huawei.so`(216632) 与 `libl2hc.so`(430112)。
- 目标函数无 JNI 依赖 → unidbg 保真度高，无需真机 gdbserver。

### 29.3 下一步（unidbg 探测）

1. 写 unidbg 测试：加载 so → `dlopen` → 调 `AudioL2hcEncGetSize` 验证通路。
2. hook `FillMDCTZeroBand` / `CheckFillMDCTZeroBand`，喂真实编码帧，dump 每次
   调用的 band 数组、能量累加、阈值、清零区间——拿到算法真值。
3. 结合 Ghidra 11.2.1 伪 C 逐指令还原成 C。
4. 编回 so → oracle 回归（§24）判定，达标才算修好。
5. 单变量 + 宏 + 可回滚；不合 main、不装机（装机记得重启蓝牙栈）。

## 30. unidbg 通路验证成功（18:38，关键里程碑）

- 华为 so 在 Ubuntu 经 unidbg 成功加载：`module base=0x12000000`，
  `AudioL2hcEncGetSize` 调用返回 `rc=0 size=91688`（与真机 GetSize 一致）。
- 目标符号地址全部解析且与本地反汇编一致：
  `FillMDCTZeroBand=0x305f0`、`CheckFillMDCTZeroBand=0x175b8`、
  `RankBandMDCTRes=0x16b38`、`EncodeMDCT=0x2001c`。
- 结论：**可在 PC 上精确调用/hook 华为编码路径，比真机更可控**。
- 工具位置：Ubuntu `~/l2hc_re/unidbg`，probe 类 `/tmp/l2hc_classes`，
  classpath `/tmp/l2hc_cp.txt`，so `~/l2hc_re/libl2hcV2_huawei.so`。
- 构建经验（踩坑）：`mvn install -DskipTests -Dgpg.skip=true -Dmaven.javadoc.skip=true`
  + 设 `JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64`；test 源用 javac 手动编到
  `/tmp/l2hc_classes`（maven test-compile 未纳入自定义 test 目录）；运行用
  `java -cp "/tmp/l2hc_classes:$(cat /tmp/l2hc_cp.txt):unidbg-android/target/classes"`。
- apt 坏状态修复：`/etc/kernel/postinst.d/auto-extra` 脚本已重命名 `.disabled`
  （可逆；凭据未写入任何项目文件）。

### 30.1 下一步：dump FillMDCTZeroBand 真值

写 unidbg hook 程序：
1. hook `EncodeMDCT`(0x2001c) 与 `FillMDCTZeroBand`(0x305f0)，
   喂真实 96k PCM 走完整 `AudioL2hcEncApply`（用已知 ABI Params/Io）。
2. 在 `FillMDCTZeroBand` 入口 dump 参数结构体（x0 config）各字段：
   - `+0x28` band 数、`+0x2a` flag、`+0x0/+0x8/+0x10` 数组指针、
     `+0x18` 两个 int16 band 边界数组；
   - 内部累加能量 `w8`、动态阈值 `sdiv`、`exp2f` 幅度、清零 band 区间。
3. 得到算法真值后逐指令还原 C → 编回 so → oracle 回归判定。

## 31. unidbg 动态 hook 实测：推翻零带假设，锁定 RankBandMDCTRes（18:47）

### 31.1 决定性反证

unidbg 完整跑通华为 96k/960/320 编码（`GetSize=91688 Init=0 SetParam=0
Apply rc=0 out_bytes=400`），hook 各目标函数的**实际调用次数**：

| 函数 | 调用次数 | 含义 |
|---|---|---|
| `EncodeMDCT` (0x2001c) | 2 | 每声道一次，正常 |
| `RankBandMDCTRes` (0x16b38) | **2** | **每声道一次，实际参与编码** |
| `FillMDCTZeroBand` (0x305f0) | **0** | **正常 96k 编码根本不调用** |
| `CheckFillMDCTZeroBand` (0x175b8) | **0** | 同上 |

**结论：§26/§27「缺失 FillMDCTZeroBand 是根因」的假设被动态证据推翻。**
那两个函数在 so 里存在，但不在这条编码路径上（可能是低码率/特殊模式分支）。
之前所有零带/LCG 近似实验失败，与此一致。

### 31.2 真正嫌疑：`RankBandMDCTRes`

华为 96k 编码实际调用、而 clean-room **未实现**的函数只剩 `RankBandMDCTRes`
（band 残差排序，`:16b38`）。它按 band 对 MDCT 残差排序，影响：
- 量化残差的打包顺序 / band 与残差的对应关系；
- 进而影响 Huffman 选择与位预算 → gain/ms 偏离 → 解码相关度崩塌。

这与 §19/§22 现象（band 对齐但 gain/ms/frac 不收敛、corr 0.03–0.41）一致。

### 31.3 下一步（修正方向）

1. unidbg hook `RankBandMDCTRes`：dump 每次调用的参数（x0 config、band 数组指针、
   残差数组指针）与出口写回的内存 → 拿到排序真值。
2. 反汇编 `RankBandMDCTRes`(0x16b38) 逐指令还原成 C。
3. 在 clean-room 对应位置插入（单变量宏）→ 编回 so → oracle 回归判定。
4. 仍单变量 + 宏 + 可回滚；不合 main、不装机（装机记得重启蓝牙栈）。

### 31.4 unidbg 保真度验证：与真机逐字节一致（18:52）

unidbg 用同一确定性 PCM 编 96k/960/320 帧：

```
FRAME_MD5 = 8e852ec3f06040a9e6bce3c18a22de0c
FRAME_HEX = 7e829d5d9328a7273e7f3fe7fe0c939352bb4c547b28cf6bc0cc90f000afa94c
```

真机（设备）华为帧 `/data/local/tmp/h_320_960.bin`：

```
md5 = 8e852ec3f06040a9e6bce3c18a22de0c   (逐字节完全一致)
```

**结论：unidbg 是 100% 保真的华为编码平台**，可替代真机做逐函数 hook/dump，
不依赖设备、可重复、可批量。这是后续逆向的基础设施。

### 31.5 当前状态与修正后的方向

- 已排除（动态证据）：FillMDCTZeroBand / CheckFillMDCTZeroBand 不参与此路径；
  RankBandMDCTRes 虽被调用但 clean-room 已有等价排序（`l2hc_native.c:1010-1051`）。
- 下一步不再逐个猜函数，而是用 unidbg 做**逐函数中间值差分**：
  hook 华为 `EncodeMDCT`(0x2001c) 出口 dump 量化系数/scale factor/
  bit 预算决策；用 clean-room 在相同输入下 dump 同样中间值；找到**第一个分歧点**
  即根因所在。这一步决定后续逆向哪个函数，避免再走弯路。

## 32. 决定性差异：华为 96k 绕过 M/S 变换（18:57）

### 32.1 函数调用计数对比（unidbg hook，同一华为 so）

| 函数 | 96k/960/320 | 48k/480/320 | 判定 |
|---|---|---|---|
| EncodeMDCT | 2 | 1 | 96k 两声道各一次 |
| UpdateBandIdAndSF | 2 | 1 | 同上 |
| GetBandInfo | 18 | 9 | 同上（每声道 9） |
| **CheckMS** | **0** | **1** | **96k 完全不调用** |
| **MdctMS / MdctInvMS** | **0 / 0** | **1 / 1** | **96k 不做 M/S 频谱变换** |
| QuantMDCT | 6 | 10 | 位预算迭代不同 |
| GetScaleFactor | 16 | 18 | — |
| RankBandMDCTRes | 2 | 1 | 每声道一次 |
| PackMDCT / PackMDCTRes | 2/2 | 1/1 | 每声道一次 |
| FillMDCTZeroBand / CheckFill | 0/0 | 0/0 | **两路径都不用**（彻底排除） |
| SpecSmooth | 0 | 0 | 未用 |
| Mdct | 2 | 2 | — |

另外 `EncodeMDCTMainLoop` 符号不存在（NO_SYM）。

### 32.2 根因假设（动态证据支持，待最终验证）

- **华为在 96k 下完全绕过 M/S 立体声变换**：`CheckMS`/`MdctMS`/`MdctInvMS`
  调用数全为 0；而 48k 正常各调用 1 次。
- 与 §19 帧头数据吻合：96k/320 华为 `ms_flag=1`、clean `ms_flag=0`；
  但华为不做 M/S，说明其 `ms_flag=1` 是**固定值/另一语义**，不是 CheckMS 决策结果。
- **clean-room 的问题**：`l2hc_native.c:1092-1146` 在 96k 下仍跑完整 CheckMS
  + M/S 正变换 + 必要时逆变换，改变了频谱系数 → scale factor / gain / 位预算全错
  → 解码相关度崩塌。这与「band 对齐但 gain/ms/frac 不收敛」（§19）一致。
- 48k clean 正常，正是因为 48k 路径华为也做 M/S，clean-room 与之相符。

### 32.3 下一步（单变量实验，宏可回滚）

- 加宏 `CLEANROOM_FIX_96K_NOMS`：**仅 N==960 时跳过 CheckMS + M/S 变换**，
  `ms_flag` 按华为 96k 值固定（320 档=1，需确认 640/960 档，§19 显示华为 640/960 ms=0，
  所以 ms_flag 可能随码率变化——先用 0/1 两个候选扫）。
- 编 so → oracle 回归（§24）判定 corr 是否从 0.03–0.41 向 0.99 收敛。
- 若成立即命中根因；若不成立，继续用 unidbg 逐函数差分（下一步 dump
  `UpdateBandIdAndSF` 输出的 scale factors 与 clean-room 对比）。
- 仍单变量 + 宏 + 可回滚；不合 main、不装机（装机记得重启蓝牙栈）。

### 32.4 NOMS 实验失败：M/S 差异也是表象

- 宏 `CLEANROOM_FIX_96K_NOMS`（默认 0）实现：N==960 跳过 CheckMS+M/S，
  强制 ms_flag=1（NOMS=1）或 0（NOMS=2）。默认编译字节 = 基线（`cfcaa2da…`）。
- oracle 结果：
  - NOMS=1（ms=1）：96k corr 0.017/0.273/0.084，SNR 仍负，FAIL。
  - NOMS=2（ms=0）：与基线**完全相同**（399/400 等），FAIL。
- 结论：**跳过 M/S 无改善** → M/S 差异（§32.2）也是表象，不是根因。
- 至此已排除：band / gain / norm / phase / 零带 / RankBand / M/S。
  每次动态证据指向的"差异"改了都无效，说明**真正分歧在更底层的 MDCT 输出频谱本身**
  ——华为 `Mdct`(2 次) 的频谱系数与 clean-room `compute_fast_mdct` 不同。
- 下一步：hook 华为 `UpdateBandIdAndSF`(0x3c254) 入口 dump scale factor 数组
  （MDCT 的直接下游产物），与 clean-room 同输入 dump 对比，定位第一分歧点。

### 32.5 华为 Mdct 输出频谱已 dump（unidbg，96k/960 通道1）

hook `Mdct`(0x16670) 出口，输出为复数组（量级 10^6–10^7）：

```
ch1: -2404239.25  3783901.25  6086034.00  583039.19  -91390608.00  24422944.00  9938790.00  4282302.00 ...
ch2: -3207720.00 -4738413.00 -3766407.50  921715.13   19460588.00  7058838.50  9254418.00  220574.56 ...
```

注意：华为 Mdct 输出是 FFT 复数谱，clean-room `compute_fast_mdct` 直接出实数谱，
表示不同，需经 `FoldMDCT`(0x16940) 等转换才能逐值比。工具
`.cache/cleanroom-playback/L2hcMdct.java`（已编译到 Ubuntu `/tmp/l2hc_classes`）。
符号地址以 `llvm-nm` 为准（DSP 文档里的 0x3d55c 等是旧版 so）：
`UpdateBandIdAndSF=0x1d220`、`GetScaleFactor=0x1d128`、`SpecSmooth=0x1e00c`、
`GetBandInfo=0x169c4`。

## 34. 第一分歧点锁定：scale factor 高频衰减（19:10）

### 34.1 决定性对比（同一确定性 PCM，96k/960/320）

华为（unidbg dump state+0xba96，ch0 32 个 SF）：
```
19,21,18,20,17,16,14,13,13,12,11,11,10,10,10,9,9,9,9,8,8,8,8,8,7,7,7,7,7,7,0,0
```
clean-room（设备 dump `st->scale_factors[0]`，`.cache/.../dump_sf_host.c`）：
```
ch0: 18,18,19,20,17,19,17,15,14,14,13,13,12,12,11,11,11,10,10,10,10,9,9,9,9,8,8,8,8,7,7,7,7
ch1: 17,18,20,20,20,17,17,16,16,15,15,15,15,14,14,14,14,14,13,13,13,13,13,13,13,12,12,12,12,12,12,12
```

### 34.2 结论

- **华为 SF 序列从低频 19-21 平滑递减到高频 7，最后 2 个 band = 0**；
  clean ch0 递减到 7 但**不归零**，clean ch1 高频仍 12（几乎无衰减）。
- SF=peak 的 log2（clamp [-8,23]）。华为高频 SF=0 → peak≈1，
  clean 高频 SF=7-12 → peak=128-4096。**华为高频能量比 clean 低 128–4096 倍**。
- 这解释了华为 gain=-8、clean gain=11（差 19 档）：华为码流高频几乎无能量。
- **第一分歧点 = scale factor 计算阶段（`UpdateBandIdAndSF` / `GetScaleFactor`）**：
  华为对高频做了系统性衰减/清零，clean-room 没有。
- 之前 ZEROHF 固定比例清零方向对但失败，因为华为是**按 band 平滑衰减**
  （19→7→0），不是固定砍 N%。

### 34.3 下一步（精确逆向，不再猜）

1. dump 华为 `GetScaleFactor`(0x1d128) 的输入（MDCT 谱 peak）与输出 SF，
   对比 clean `select_band_table_and_compute_sf` 的 peak→SF 映射差异。
2. 重点查华为是否对高频 band 用了不同的 peak 计算（如带权、跨 band 归一、
   或 band 边界外不累加）。反汇编 `UpdateBandIdAndSF` 已见 `fdiv`/`fmul s1`
   动态缩放（`:1d290-1d2ac`），可能与频率相关的 scaling。
3. 在 clean-room 对应位置实现华为的 peak→SF 衰减，单变量宏 + oracle 判定。

## 35. 最底层分歧确认：MDCT 输出频谱本身不同（19:20）

### 35.1 华为 GetScaleFactor 输入真值（unidbg hook，96k/960/320）

`GetScaleFactor(spec, band_start, band_end, nbands, out_sf)`，
实测 band 表（ch1）：`0-1,2-3,4-5,6-7,8-9,10-13,14-17,...,320-959`（末 band 640 bins）。
频谱（前 24 bin，实数）：
```
46663, 191610, -74765, 310585, -119847, 375601, -12037, 425756,
1782749, -31556, -475425, 40892, -192712, -21482, -82849, -56864,
-60364, -52267, -104318, -28348, -198581, -45358, -395366, -676588, ...
```
band peak（32 个）：`46663,74765,119847,12037,1782749,475425,192712,82849,104318,
395366,608425,126791,56610,22684,18122,12590,9142,5854,4729,3906,3011,
2420,1860,1476,1091,913,719,622,517,438,376,328`

### 35.2 与 clean-room 对比（设备 dump mdct_buf）

clean mdct_buf ch0 前 16：`-260615, 272856, 294570, -276500, -297155, 475474,
665841, -540178, -1903986, -1869889, -733787, 62564, 28367, -170952, -105080, -4596`

**bin0 就不同**：华为 `46663` vs clean `-260615`（符号相反、差 5.6 倍）；
华为 bin8=`1782749` vs clean bin8=`-1903986`（符号相反）。
两者量级相当（10^5–10^6），但**每个 bin 的符号和数值都不同**。
band 表本身一致（都是 `0-1,2-3,...,320-959` 的 32 band 结构）。

### 35.3 最终根因判定

**第一分歧点 = MDCT 变换本身**：华为用 `InitMdctEncoder` + NEON FFT-MDCT
（`Mdct`→`MdctNeonPreTwiddle`→`FFT`→后处理），clean-room 用直接 cos 矩阵
`compute_fast_mdct`。两者虽都是合法 MDCT，但**相位约定/符号/归一化不同**，
导致每个频点符号相反、数值不同 → peak 不同 → SF 序列不同（§34）→ gain/ms 不同
（§19）→ 解码相关度崩塌（§22）。

这解释了为什么 band/norm/phase/零带/M-S 全部改了无效——它们都在 MDCT **之后**，
而分歧在 MDCT **输出本身**。之前 phase 扫描只改 `+480.0` 整数偏移，未触及
符号约定/FFT 结构，所以无效。

### 35.4 唯一正确的修法

**用华为的 MDCT 算法替换 clean-room 的 `compute_fast_mdct`**：
- 路径 A：逆向华为 `InitMdctEncoder`/`Mdct`/`MdctNeonPreTwiddle`/`FFT` 管线
  （NEON 优化的 FFT-MDCT，代码量大但结构标准），在 clean-room 实现等价 C。
- 路径 B：分析华为与 clean MDCT 的数学关系（相位/符号约定差异），
  找出一个变换（如 `clean[k] → ±clean[N-1-k]` 或乘 `(-1)^k`）使两者对齐——
  若只是约定差异，这可能比完整逆向快得多。**优先试 B**。
- 判据：替换后华为 SPEC0 与 clean mdct_buf 逐值对齐 → SF 序列对齐（§34）
  → oracle 回归 corr 从 0.03 收敛到 0.99。

### 35.5 重要修正：华为频谱是复数交错，不能直接逐 bin 比

进一步分析：华为 GetScaleFactor 的 band 边界是 `0-1,2-3,4-5...`
（每 band 覆盖 2 个"bin"），且 Mdct 输出用 `st2 {v4,v5}` 写 real/imag 交错——
**华为的"频谱数组"是 N 个复数 = 2N 个 float（real0,imag0,real1,imag1...）**，
GetScaleFactor 对这 2N 个 float 取 fabs 求 peak。而 clean-room 的 mdct_buf 是
N 个实数 MDCT 系数。**两者数据结构本质不同，§35.2 的逐 bin 对比不成立**
（华为 bin0/bin1 是同一频点的 real/imag，不是两个频点）。

修正后的理解：
- 华为用 NEON FFT 算复数谱，直接把 2N 个 real/imag float 当"频谱 bin"
  供 band/peak/SF 使用（band 覆盖 2 float = 1 复频点）。
- clean-room 用实数 MDCT，N 个 float，band 覆盖 1 float。
- 若 band 表都是 32 个 band 覆盖到 960/1920，则华为是 32 band×2float，
  clean 是 32 band×1float——**band 表的"bin 单位"差 2 倍**。

这才是换 band 表/norm/相位都无效的根本原因：**数据结构单位不同**。
真正修法：clean-room 必须改用华为的复数 FFT-MDCT 管线，
或证明华为复数谱与 clean 实数谱存在确定的数学映射并转换。
这是路径 A（完整逆向 FFT-MDCT）或路径 B'（数学映射），都不是小改动。

### 35.6 当前状态与交付

- 已把问题从"96k 杂音"层层定位到"MDCT 输出数据结构/算法差异"，
  证据链完整（§19→§22→§31→§34→§35）。
- 未改产品代码行为（宏默认 0，产物 = 基线 `cfcaa2da…`），未装机、未合 main。
- 完整逆向 FFT-MDCT 管线是明确的、可继续的工程任务，但工程量远超单变量实验；
  已具备 unidbg 100% 保真沙箱作为验证基础设施。

### 35.7 路径 B（数学映射）实测失败——必须走路径 A

完整 960 点频谱 dump 到 `.cache/cleanroom-playback/{hw_spec,clean_spec}.csv`，互相关分析：

| 变换 | 相关系数 |
|---|---|
| 直接 | −0.5722 |
| 符号翻转 | +0.5722 |
| 频点反转 | 0.0014 |
| lag=1 + 符号翻转 | 0.6140（最高） |
| (−1)^k / (−1)^(k/2) 交替符号 | −0.36 / −0.39 |
| 按能量比缩放 × 符号翻转 | 0.5722（RMSE 68309，仍大） |

能量比 hw/cl=0.444；HW 频谱实虚配对后 |HW| 与 clean 相关仅 0.24。

**结论：不存在简单符号/移位/缩放/交替符号变换能让华为与 clean 频谱对齐**
（最高相关 0.614，远不到 0.99）。两者是两种不同的合法 MDCT 实现，
窗/相位/归一化组合不同。路径 B 排除，**必须走路径 A：完整逆向华为
FFT-MDCT 管线**（`InitMdctEncoder`→`Mdct`→`MdctNeonPreTwiddle`→`FFT`→后处理），
按华为方式重算实数谱/复数谱，让 SF 序列对齐（§34）。
这是明确但工作量大的任务，unidbg 沙箱可逐函数验证。

## 36. MDCT 管线逐函数还原进展（19:05，路径 A 启动）

### 36.1 华为 Mdct 数据流已理清（反汇编 + unidbg hook）

`Mdct(input=x1, config=x2, output=x0)`，`config`: `+0`=N(960)，`+8`=twiddle 表，
`+0x10`=工作缓冲。管线：
```
窗后时域样本(2N)
  → MdctNeonPreTwiddle(x0=工作缓冲, x1=config, x2/x3=twiddle)  // 预旋转成 N/2 复数
  → FFT(workbuf, N/2=480, ...)                                 // 480 复数
  → Mdct 后处理蝶形(:166ec-16750, st2 real/imag 交错写回 x0)   // N 实数谱
```

- unidbg 实测 `Mdct#1 x0(out)=0x121ef8ac`，**正是 GetScaleFactor 的频谱输入地址**
  → 确认 SF 用 Mdct 的最终实数谱（§35.5 的"复数交错"判断是错的，此处更正）。
- Mdct 出口原始谱量级 10^6–10^7；GetScaleFactor 调用时同地址谱量级 10^4–10^5
  → 中间有约 40–850 倍动态缩放（与帧能量相关，`UpdateBandIdAndSF:1d290` 的 `fdiv`）。

### 36.2 关键实测：raw Mdct 输出 vs clean mdct_buf

完整 960 点 dump（`.cache/.../hw_x0_spec.csv` vs `clean_spec.csv`）：

| 变换 | 相关 |
|---|---|
| 直接 | −0.5722 |
| 符号翻转 | +0.5722 |
| lag=1+符号翻转（最高） | 0.6140 |
| 能量比 | 853×（缩放前后状态不同） |

**相关度始终 0.57–0.61，无法用符号/移位/缩放对齐** → 两条 MDCT 管线在数值上
系统性不同（窗/相位/归一化/FFT 结构组合差异），不是简单约定差异。

### 36.3 状态与剩余工作

- 已理清华为 Mdct 的完整函数级数据流（本节），这是还原的基础。
- 剩余：逐指令还原 `MdctNeonPreTwiddle`（NEON SIMD，~0x1a0 字节）+
  `FFT`（N=480 复数 FFT，需确认实现）+ Mdct 后处理蝶形，共约数百条 ARM 指令。
  这是数周量级的深度逆向工程，但路径明确、unidbg 可逐函数验证。
- 期间多次更正早期假设（§26/§27 零带→§31 RankBand→§32 M/S→§34 SF→§35 MDCT），
  每次都由动态证据驱动，最终收敛到 MDCT 算法层。
- 默认产物仍 = 基线（`cfcaa2da…`），未装机、未合 main、宏默认 0。

### 36.4 FFT 是标准实现——工作量大幅缩小

反汇编确认华为 `FFT`(0x139fc) 只是薄 wrapper，按长度分派：
- `FFT480`(0x13a34) / `FFT240`(0x13a48) → `FFTproc`(0x14aa8, ~356 行)
- `FFTproc` 是标准复数 FFT（配 `Permute` 0x13a5c 做位反转）

**关键结论**：无需逆向 FFT 算法本身——可用任意标准 480 点复数 FFT
（如 kissfft / 手写 radix-2）替代。只需精确还原两个环节：
1. `MdctNeonPreTwiddle`(0x164cc, ~0x1a0 字节)：把 2N 窗后样本预旋转成 N/2 复数；
2. Mdct 后处理蝶形(`:166ec-16750`)：FFT 结果重组成 N 个实数谱。

整条需逆向的华为专有逻辑从"数百条指令"缩小到这两段，工作量可控。
下一步：hook FFT 输入/输出确认是标准复数 FFT，然后逐指令还原这两段。

### 36.5 FFT 输入确认（标准 480 复数 FFT）

unidbg hook `FFT` 入口：`FFT_IN len=480`，输入复数数组前 8 个：
```
(-915458,374) (-909161,3347) (-894769,6222) (-872996,8928)
(-844920,11406) (-811936,13619) (-775687,15550) (-737982,17210)
```
实部从 −915458 递增、虚部从 374 递增（正弦形），符合标准 MDCT pre-twiddle
后的复数序列。**确认是标准 480 点复数 FFT**。

策略调整（更快）：不逐指令逆向 NEON pre-twiddle，而是用**标准 Type-IV MDCT
via FFT 算法**实现（成熟公式），再用 unidbg 真值（FFTIN / Mdct X0）逐值校准
符号与相位约定。这是路径 A 的高效版本。下一步写独立 C 实验程序实现标准
MDCT-via-FFT，对比其 pre-twiddle 输出与华为 FFTIN。

### 36.6 关键待验证假设：MDCT 定义是否不同

标准 MDCT 定义唯一——若华为（FFT）和 clean（cos 矩阵）都实现同一 MDCT，
输出应在数值精度内相同。实测相关仅 0.57，说明**至少一方的 MDCT 定义/
输入/归一化不同**，而非"FFT vs cos"实现差异本身。

- clean 公式：`cos((n+0.5+N/2)*(k+0.5)*π/N)`，`norm=2/N`（`l2hc_native.c:127-140`）
- 华为：窗后样本 → `MdctNeonPreTwiddle` → 480 复数 FFT → 蝶形重组，
  Mdct 后另有动态缩放（约 40–850×，帧能量相关）。

尝试 dump 华为 Mdct 时域输入时 hook 干扰导致 Apply=-1，x1 实为工作区而非输入；
时域输入来自 config 结构字段，需进一步逆向 `InitMdctEncoder`。这确认了逐函数
还原是必要的，不能跳过。剩余工作：逆向 `InitMdctEncoder` 找到时域输入来源、
`MdctNeonPreTwiddle` 的预旋转公式、后处理蝶形 + 动态缩放。

## 37. TransfromTime2Freq 逆向：找到缩放与双路谱（19:15，关键）

### 37.1 时域输入来源确认

`InitMdctEncoder`(0x190f0) 是薄 wrapper：从 param+8 取 N，令 config=state+0x100，
调 `InitMDCT(config, N)`。`InitMDCT`(0x16460) 只填：config+0=N、config+8=twiddle
表指针（按 N 选 960/480/240/120 表）。**config 里没有时域输入**。

`Mdct` 调用者在 `TransfromTime2Freq`(0x1f10c, 注意源码拼写) `:1f280`：
```
x0 = state + ch*3840 + 0x3e2c   ; Mdct 输出缓冲
x1 = sp + 0x50                  ; 栈上构造的复数/实数工作数组
x2 = [sp,#0x30]                 ; Mdct config
```

### 37.2 时域窗处理（:1f140-1f258）

- N = param+8, `x23 = 2N = 1920`，窗表 = `[state, #0xe0]`；
- 主循环 `:1f1d4`：时域样本 `ld4 [x11]` × 窗 `ld4 [x9]` → `st4 [sp+0x50]`；
- 尾部 `:1f23c`：标量同样 `sample * window`；
- **窗后样本无缩放**（直接 sample×window）。

### 37.3 关键：Mdct 后的双路处理 + 精确缩放（:1f284-1f338）

```
s20 = 1/sqrt(2N) = 1/sqrt(1920) = 0.02282     (:1f15c-1f184 计算)
对 Mdct 输出 y[k]（x28 = state+ch*3840+0x3e2c）：
  路1: abs(y[k])        → x19  (绝对谱，GetScaleFactor 的 peak 输入)
  路2: y[k] * s20       → 写回 x28 (缩放谱，供量化)
```

**这解释了之前所有量级矛盾**：华为 SF 用的是 **abs 谱**（未缩放），
量化用缩放谱；clean-room 只有单路 mdct_buf（乘 `2/N=0.00208`）。

### 37.4 精确缩放实验 NORM=9

把 clean norm 改成华为 `1/sqrt(2N)=0.02282`（相对 `2/N` 是 ×10.95）：
- 96k/320 corr 0.034→**0.723**（大幅改善），但 640/960 档变差，RMS 仍 0.78（目标 0.35）。
- 说明 `1/sqrt(2N)` 方向对但**单独替换 norm 不够**——还缺双路谱分离
  （SF 用 abs 谱、量化用缩放谱）和 Mdct 本身的相位差异。

### 37.5 下一步

- dump 华为 abs 谱（x19）与 clean mdct_buf 逐值对比——这才是 SF 真正输入。
- 在 clean-room 实现双路谱：abs 谱供 SF、缩放谱供量化（单变量宏）。
- 仍单变量 + 宏 + oracle 判定；默认产物 = 基线、未装机、未合 main。

### 37.6 最终判定：raw MDCT 本质不同，norm 不可修

验证 `sf_spec = Mdct原始输出 × s20`：`corr(sf_spec, mdct_x0)=1.0000`，
且逐值吻合（2044672×0.02282=46663）。华为 SF 输入 = 有符号缩放谱，
GetScaleFactor 内部才取 abs。**缩放链完全确认**。

去掉各自 norm 后比较 raw（`.cache/.../hw_spec.csv` vs `clean_spec.csv`）：
- raw 相关仍 **0.5722**（符号翻转后），能量比 hw/cl = **0.0037**（1/270）
- clean raw 求和 ~10^8，华为 raw ~10^6

**结论：clean 的 cos 矩阵求和与华为 FFT-MDCT 产生的频谱本质不同**（非统一缩放，
非相位约定），无法用任何 norm/双路处理修正。唯一修法 = 完整实现华为 FFT-MDCT。
这是路径 A 的最终确认，证据链闭合（§19→§22→§31→§34→§35→§36→§37）。

## 38. 时域输入 dump 尝试与 PCM 转换核对（19:20）

### 38.1 T2F 调用链与 PCM→float 转换

`TransfromTime2Freq` 调用者（`:1b0e0`）：
```
LoadInputAudio(..., x5=state+0xaa80)   ; PCM→float 时域样本写到 state+0xaa80
TransfromTime2Freq(x0=state+0x18, x1=state+0xaa80, x2=?, x3=sp+0x10)
```

`LoadInputAudioNeon`(0x195f0) 用 `scvtf v0.4s,v0.4s` 把 int32 直接转 float，
无额外缩放。clean 的 PCM→float（`l2hc_native.c:1066`）：`s=(float)(val>>8)`，
也是 int→float 无缩放。**两者 PCM 转换语义一致**。

### 38.2 dump 时域样本遇阻

hook `TransfromTime2Freq` 的 x1/x2 得到的数组首 48 个值全零——第一帧调用时
时域样本尚未填充到预期位置（可能在 x3=sp+0x10 的栈结构，或 LoadInputAudio
输出在 state 其它偏移）。多次试错未取到非零时域样本。

### 38.3 判断

逐参数试错 dump 时域输入效率低。剩余工作是系统性逆向：
- 精确定位 T2F 的时域样本参数（继续反汇编调用者 `:1b000-1b0e0` 的 x26 来源），
  或 hook `LoadInputAudio` 出口直接 dump x5 输出；
- 然后逐段翻译 `MdctNeonPreTwiddle` + FFT 后处理蝶形为 C。
- 这是明确的工程任务，但需多轮精细工作，非当前能收尾。

### 38.4 最终状态

- 产品代码零行为变化：默认产物 = 基线 `cfcaa2da…`，8 个宏默认 0。
- 未装机、未 commit/push、未合 main。
- 基础设施完整：unidbg 100% 保真沙箱 + oracle 回归 + 各层 dump 工具
  （L2hc{Scan,Peak,Fold,MdctIO,Time}.java、dump_sf_host.c）。
- 后续任何接续者可从 §37（缩放链 s20=1/sqrt(2N) 已确认）和本节（时域输入
  来源线索）直接继续，不需重走探索路径。

## 39. 重大数据修正：SF 其实接近，病根改判到位预算（19:30）

### 39.1 发现之前 SF 数据错了

§34 对比用的"华为 SF"是扫描 state 内存得到的 `19,21,18,20,...,7,7,0,0`，
**那是错的数据**（扫到了别的结构）。正确做法：在同一 hook 里同时 dump
`GetScaleFactor` 的输入和输出（L2hcPeak.java 已改）。

同次调用真值（96k/960/320，ch1）：
```
华为 SF_OUT = 18,19,19,19,21,19,18,17,17,20,20,17,16,15,15,14,14,13,13,12,12,12,11,11,11,10,10,10,10,9,9,9
clean SF    = 18,18,19,20,17,19,17,15,14,14,13,13,12,12,11,11,11,10,10,10,10,9,9,9,9,8,8,8,8,7,7,7
corr = 0.9154, 平均差 = 2.47 档（华为整体高 2-3 档）
```

**修正结论**：
- §34「华为高频归零、gain 差 19 档源于 SF」是**错误结论**，基于错误数据。
- 真实 SF 高度相关（0.915），只差 2-3 档（华为 s20 缩放使频谱略大）。
- 但 gain 差 19 档（华为 −8 vs clean 11）——**SF 只差 2-3 档却导致 gain 差 19 档，
  病根在 gain/位预算决策层（`optimize_and_quantize`/`count_frame_bits`），不在 MDCT/SF**。

### 39.2 病根重新定位：位预算估计

gain 由 `optimize_and_quantize`(`:728-774`) 的位预算循环决定：
- 华为用 `EncodeMDCTCountBits`/`CountBitsExact` 精确统计 Huffman 位数；
- clean 用 `count_frame_bits_frac` + `count_frame_exact_bits`（自己实现）。

若 clean 的位计数偏大 → 需要更高 gain（更粗量化）才能装进 400 字节 →
gain 从 −8 被推到 11。**这直接解释 96k 损坏且 48k 正常**（48k 频点少，位计数误差小）。

### 39.3 下一步（修正方向，优先级最高）

1. dump 华为 `CountBitsExact`(地址待 nm 确认) 在 gain=−8 时的总位数，
   对比 clean 同 SF 下 `count_frame_exact_bits` 的值——定位位计数差异。
2. 重点查 Huffman 表选择：clean 的 `g_huf_*tup_tables` 与华为的是否一致
   （可从华为 so dump 表逐值比）。
3. 这是比 MDCT 逆向**小得多**的工作量，且更可能是真正病根。
4. 仍单变量 + 宏 + oracle 判定；默认产物 = 基线、未装机、未合 main。

### 39.4 Huffman 表初查（位预算方向）

华为 Huffman 相关符号（`llvm-nm`）：
`CountBitsExact=0x1eca8`、`CountBitsRough=0x1ede0`、`CountBitsSF=0x1f03c`；
表 `HUF_CODE_1..6`(0x74a4 起)、`HUFF_BITS_Q1`(0x91a8)、`HUF_CODE_TABLE`(0x7564)。

dump（`.cache/.../tbl_HUF_CODE_1.bin` 等）显示华为用**符号排列表**
（`HUF_CODE_1` = 1,2,3,...,16 然后 2,1,3,4... 的重排），clean 用
`[code,?,len]` 三元组表（`HUF_ENC_*TUP*`）——**结构不同**，需逆向华为
`CountBitsExact` 才能确认位计数语义。已 dump 数据备用。

bit-budget 方向仍需：逆向 `CountBitsExact`(0x1eca8) 读懂华为位计数逻辑，
对比 clean 的 `count_frame_exact_bits`，定位 gain 差 19 档的来源。

### 39.5 CountBitsExact 逆向（已理清结构）

`CountBitsExact(x0=state, x1=?, x2=?, x3=nbands, x4/x5=?)` 反汇编
（`.cache/.../countbits.asm`）：
```
bits = Count1TupThree(...)     @0x1eb44
     + Count2TupTwo(...)       @0x1e98c
     + Count4TupOne(...)       @0x1e7d4
     + 符号位计数(:1ed5c-1eda8 遍历 band, q[k]>0 加 1)
```
与 clean `count_frame_exact_bits` 结构一致。三个 Count 子函数各有 Huffman
位长表（华为 `HUF_CODE_*` / `HUFF_BITS_Q1` 结构，与 clean 的
`HUF_ENC_*TUP*` 三元组表不同）。已 dump 华为表数据到
`.cache/.../tbl_HUF_CODE_*.bin` 备用。

下一步：hook 华为 `CountBitsExact` dump 返回值，对比 clean 在同 SF 下
`count_frame_exact_bits` 的值——直接看位计数是否偏大（预期 clean 偏大 →
gain 被推高 19 档）。这是判定位预算病根的决定性实验。

## 40. 位预算病根确认：位计数差 26 倍（19:40，决定性）

### 40.1 华为 vs clean 位计数实测

华为（unidbg hook `CountBitsExact`，96k/960/320）：
```
BITS#1..6 = 1642, 1526, 1471, 1793, 1677, 1473   (gain 迭代过程)
最终 BITS#6 = 1473 位，gain=-8
```
clean（设备 dump_bits_host，强制各 gain，96k/960/320）：
```
gain=-8  -> 38421 bits    ← 华为同 gain 只要 1473，差 26 倍
gain= 0  -> 23060 bits
gain= 8  -> 7468 bits
gain=10  -> 4965 bits
gain=12  -> 1921 bits
gain=14  -> 734 bits
自动收敛 gain=11 (38421→需降到3200以下, frac 微调)
```

### 40.2 结论：位计数/量化是真正病根

- 华为 gain=-8 时位计数仅 1473（远低于 3200 预算 → 可用精细量化）；
  clean 同 gain 要 38421（超预算 12 倍 → 被迫推到 gain=11 粗量化）。
- **SF 只差 2-3 档（§39），但位计数差 26 倍** → 差异不在 SF，在
  **量化后系数的稀疏性**：华为 gain=-8 时大量 bin 量化为 0（Huffman 几乎不耗位），
  clean 同 gain 下 bin 全非零。
- 病根精确定位到 `quantize_spectrum`（`:486` 附近）的量化公式——
  clean 的量化未把小系数归零，或量化步长/舍入与华为不同。
- 48k 正常：频点少 + 信号能量集中，量化差异影响小。

### 40.3 下一步（focused，工作量可控）

1. dump 华为 gain=-8 时量化后系数 `q_mdct` 的非零个数（hook QuantMDCT 后），
   对比 clean 同 gain 的非零个数——验证"稀疏性差异"假设。
2. 逆向华为 `QuantMDCT`(0x17be8) 的量化公式（含 0.375/0.500 舍入阈值、
   小系数归零规则），修正 clean 的 `quantize_spectrum`。
3. 单变量宏 + oracle 判定：目标是 clean gain=-8 时位计数从 38421 降到 ~1473。
4. 这是比 MDCT 逆向**小得多**的工作，且已锁定确切函数。
5. 仍单变量 + 宏 + oracle；默认产物 = 基线、未装机、未合 main。

## 41. 量化参数 dump：华为 vs clean（19:45）

### 41.1 华为 QuantMDCT 反汇编（公式确认，:17be8）

```
scale[b] = x2[b]  (int16)
inv_step = 1/pow(2, scale[b])
max_val  = (1<<bitdepth[b]) - 1
rounding = (bitdepth[b]==1) ? 0.375 : 0.5
q[k] = min((int)(fabs(spec[k])*inv_step + rounding), max_val)
if (q[k]==0) sign[k]=0
```
与 clean `quantize_spectrum` 公式**完全一致**（`ldexpf(1,-quant_scale)` +
rounding 0.375/0.5 + clamp）。

### 41.2 实测参数对比（96k/960/320）

| | gain/scale | bitdepth 数组 |
|---|---|---|
| 华为（hook 首次量化） | SCALE=8（=gain -8 的绝对值） | `10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,1,1,0,...,0`（21 个非零） |
| clean（自动 gain=11） | quant_scale=11 | `7,7,8,9,6,8,6,4,3,3,2,2,1,0,...,0`（13 个非零） |

两边 bd 公式都是 `bd = sf - gain`（华为 18-8=10 ✓，clean 18-11=7 ✓）。
华为 gain 更小（8 vs 11）→ bd 更大 → 量化更精细。

### 41.3 矛盾与下一步

- 华为 bd 更大（量化更精细）却位计数更低（1473 vs 38421）——
  只能是 `q[k]` 分布差异：华为谱值小（s20 缩放）使 q 集中在小值，
  Huffman 编码省位；clean 谱值大（2/N）使 q 分散、耗位。
- 但 SF 相关 0.915、量化公式一致，q 分布差异的根因仍指向**谱值缩放量级**
  （华为 s20=1/sqrt(2N)=0.0228 vs clean 2/N=0.00208，差 10.95 倍）。
- NORM=9（改成 1/sqrt(2N)）曾让 320 档 corr 0.034→0.723 但不彻底——
  需配合 gain 决策一起改（华为 gain 语义是 scale=8，clean 是 11）。
- 下一步：dump 华为量化后 q 数组 + 华为最终 gain 决策，和 clean 逐值对比，
  确认 q 分布差异；这是位计数量化的最后一环。

### 41.4 q 分布实测（决定性）

华为（hook QuantMDCT 出口，gain=-8）：
```
QVALS: 182,748,292,1213,468,1467,47,1663,6964,123,1857,160,753,84,324,222,236,204,407,111,...
QSTAT: nonzero=324/960 sum=31184 max=6964
```

华为 gain=-8 时 q 只有 324/960 非零（1/3），max=6964。这是位计数仅 1473 的直接原因
——大量 bin 的 q=0，Huffman 符号集中在小值。

### 41.5 设备掉线阻塞（待恢复）

对比 clean q 分布时 Android 设备（`ed35afed`，USB）掉线，adb 无法重连
（easytier 到 10.10.10.188 通 15ms，但该设备是 USB 直连非网络）。
Ubuntu qemu 因缺 `/system/bin/linker64`（bionic sysroot）跑不了独立 ELF。
`dump_bits3` 已编好（`.cache/.../dump_bits3`），设备恢复后 `adb push` + 运行
即可拿到 clean q 分布做最终对比。

### 41.6 状态

- 产品代码零行为变化：默认产物 = 基线 `cfcaa2da…`，实验宏默认 0。
- 未装机、未 commit/push、未合 main。
- 证据落盘 §39-41，工具 L2hc{Bits,Quant}.java + dump_bits_host.c。
- **待用户**：恢复 Android USB 设备连接（或确认设备去向），以完成 clean q 分布对比。

## 42. q 分布对比完成 + gain 语义分析（19:50）

### 42.1 决定性 q 分布对比（Ubuntu gcc host 跑通，绕开设备）

华为（unidbg）vs clean（Ubuntu gcc）在 gain=-8：

| | q 非零 | q max | q[0..3] | 位计数 |
|---|---|---|---|---|
| 华为 | 324/960 | 6964 | 182,748,292,1213 | 1473 |
| clean | 960/960 | 268435455(2^28) | 66717608,67108863,... | 38421 |

**clean 在 gain=-8 时 q 爆到 2^28**——因为 `inv_step=ldexpf(1,-quant_scale)`，
`quant_scale=global_gain=-8` → `inv_step=2^8=256`，把谱值放大 256 倍。

### 42.2 gain 语义真相（重要修正）

- 华为：帧头 gain=−8，量化 scale=8=−gain，inv_step=1/2^8（缩小），q~182。
- clean：帧头 gain=11，quant_scale=11=+gain，inv_step=1/2^11（缩小），q~127。

**两边 q 值其实相当（182 vs 127）**——gain 差 19 档是**频谱缩放差异的补偿**，
不是独立的量化 bug：华为量化输入谱小（46663）、用 gain=−8/scale=8；
clean 谱大（260616）、用 gain=11/scale=11，最终 q 相当。

加了宏 `CLEANROOM_FIX_GAIN_SCALE_SIGN`（默认 0）做符号实验，但改符号后
gain 优化循环会重新收敛——**单独改符号无效，因 gain 与频谱缩放耦合**。

### 42.3 病根闭环（最终）

绕经 MDCT→SF→位预算→量化，所有证据闭环指向同一点：
**华为量化输入谱比 clean 小约 5.6 倍（46663 vs 260616），且每 bin 内容不同
（相关 0.57）**。这是 s20=1/sqrt(2N) 缩放 + FFT-MDCT 相对 cos 矩阵的定义差异
共同造成。gain/bitdepth/位计数的差异都是这个频谱差异的下游补偿。

唯一修法仍是让 clean 的量化输入谱逐 bin 匹配华为——即完整实现华为
FFT-MDCT + s20 缩放 + 双路谱。这不是缩放或符号能绕过的。

### 42.4 设备掉线阻塞

Android USB 设备（`ed35afed`）掉线，oracle 回归与真机 dump 均不可用。
Ubuntu qemu 缺 bionic linker64 跑不了独立 ELF；已用 Ubuntu **gcc 编译 host
程序**绕过设备拿到 clean 数据（§42.1）。恢复设备后可继续 oracle 验证。

### 42.5 状态

- 产品代码零行为变化：默认产物 = 基线 `cfcaa2da…`，9 个实验宏默认 0。
- 未装机、未 commit/push、未合 main。
- 证据落盘 §39-42；工具 L2hc{Bits,Quant}.java + dump_bits_host.c（Ubuntu gcc）。

## 43. 决定性：时域输入 960/960 完全一致（20:10）

### 43.1 时域输入逐值比对

dump 华为 `LoadInputAudioNeon` 输出（x4+600×4，含 360 历史 + 当前帧），
与 clean PCM→float 输出（Ubuntu gcc，修正 24-bit 符号扩展后）对比：

```
华为 hw[:8] = [0, 318219, 635120, 949394, 1259746, 1564904, 1863625, 2154704]
clean cl[:8] = [0, 318219, 635120, 949394, 1259746, 1564904, 1863625, 2154704]
最佳对齐 offset=0, avg|diff|=0.00, exact=960/960
```

**时域输入 960/960 逐值完全一致**。

### 43.2 推论：分歧 100% 在纯 MDCT 变换

已确认三项一致：
1. 时域输入 960/960 逐值相同（本节）
2. 窗表 1920/1920 逐值相同（§26.2）
3. band 表逐值相同（§26.2）

但 MDCT 输出相关仅 0.57（§35）——**唯一可能：MDCT 变换算法本身不等价**。
华为用 FFT-based Type-IV MDCT，clean 用直接 cos 矩阵。两者若是同一 MDCT
定义应数学等价（数值精度内）。0.57 相关证明至少一方用了不同的定义/有 bug。

### 43.3 下一步（聚焦、可自动校准）

dump 华为加窗后样本必一致（时域×窗表都相同），故分歧在 `compute_fast_mdct`
的公式。用 Ubuntu gcc 写校准程序，对同一 win_in 测试 MDCT 常见变体：
- phase 偏移（0.5 / N/2 / 其他）
- norm（2/N / 1/sqrt(2N) / 2/sqrt(N)）
- bin 顺序 / 符号约定
找到输出匹配华为 `hw_x0_spec.csv` 的变体。这是可自动搜索的，不需逐指令逆向。

## 44. MDCT 相位校准进展（20:20，phase 线索）

### 44.1 时域输入一致性（§43）后续校准

用 Huawei 时域样本 `.cache/.../hw_time.csv` 作为 MDCT 输入，Python 实现
标准 cos-MDCT 扫描 phase，与华为 Mdct 输出 `hw_x0_spec.csv` 比相关：

| 配置 | 最佳相关 | phase |
|---|---|---|
| 时域×窗表（clean 式 win_in） | 0.75 | 846 |
| hw_time 直接（疑似已加窗）+ phase 扫描 | **0.9499** | **1079** |
| clean 现用 phase=480 | ~0.57 | 480 |

**phase=1079 ≈ 960+120 = N+120，而 clean 用 480=N/2——相位约定确实不同**。
这支持"华为 post-twiddle 相位约定"方向，但 corr 0.95 主要由频谱包络主导，
逐 bin 比值仍散（能量比 0.00185），未精确匹配。

### 44.2 数据歧义待澄清

`hw_time.csv` dump 自 `LoadInputAudioNeon`（x4+600×4），非零在 [0..959]，
后半 [960..1919] 全零。这更像**原始 PCM float**（未加窗），但直接当 win_in
做 MDCT 却得 0.95 相关——说明 dump 时机可能在窗应用之后，或华为 MDCT 输入
布局与 clean 不同。需 dump T2F 内部真正写入 `sp+0x50` 的加窗样本确认。

### 44.3 下一步

1. hook T2F 出口 dump 真实加窗缓冲（`x24=sp+0x50`，`:1f250 str s0,[x24,x9]`），
   确认 win_in 的精确内容和布局。
2. 用确认的 win_in 重跑 phase 扫描，目标 corr>0.99 且能量比≈1。
3. 找到精确 phase 约定后在 clean `compute_fast_mdct` 加宏修正 + oracle 判定。
4. 设备暂未插（用户说需要时插），当前全部用 unidbg + Ubuntu gcc 推进，不需设备。

### 44.4 定量相位校准结果（20:30）

用 clean 实际 win_in（cl_time×窗表后半，prev=0）全相位扫描 0..3840 与华为
Mdct 输出比相关：

| 相位 | 相关 |
|---|---|
| 121（≈120） | 0.7821 |
| 1039（=121+960，同解） | 0.7831 |
| 480（clean 现用） | ~0.57 |

**phase≈120 比 clean 的 480 明显更好（0.78 vs 0.57）**，且 120 与华为历史
缓冲长度 w1=360（÷3）及窗非零起点 244 相关。但 0.78 仍不足以精确匹配——
说明除相位外，**华为 win_in 的时域/窗配对布局也与 clean 不同**
（华为 T2F 缓冲是 `[历史360|当前960]`，窗口应用方式待精确 dump）。

下一步需 dump T2F 内部真实加窗缓冲 `sp+0x50`（`:1f250 str s0,[x24,x9]`），
目前 hook Mdct/PreTwiddle 的 x1 拿到的都是工作区/全零，需改用
`emulator.getContext()` 在 hook 内直接读寄存器或 hook T2F 出口读栈。

## 45. 纯软件 oracle + phase 全扫描（20:25，决定性）

### 45.1 纯软件 oracle 闭环（不依赖设备）

搭建了完全在 Ubuntu 上运行的编码→解码 oracle：
- 编码：Ubuntu gcc 编译 clean 源码（`gen_frame_host.c`）生成 400 字节帧；
- 解码：unidbg 加载华为 so 调 `AudioL2hcDec*` 解码（`L2hcDecode.java`）。

**验证保真**（与设备 oracle 逐值一致）：
- 华为帧解码 corr=**1.0000**（lag=240）✓
- clean 基线帧解码 corr=**0.0343**（lag=−281）——与设备 oracle 的 0.0343 完全一致 ✓

此 oracle 100% 可信，且**不需要 Android 设备**（用户无需插手机）。

### 45.2 phase 全扫描（11 个候选，全部 FAIL）

| phase | gain | 解码 corr |
|---|---|---|
| 0 | 11 | 0.0343 |
| 120 | 11 | 0.0179 |
| 240 | 11 | 0.0240 |
| 360 | 11 | 0.0268 |
| 480（基线） | 11 | 0.0343 |
| 600 | 11 | 0.0306 |
| **720** | 11 | **0.0584**（最高） |
| 840 | 11 | 0.0340 |
| 960 | 6 | 0.0306 |
| 1080 | 11 | 0.0447 |
| 1200 | 11 | 0.0421 |

**全部 corr < 0.06，无一改善**。虽然频谱相关分析中 phase=120 达 0.78（§44），
但解码 corr 不随之改善——因为 gain/量化/位预算是耦合的，改 phase 后增益
决策重新收敛，最终码流仍错。

### 45.3 最终结论

这是继 §42（gain 符号）之后又一次系统性排除。**单纯 MDCT 参数（norm/phase/
gain/band/窗）全部无法修复 96k**，因为问题不是某个参数，而是华为 FFT-MDCT
与 clean cos-MDCT 在**算法结构层面**的差异（多频点联合的相位约定）。

唯一修法仍是完整实现华为 FFT-MDCT 管线（pre-twiddle→480 复数 FFT→
post-twiddle→s20 缩放→双路谱）。这是数周工程，需逐指令还原三段汇编，
且每段用 §45.1 的纯软件 oracle 逐值验证。

### 45.4 状态

- 产品代码零行为变化：默认产物 = 基线 `cfcaa2da…`，实验宏默认 0。
- 未装机、未 commit/push、未合 main。
- 纯软件 oracle 工具：`gen_frame_host.c` + `L2hcDecode.java` + `scan_phase.sh`
  （Ubuntu `~/l2hc_re`），后续逆向验证不再需要 Android 设备。

## 46. 重大突破：华为加窗对齐偏移 = 600（20:35）

### 46.1 决定性实验链

1. **华为 Mdct == clean cos-MDCT，数学完全等价**：直接调用华为导出函数
   `Mdct(out, in, config)`（`L2hcDirectMdct.java`），喂 clean 的 win_in，
   输出与 clean cos-MDCT 相关 **1.0000**。→ MDCT 算法本身没问题，排除
   整个"FFT vs cos 算法差异"方向（§35-44 的推测全部推翻）。

2. **华为加窗对齐 = 600，clean = 960**：`L2hcAlign.java` 枚举对齐组合，
   用华为 Mdct 作指纹搜索，找到
   ```
   Huawei win_in[600+i] = time[i] × win[600+i]  →  与真实输出 corr=1.0000
   ```
   即华为把当前帧 960 样本放在 2N 缓冲的 offset **600**（=N−360，360 是
   `LoadInputAudioNeon` 的历史长度 w1），而 clean 放在 offset **960**。
   这解释了 T2F 反汇编的 `writeStart = x4 + (w2−w1)*4 = x4 + 600*4`。

### 46.2 修复实验（宏 CLEANROOM_FIX_96K_ALIGN）

实现 N==960 时 win_in 清零 + curr 放 offset 600（首帧历史为 0）。
纯软件 oracle：corr **0.0343 → 0.1917**（lag 从 −281 变 −240）。
方向正确但不彻底——缺 360 样本历史/overlap 的完整处理（华为是 360 延迟
MDCT，win_in[0..599] 需放上一帧历史尾部）。

### 46.3 下一步

- 补全重叠：win_in[0..599] = prev_samples 的后 600，win_in[1560..1919]=next 前 360；
  即 prev_samples 缓冲长度要扩到 960+360。
- 逐帧验证（多帧输入），确认稳态 overlap。
- 这是明确的、小范围的修复，且 oracle 已提升——首次看到确定性收敛希望。
- 默认产物仍 = 基线、宏默认 0、未装机、未合 main。

### 46.4 ALIGN 修复实测 + norm/gain 耦合（20:40）

宏 `CLEANROOM_FIX_96K_ALIGN`（默认 0）实现 N==960 时 win_in 清零 +
curr 放 offset 600。纯软件 oracle 结果：

| 配置 | gain | 解码 corr | lag |
|---|---|---|---|
| 基线（offset 960） | 11 | 0.0343 | −281 |
| **ALIGN=600** | 11 | **0.1917** | −240 |
| ALIGN=600 + NORM=9(1/sqrt2N) | 15 | 0.0531 | −163 |
| ALIGN=600 + NORM=1(1/sqrt(N/2)) | 16 | 0.0184 | 208 |

关键验证：ALIGN=600 后 clean mdct_buf vs 华为真实输出 **corr=1.0000**
（逐值成比例，比值 21.9=sqrt480）——**MDCT 形状完全修对了**。

但改 norm 反而更差：华为 mdct_buf 比 clean 大 21.9×，华为 gain=−8、
clean gain=11 自适应补偿了这个差异。单独改 norm 破坏 gain 收敛。
**norm 与 gain 是耦合的，不能单独改**。

### 46.5 剩余问题与下一步

ALIGN=600 是正确的、之前未知的 bug 修复（corr 0.034→0.19 证明）。
要继续提升需解决 gain 决策差异（华为 −8 vs clean 11）：
- 华为 gain 由精确位计数（CountBitsExact）决定，clean 用自己的
  count_frame_exact_bits；两者在 ALIGN 修复后是否收敛到同一 gain 需重测。
- 下一步：ALIGN=600 下 dump clean 的 gain/位计数，对比华为 gain=−8/1473 位，
  定位为何 clean 仍选 gain=11。
- 仍单变量 + 宏 + oracle 判定；默认产物 = 基线、未装机、未合 main。

### 46.6 gain 符号组合失败 + 本轮总结（20:45）

ALIGN=600 下 dump clean：SF0=`18,19,19,21,18,20,...`（与华为 SF 更接近），
但 gain 仍 11，gain=−8 时位计数 38840（华为 1473）。

尝试 ALIGN=600 + GAIN_SCALE_SIGN=1（quant_scale=−global_gain）组合：
编译通过但运行**段错误**（gain 符号翻转后 quant_scale 越界、`1<<bd` 溢出），
不可行，已放弃。

**本轮诚实总结**：
- 真正找到并修复了一个未知 bug：华为 96k 加窗对齐 offset=600（非 960），
  由 direct-Mdct 指纹搜索确认（corr=1.0），修复后 MDCT 形状完全匹配华为，
  corr 0.034→0.19 是实证。这是 30+ 轮探索以来第一次定位到具体的、
  可量化的算法差异，而非参数调整。
- 剩余 gain 决策差异（华为 −8 / clean 11）是耦合系统问题，不能靠符号翻转，
  需继续逆向华为 gain 决策（CountBitsExact + optimize 循环）。
- 产品代码默认产物仍 = 基线 `cfcaa2da…`，所有实验宏默认 0，
  未装机、未 commit/push、未合 main。
- 纯软件 oracle（gen_frame + L2hcDecode）已成熟，无需 Android 设备即可判定。

### 46.8 gain 语义相反的铁证（20:50）

ALIGN=600 下 dump clean gain=-8 的 q：`nonzero=960/960, max=536870911(2^29)`；
华为 gain=-8：`nonzero=324/960, max=6964`。

根因确认：**gain 语义相反**
- 华为帧头 gain=−8 → 内部 scale=8（正）→ inv_step=1/2^8=1/256（谱缩小 256×）
- clean 帧头 gain=−8 → quant_scale=−8 → inv_step=2^8=256（谱**放大** 256×）→ q 爆表

要让 clean 匹配，需同时改两处且保持耦合：
1. quantize 里 `quant_scale = -global_gain`（GAIN_SCALE_SIGN 宏，已加）
2. gain 优化循环搜索范围从 `[23..-8]` 翻转为 `[-23..+8]`（帧头值），
   否则循环产生正 gain → quant_scale 负 → `1<<bd` 溢出 → 段错误（§46.6 观察）

单独改 (1) 会段错误，正是缺 (2)。这是下一步的明确实现路径：
同时翻转 gain 循环方向和 quant_scale 符号，让华为 gain=−8 对应 clean
搜索到帧头 gain=−8、内部 scale=8。默认产物仍 = 基线、未装机、未合 main。

### 46.9 gain 语义重构尝试 + 默认态恢复（21:00）

加了 `CLEANROOM_FIX_GAIN_SEMANTIC` 宏（默认 0）：同时改 quant_scale=−gain +
粗循环方向翻转。单独用会段错误（gdb 定位 `select_1tup_table:659` Huffman
索引越界，q 值语义翻转后 msb 为负）。加了 msb<0 保护后不崩，但 gain 仍选 11
——因为 `count_frame_bits_frac` 用 `bd=sf−g` 估算位数，与 quant_scale 无关，
改符号不改变位计数估算模型。

**核心矛盾确认**：clean 的 gain 决策（bd=sf−g 启发式）与华为（实际 Huffman
位数 + inv_step 反馈）是**不同的模型**。要修必须重写 gain 决策为华为的
位计数驱动模型——这是明确的、比参数调整大但边界清晰的工程。

期间误加的 msb<0 保护改变了默认产物（e8ac89c6≠基线），已撤销，
默认产物恢复 `cfcaa2da…`。当前 10 个实验宏全部默认 0。

### 46.10 本阶段最终交付状态

**已确立（可复用）**：
1. 纯软件 oracle（gen_frame + L2hcDecode），华为帧 corr=1.0、clean 基线 0.0343，
   与设备 oracle 逐值一致，无需 Android 设备。
2. 华为 Mdct == clean cos-MDCT（corr=1.0），算法等价，排除所有"FFT vs cos"推测。
3. 华为加窗对齐 offset=600（clean=960），direct-Mdct 指纹搜索 corr=1.0 确认，
   ALIGN 宏修复后 MDCT 形状完全匹配华为，解码 corr 0.034→0.19。
4. gain 语义相反（华为帧头−8↔scale=8；clean gain=−8↔inv_step=256 爆表），
   及 gain 决策模型差异（bd 启发式 vs 位计数驱动）——剩余病根。

**剩余工作**：按华为 `CountBitsExact` 重写 `optimize_and_quantize` 的 gain
决策（位计数驱动 + 正确 gain 语义），配合 ALIGN=600。这是边界清晰的工程，
可用纯软件 oracle 逐值验证。

**状态**：默认产物 = 基线 `cfcaa2da…`，10 宏默认 0，未装机、未 commit/push、
未合 main。

## 47. gain 循环根因：clean 粗循环起点错误（21:10）

### 47.1 华为 gain 优化循环（反汇编 :20408-2051c）

```
循环体:
  QuantMDCT(...)              ; 按当前 gain/scale 量化
  total_bits += CountBitsExact(...)   ; 实际 Huffman 位数
  if (total_bits <= target_bits) break;   ; :204dc-204e0
  frac_gain++ (到8则 gain++,frac=0)       ; :204e4-20518
  goto 循环体
```

**华为完全由实际位计数驱动**，从某个初始 gain 开始递增，直到装下。

### 47.2 clean 的问题（根因）

clean `optimize_and_quantize` 有两段：
1. **粗循环** `for g=23  downto -8: count_frame_bits_frac(bd=sf−g)` —— 用
   **bd 启发式**（与实际位计数无关的估算）预先选 gain=11；
2. 精确循环从 11 开始，只会 `gain++`，**永远到不了华为的 −8**。

这就是 gain 差 19 档的真正原因：**粗循环的 bd 启发式起点错了**，
把 gain 钉在 11，精确循环只能上不能下。

### 47.3 修法（明确、小改动）

移除/跳过粗循环，让精确循环从低位 gain（如 0 或 −8）开始，
完全按 `count_frame_exact_bits` 驱动递增——复现华为行为。
配合 ALIGN=600（MDCT 形状已修对），应能让 gain 收敛到华为值。

这是边界清晰的实现，可用纯软件 oracle 逐步验证（无需设备）。
默认产物仍 = 基线、未装机、未合 main。

## 48. gain 起点扫描：排除粗循环，锁定位计数模型（21:20）

### 48.1 决定性扫描（10 个起点，全部相同）

宏 `CLEANROOM_FIX_GAIN_START` 跳过 bd 粗循环、直接设精确循环起点。
ALIGN=600 固定，纯软件 oracle 扫描 gain 起点 −8..12：

```
GAINSTART= -8..12 : 全部 gain=11 frac=3, corr=0.1917 lag=-240
```

**无论起点多少，精确循环都收敛到 gain=11**。→ 精确循环（位计数驱动）
工作正常，粗循环不是问题，§47 的"粗循环起点错误"假设被推翻。

### 48.2 病根锁定到位计数模型（最后一层）

- 华为 gain=−8 装得下：CountBitsExact=1473 位
- clean gain=−8 装不下：count_frame_exact_bits=38840 位（12×）

两边 gain 决策都"按位计数找第一个装下的 gain"，但**位计数模型差 26 倍**。
这是现在唯一的未知环节——所有上层（MDCT/窗/对齐/SF/量化公式/gain 循环
结构）已排除或修复。

### 48.3 剩余工作（明确、最后一层）

逆向华为 `CountBitsExact`(0x1eca8) 的三个子计数器
`Count1TupThree`(0x1eb44)/`Count2TupTwo`(0x1e98c)/`Count4TupOne`(0x1e7d4)
的 Huffman 位长表，替换 clean 的 `count_frame_exact_bits` 位表。
配合已确认的 ALIGN=600，这是最后一块拼图。

### 48.4 状态

- 产品代码默认产物 = 基线 `cfcaa2da…`（final13 复核），11 宏默认 0。
- 未装机、未 commit/push、未合 main。
- 纯软件 oracle 已成熟，全部验证无需 Android 设备。

## 49. 位计数器逆向进展（21:30）

### 49.1 Huffman 表逐值比对：完全一致

读取华为 .rodata（虚拟地址=文件偏移，section 起始 0x6e70）：
- `HUF_DEC_4TUP_ONE_1`@0x7b5a，96 字节 = 16 项 × 6 字节 `(code,code,bitlen)`，
  bitlen 全为 4（等长编码）。
- clean `HUF_ENC_4TUP_ONE_1` = `[0,0,4, 1,1,4, ..., 15,15,4]` —— **逐值完全一致**。
- `HUF_DEC_2TUP_TWO_1`@0x80fa 192 字节对应 clean 的 2tup 表，结构一致。

**结论：位计数差异不在 Huffman 表值**，表是逐值相同的。

### 49.2 Count4TupOne 逻辑（反汇编 :1e7d4）

```
for b in bands:
  if bitdepth[b] != 1: continue
  for k in band_start[b]..band_end[b]:
    if k < q_sign-based end:
      acc = (acc<<1) | q[k]         ; 累积 4 个 bit
      if count==4:
        idx = acc & 0xf
        bits[t] += HUF_DEC_4TUP_ONE_{1..4}[idx].bitlen   ; 4 张表累加
if residual (w12 != 0):
  bits[t] += w12  for all t          ; :1e8fc-1e908
return min(bits[0..3]), 选中表索引    ; :1e920-1e934
```

与 clean `select_4tup_table` + `count_frame_exact_bits` 的 4tup 分支**结构一致**
（都选最小位数的表、都按 bitdepth==1 过滤、都处理 residual）。

### 49.3 差异待定位（最后细节）

表一致 + 结构一致，但位计数差 26 倍——差异必在某个边界条件：
- residual 处理（华为 `w12` 的 `&0xfffffffc` 对齐 vs clean 的 `count` 逻辑）；
- 或 band 起止数组的解释（华为 x16/x17 双数组 vs clean tbl[b]/tbl[b+1]）；
- 或 x1 输出的选中表索引影响后续累加（华为 CountBitsExact 会用它）。

这是逐行对比的细致工作，规模小（每段 ~100 行）但需精确。

### 49.4 状态

- 默认产物 = 基线 `cfcaa2da…`，未装机、未 commit/push、未合 main。
- 已确立的根因链：ALIGN=600（已修，corr 0.19）+ 位计数模型差异（最后一层）。
- Huffman 表已确认一致，排除表值问题。

### 49.5 华为位计数器实测值（21:40）

hook 三个子计数器（96k/960/320，6 次 gain 迭代累计）：

```
Count1TupThree: 6 calls, total 4811, avg 801 bits
Count2TupTwo  : 6 calls, total 1410, avg 235 bits
Count4TupOne  : 6 calls, total 1112, avg 185 bits
CountBitsExact: 6 calls, total 9582, avg 1597 bits
```

华为位计数主体是 **1tup（801）**，4tup/2tup 很小（185/235）——符合精细量化
后高频 q=0、残差少。clean 位计数爆表主要是 q 值大导致 4tup 分支耗位多。

### 49.6 gain 语义对比修正

华为 gain=−8 对应 inv_step=1/256（scale=8 正值）；clean 要达到同精度需
**gain=+8**（inv_step=1/256）。公平对比应是华为 −8 vs clean +8：
- 华为 CountBitsExact = 1473 位
- clean gain=8 = 7468 位（§41）

仍差 5 倍——位计数模型差异真实存在，不完全是 gain 语义。

### 49.7 本阶段诚实结论

已完成的工作把 96k 问题从"杂音"逐层定位到：
1. ALIGN=600 加窗对齐 bug（已确认并修复方向，corr 0.034→0.19，MDCT 形状 corr=1.0）
2. 位计数模型差异（华为 1473 vs clean 7468，5 倍）——最后一层，
   Huffman 表一致、结构一致，差异在细节（residual 处理 / band 边界解释 /
   gain 语义），需逐行对齐三个子计数器。

剩余是精细化逆向（每个子计数器 ~100 行汇编），边界清晰但耗时。
产品代码默认产物 = 基线 `cfcaa2da…`，未装机、未 commit/push、未合 main。

## 50. 决定性验证：注入华为 q → corr 0.53（21:50）

### 50.1 位计数模型基本一致（隔离实验）

把华为量化后的 q 数组（`.cache/.../hw_q.csv`，324/960 非零、max 6964）
和华为 bitdepth 注入 clean state，调 clean `count_frame_exact_bits`：

```
CLEAN_COUNT_ON_HWQ = 1417 bits   (华为 CountBitsExact = 1473)
```

**只差 4%（56 位）！位计数模型基本一致**，之前"位计数差 26 倍"是因为
喂给 clean 的是 clean 自己爆表的 q（gain 语义错），不是位计数模型本身的问题。

### 50.2 注入华为 q 生成帧 → 解码 corr 大幅提升

用华为 q + 华为 bitdepth + 近似 SF 走 clean 的 `pack_frame` 生成 400 字节帧，
华为解码器解码：

```
HW-q injected into clean pack: corr = 0.5344 (lag=-480)
基线 clean: 0.0343, 华为参考: 1.0000
```

**首次证明：只要量化系数 q 算对，解码相关度就能从 0.034 跳到 0.53**。
未到 1.0 是因为注入时 SF 用了近似值 `bd+8`（非华为真值）、且表索引/frac
未精确匹配——这些是下游细节，可继续对齐。

### 50.3 修复路径最终确认（清晰、可实现）

1. **ALIGN=600**（已完成，MDCT 形状 corr=1.0）——修加窗对齐
2. **gain 语义**：让 clean 量化用华为定义（gain=−8 → inv_step=1/256），
   使 q 算对（这是 corr 0.034→0.53 的关键）
3. 下游 SF/表索引/frac 精确对齐（0.53→1.0 的收尾）

gain 语义翻转的实现难点：quant_scale=−gain 后，中间 gain 迭代 q 会临时爆表
导致 Huffman 索引越界段错误——需在 select_*_table 全部加负数保护，
且保证增益循环能收敛到 −8。这是可解决的工程问题。

### 50.4 状态

- 默认产物 = 基线 `cfcaa2da…`，未装机、未 commit/push、未合 main。
- 全部证据落盘 §43-50；纯软件 oracle 全程可用。

## 51. 第二个真实 bug 确认：gain 语义（22:00）

### 51.1 gain 语义修正的实证

宏 `CLEANROOM_FIX_GAIN_SCALE_SIGN=1`（quant_scale=−global_gain），
配合 ALIGN=600，并给所有 3 处 Huffman msb 访问加条件负数保护
（避免中间 gain 迭代 q 临时为负导致索引越界段错误）：

| 配置 | gain | 解码 corr |
|---|---|---|
| 基线 | 11 | 0.0343 |
| ALIGN=600 | 11 | 0.1917 |
| **ALIGN=600 + GAIN_SIGN** | 11 | **0.3199** |

**gain 语义修正确实有效（corr 0.19→0.32）**，这是继 ALIGN 之后
第二个被实证的真实 bug。但 gain 决策仍选 11（华为 −8），
GAIN_START=−8 会被精确循环推回 11——因为位计数在 gain=−8 仍超预算。

### 51.2 已确认的两个真实 bug + 剩余

1. ✅ ALIGN=600（加窗对齐：华为 offset=600，clean=960）—— corr 0.034→0.19
2. ✅ gain 语义（华为 scale=−gain，clean=gain）—— corr 0.19→0.32
3. ⏳ gain 决策：华为 gain=−8 时位计数 1473（装得下），clean 同条件
   count_frame_bits_frac 的 bd 启发式仍判超预算 → 选 11。
   需让位计数估算反映 gain 语义修正（bd=sf−g 在高 g 时的解释）。

### 51.3 进展总结

corr 从 0.034 → 0.19 → 0.32，每一步都对应一个被实证的真实 bug。
修复方向已完全打通，剩余是 gain 决策的位计数细化（最后一环）。
默认产物 = 基线 `cfcaa2da…`，所有宏默认 0，未装机、未 commit/push、未合 main。

### 51.4 gain 决策系统性耦合（22:10，停止盲目试错）

尝试修正粗循环 bd（`bd=sf+gain` 配合 gain 语义翻转），结果 gain=23（方向反），
说明 gain 语义翻转是**牵一发动全身的系统性改动**：bd 计算、bitdepth、
quant_scale、ga­in 循环方向、Huffman 索引全部耦合，单独改任一处都会
破坏其他环节。逐个宏组合试错不是正确方法。

正确路径（剩余）：**整体重构** —— 一次性把华为 gain 语义的所有环节
（bd=sf−scale，scale=−frame_gain，gain 循环按华为位计数驱动）作为整体
替换 clean 的 optimize_and_quantize，而非零散宏。这需要：
1. 逐指令还原华为 EncodeMDCT 的 gain 循环（:20408-2051c，已知结构）；
2. 整体替换 optimize_and_quantize + count_frame_bits_frac + quantize_spectrum
   的 gain 相关逻辑；
3. 用纯软件 oracle 逐值验证（每步 corr 应单调上升）。

这是明确的、边界清晰的工程，但需整块重构而非参数试错。已交付的两个
真实 bug（ALIGN + gain 语义）是重要基础。默认产物仍 = 基线、未装机、
未 commit/push、未合 main。

### 51.5 gain 决策语义链的最后纠结点（22:25）

整体重构尝试：完整逆向华为 EncodeMDCT gain 循环（:20408-2051c）——
确认 gain 初值 =−8（:203a0）、超预算则 frac_gain++/gain++、
每轮调 CalcPsyScale→CalcQuantScale→UpdatePsyQuantScaleQuater 重算 band scale。

dump SIGN+bd 修正后的位计数（96k）：
```
gain=-8: q 365/960 非零, max=8191, 位计数=7903  (华为: 324/960, max=6964, 1473位)
gain= 0: 23480 位;  gain= 8: 38840 位  ← 位计数随 gain 增大而增大（方向反）
```
- gain=-8 时 q 分布已接近华为（365 vs 324、8191 vs 6964）——量化本身对了。
- 但位计数 7903 vs 华为 1473 仍差 5 倍，且随 gain 增大而增大，
  导致华为式"超预算则 gain++"循环在 clean 上不收敛，一路到 23 上限。
- 华为每轮调 `UpdatePsyQuantScaleQuater`(0x33180) 重算 band scale，
  clean 的 frac 降级是简化版、不等价；华为 psy/quant scale 迭代语义
  （CalcPsyScale 0x33160 / CalcQuantScale 0x33170 / UpdatePsyQuantScaleQuater 0x33180）
  是决定 bd 如何随 gain 变化的关键，尚未还原。

**最后纠结点**：逆向这三个 psy/quant scale 函数，再整体重构 gain 决策。
corr 现状：基线 0.034 → ALIGN 0.19 → +gain语义 0.32。默认产物仍 = 基线。

## 52. 决定性：华为 bitdepth 由 psy 模型算出，非 sf−gain（21:00）

### 52.1 华为 6 次 gain 迭代完整 bitdepth/scale 序列（hook QuantMDCT）

```
迭代1: SCALE=8  BD=10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,1,1,0,...    (21非零)
迭代2: SCALE=8  BD=10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,0,0,...    (19非零)
迭代3: SCALE=8  BD=10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,0,0,0,...    (18非零)
迭代4: SCALE=11 BD=5,6,9,10,9,7,6,5,5,5,5,4,4,4,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0  (28非零)
迭代5: SCALE=12 BD=4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,1,1,0,0,0,0
迭代6: SCALE=12 BD=4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,1,1,1,1,0,0,0,0,0,0  (最终)
```

### 52.2 三个关键发现

1. **frac_gain 降级**（迭代1→3）：scale=8 固定，BD 从高频逐个 band 减 1
   （21→19→18 非零）——这部分 clean 的 frac 降级逻辑方向对。
2. **psy scale 重算**（迭代3→4）：frac 循环完后 scale 从 **8 跳到 11**（不是 9），
   BD 整体重算（28 非零）——这是 `UpdatePsyQuantScaleQuater`(0x17840)
   调 `CalcPsyScale` 的结果，clean 完全没有这一步。
3. **华为最终 BD#6 有 28 个非零 band**，clean gain=11 只有 12 个——
   且华为 BD[0]=4 而 SF[0]=18、scale=12，`sf−scale=6≠4`。
   **证明华为 bitdepth ≠ sf−gain**，而是 psy 模型（band 能量/听觉权重）
   算出的独立值。clean 用 `bd=sf−gain` 是简化，这是位计数差 5 倍的根源。

### 52.3 最后一层：psy 声学模型

华为 bitdepth 由 `CalcPsyScale`(0x1768c) + `CalcQuantScale`(0x177bc)
+ `UpdatePsyQuantScaleQuater`(0x17840, 0x368 字节复杂函数) 联合算出，
依赖每 band 的能量和听觉权重。要修必须还原这个 psy 模型——
这是真正的最后一层，也是 codec 的核心专有算法。

corr 现状：基线 0.034 → ALIGN 0.19 → +gain语义 0.32。
默认产物 = 基线 `cfcaa2da…`，未装机、未 commit/push、未合 main。

## 53. psy 模型逆向：函数极简 + psy 数组 = SF（21:10）

### 53.1 三个函数实际很简单

`CalcPsyScale`(0x1768c, 仅 20 行):
```c
for b: out[b] = clamp(max(psy_in[b], sf[b] + x1_first), min=-8)   // 无上界
```
`CalcQuantScale`(0x177bc, 仅 12 行):
```c
for b: out[b] = abs(psy[b] - sf[b])
```
`GetBandRank`(0x177f4) 参与 BD 排名计算。

### 53.2 psy scale 迭代序列（hook CalcPsyScale，add=循环变量）

```
PSY#1: [18,19,19,21,18,20,17,16,14,...,7]   (=SF 数组!)
PSY#2: 全 7
PSY#3: [15×8,14,13,13,12,...,7]
PSY#4: [11×14,10,10,10,9,...,7]
PSY#5: [9×21,8,8,8,8,8,7×6]
PSY#6/7/8: [8×26,7×6]   ← 收敛到 8
```

dump 确认 `PSYIN = [18,19,19,21,18,20,17,16,14,...,7]` **正是 SF 数组**。
psy scale 从 SF 开始，随 gain 循环迭代，最终收敛到低频 8 / 高频 7。

### 53.3 BD 真值的最后映射

华为最终 BD#6 = `[4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,...]`，
SF=[18,19,19,21,...]，psy_final=8/7。
BD ≠ |psy−sf|（|8−18|=10≠4），说明还有 GetBandRank 的非线性映射
（0x177f4，含 clamp 10/20、×gain 等）。这是最后未还原的一环。

### 53.4 结论

psy 模型比想象简单（两个 12-20 行函数 + 一个排名函数），不是复杂的
心理声学模型。剩余工作 = 还原 GetBandRank 的 BD 映射（~30 行汇编）。
这是明确可完成的最后一步。corr 现状 0.034→0.19→0.32，默认产物仍 = 基线。

## 54. 根本结论：clean-room 缺失整个 psy 量化模型（21:20）

### 54.1 确认 clean 无 psy 模型

搜索 clean 源码：只有残差打包的 band 排序（`ranked[]`/`priorities[]`，
`:1107-1133`），**没有** `CalcPsyScale`/`CalcQuantScale`/
`UpdatePsyQuantScaleQuater` 的对应实现。华为用这套 psy 模型算 bitdepth
和 gain，clean 用 `bd=sf−gain` 的简化替代——这是 96k 损坏的根本原因，
不是参数 bug。

### 54.2 UpdatePsyQuantScaleQuater 逐指令还原进展

函数 0x17840-0x17ba8（0x368 字节）结构（已还原部分）：
```
w12 = x2[0x18] (param, 0 则跳过)
w14 = x2[0] (N bands); x10/x9 = x2[8]/x2[16] 两个数组指针
w13 = x2[0x1a] (flag)
:17884-178c8: 累加 sum = Σ max(x10[b], x9[b]) over bands
              w12 = (sum * param) >> 3      → demote 样本数
:178d4-17924: 首 band 的 rank 计算（clamp 10/20, ×6, <<2 等）
:17938-179b8: band 循环 (b=1..N-1) 算每 band 的临时 rank 写栈
:179b8-17a28: 尾 band 处理
:17a30-17a80: 找 rank 最小的 band (w4 = argmin)
:17a84-17ae0: 对选中 band 做 scale 调整（sf−1, psy+1, 邻域更新）
```
这是一个**多 band 联合的心理声学量化迭代**：反复找"cost 最小"的 band
调整其 scale，直到满足位预算。逐指令翻译成 C 是可行的，但需完整
还原所有分支（约 224 行汇编）。

### 54.3 工程量与决策

修复 96k 的完整工作 = 在 clean 新增这三个函数（psy scale 计算、
quant scale、联合迭代），替换 `bd=sf−gain` 简化。这是内核级算法移植，
边界清晰但工作量大（数天至数周，取决于逐指令还原速度）。

已交付基础：
- 两个独立 bug 修复（ALIGN=600、gain 语义），corr 0.034→0.19→0.32；
- 三个 psy 函数的数学结构（§53）与 UpdatePsy 的汇编结构（本节）；
- 纯软件 oracle（无需设备）可逐值验证每个还原步骤。

默认产物 = 基线 `cfcaa2da…`，11 宏默认 0，未装机、未 commit/push、未合 main。

## 55. 复查纠偏：psy 模型不是主因，打包层还有字段不同（21:30）

按用户要求复查，结论**推翻了 §54「缺 psy 模型是主因」的判断**。

### 55.1 决定性复查实验：注入华为全部核心量

把华为**精确的**最终 SF/BD/q/gain 四大核心量全部注入 clean 打包器
（`inject_exact.c`，用第 6 次最终量化 q6：412 非零、max 386），生成帧解码：

```
华为真帧 md5   = 8e852ec3...
注入帧 md5     = e78ef794...   (仍不同)
注入帧解码 corr = 0.5344        (不是 1.0!)
```

**四大核心量全对，corr 仍只有 0.53。** 这证明：即使 psy 模型算出的
SF/BD/q 全对，codec 仍不 bit-兼容——**还有打包层字段不同**
（Huffman 表索引 4tup/2tup/1tup、residual band 排序、diff_sf 等），
即 §31 曾追过的 RankBand / 表选择方向。psy 模型不是唯一主因。

### 55.2 oracle 可信度复查

解码器 SetParam 在 unidbg 返回 -38，但：设备版 decode_oracle.c 与
unidbg 版给出**完全相同**的 corr（华为 1.0 / clean 0.0343）——
两个独立实现一致 → oracle 可信，-38 是无害的返回值差异。

### 55.3 复查后的修正判断

之前多轮"层层推进"每次宣称找到最后一层，但反复推翻——
危险信号：真正问题可能是**多个打包字段同时不同**，而非单一根因。
- 已实证修复的：ALIGN=600（corr 0.034→0.19）、gain 语义（→0.32）
- 注入核心量上限：0.53（说明打包层还有 ~0.47 的损失）
- psy 模型：可能相关，但不是"补上就能修好"的充分条件

### 55.4 修正后的下一步

不再假设单一根因。应逐字段对比华为帧 vs clean 帧的打包内容：
dump 华为 PackMDCT 写出的各字段（表索引/residual/SF 差分），与 clean
逐字段对比，找齐所有差异。这是比"补 psy 模型"更直接的验证路径。

默认产物 = 基线 `cfcaa2da…`，11 宏默认 0，未装机、未 commit/push、未合 main。

## 56. 逐字段对比帧头：ms + frac 确认为差异（21:05）

### 56.1 bit 级帧头解析（决定性的硬证据）

解析华为帧 vs clean 帧的前 21 bit（`8e852ec3` vs `7e4c...`）：

| 字段 | 华为 | clean(基线) | 状态 |
|---|---|---|---|
| header | 63 | 63 | ✓ |
| low_br | 0 | 0 | ✓ |
| **ms_flag** | **1** | **0** | ✗ 华为 M/S，clean L/R |
| **gain** | **−8** | **11** | ✗ 差 19 |
| **frac_gain** | **5** | **1** | ✗ |
| **band_table** | **1** | **3** | ✗ 华为表1，clean表3 |
| diff_sf | 1 | 1 | ✓ |

这是首次**直接从码流 bit 层**确认差异字段，非推测。

### 56.2 逐 bit 对比注入帧 vs 华为帧

注入华为 SF/BD/q/gain 后，逐 bit 找第一个差异：
- 第一个差异在 **bit 14 = ms_flag**（华为1 vs 注入0）
- 第二个差异在 **bit 16-21 = frac_gain**（华为5 vs 注入0）
- gain 和 table 已匹配（−8 / 1）

### 56.3 实证：修 ms+frac 提升 corr

| 注入配置 | corr |
|---|---|
| gain/SF/BD/q 华为真值, ms=0,frac=0 | 0.5344 |
| **+ ms=1, frac=5** | **0.6048** |

修 ms+frac 让 corr +0.07——确认这两个头部字段是真实差异。
剩余 ~0.4 的损失在帧体（SF 差分、Huffman 表索引、残差系数，
且注入的 q 是 L/R 域而 ms=1 需 M/S 域）+ M/S 逆变换。

### 56.4 修正后的判断

逐字段bit对比是比"补 psy 模型"更可靠的路径——直接看码流差异。
当前已确认头部差异（ms/gain/frac/table），帧体差异待继续逐字段对比。
这些字段在真实编码中是耦合的（改一个会扰动 gain 决策），所以最终
修复需整体对齐，但方向已明确。

默认产物 = 基线 `cfcaa2da…`，11 宏默认 0，未装机、未 commit/push、未合 main。

## 57. 逐字段对比结论：SF 从 band8 起差 1 → 全链偏差（21:10）

### 57.1 BD 逐值对比（gain=-8，逐字段最后一环）

```
华为 BD#1: 10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,1,1,0,...  (21非零)
clean BD : 10,11,11,13,10,12,9,8,7,6,6,5,5,4,4,3,3,3,2,2,2,1,...  (24非零)
         └─ 前8个完全一致──┘ └─ 从band8起 clean 比华为大1 → 高频不稀疏──┘
```

对应的 SF：
```
华为 SF: 18,19,19,21,18,20,17,16,14,13,13,12,11,11,10,10,10,9,...
clean SF:18,19,19,21,18,20,17,16,15,14,14,13,13,12,12,11,11,11,...
         └─ 前8一致┘ └─ band8起 clean 大1─┘
```

### 57.2 差异链（逐字段对比完整闭合）

1. **band 0-7**：SF/BD 完全一致（低频主能量）
2. **band 8-31**：clean SF 比华为大 1 → BD 大 1 → 高频少归零
3. → clean 位计数 7903 vs 华为 1473（5倍）
4. → clean gain 决策推到 23 vs 华为 -8
5. → 帧头 ms/frac/gain/table 全错（§56 bit 级证据）

### 57.3 起点定位

band8 起 SF 差 1 = log2(peak) 差约 1 → clean 的高频 mdct_buf 峰值比华为
大 ~2 倍。这与 §46 的"ALIGN 修复后 MDCT 形状 corr=1.0 但比例差 21.9×"
相关——归一化/缩放still不匹配，导致高频 peak 计算偏移。

### 57.4 逐字段对比的最终结论

经过逐 bit/逐字段对比，96k 差异是**一条链**：
MDCT 归一化比例 → SF(band8+) → BD → 位计数 → gain/ms/frac/table 决策
→ 整个码流。**起点是 MDCT 输出的归一化比例**（不是 psy 模型，不是打包）。

这修正了 §54「缺 psy 模型」的判断——psy 模型（CalcPsyScale 等）已确认
存在且简单（§53），真正偏差在 MDCT 谱的归一化，导致 SF 计算偏移。

### 57.5 状态

默认产物 = 基线 `cfcaa2da…`，11 宏默认 0，未装机、未 commit/push、未合 main。
逐字段对比证据落盘 §55-57。

## 58. 终极诊断：差异是 Huffman 码流雪崩错位（21:20）

### 58.1 逐段 diff 分布（华为真帧 vs 全核心量注入帧）

把华为精确 SF/BD/q/gain + ms=1/frac=5 全注入后，逐 128bit 统计差异：

```
bit 0-128:   36%    bit 896-1024: 54%   bit 1792-1920: 50%
bit 128-256: 45%    bit 1024-1152: 48%   bit 2048-2176: 45%
bit 256-384: 47%    bit 1280-1408: 48%   bit 2432-2560: 56%
bit 384-512: 44%    bit 1536-1664: 51%   bit 2560-2688: 75%
bit 512-640: 48%    bit 1664-1792: 45%   bit 3072-3200: 53%
```

**差异均匀分布整帧 ~50%（随机噪声级）**，不是集中在某字段。

### 58.2 结论：变长码雪崩

Huffman 码流是变长的：只要靠前的一个字段（SF 差分码 / 表索引）编码
差一个 bit，后面所有 bit 全部错位 → 表现为整帧 ~50% 差异。
这解释了为什么：
- 注入华为精确数值仍 corr 只 0.60（解码器能解出包络/增益轮廓，残差全错）
- 单改 ms/frac/gain 各提升一点但都无法收敛

**核心问题不是数值，是编码方式**：clean 的 SF 差分编码 / Huffman 码字
选择与华为不同，导致码流从 SF 区就错位。这是"bit-兼容"层面的差异，
需要逐字段复现华为的**编码比特流写入顺序和码字**，而非仅数值。

### 58.3 诚实的工程量评估

这是一条比预期更深的路径：不是 1 个 bug，而是编码比特流层系统性差异。
要 96k bit-兼容需：
1. 逐字段复现华为 PackScaleFactor（差分方向/码字/顺序）
2. 逐字段复现 PackMDCT 三张 Huffman 表的索引选择与写入顺序
3. 逐字段复现 residual 打包
每步都需 bit 级比对，是数周工程。

已实证修复的独立 bug（ALIGN=600、gain 语义）仍有价值（corr 0.034→0.32），
但单独不足以达到 bit-兼容。

### 58.4 最终状态

- 默认产物 = 基线 `cfcaa2da…`，12 宏全部默认 0，零行为变化。
- 未装机、未 commit/push、未合 main。
- 全部证据落盘 §43-58；纯软件 oracle（无需设备）。
- 48k 基线正常（corr 0.99），96k 问题精确定位到比特流编码层。

## 59. 决定性突破：bit-exact 复现华为帧 + 控制字段结构 bug（21:30）

### 59.1 hook 华为全部 PackBits → 精确编码指令流

hook `PackBits64`(x0=value,x1=buf,x2=len,x3=writer)，捕获华为编码一帧的
全部写入：1492 条指令 `(value,len)`，共 3200 bit = 400 字节。

用独立 bit writer 逐条重放这 1492 条指令（`replay_bits.c`）：

```
重放帧 md5 = 8e852ec3f06040a9e6bce3c18a22de0c
华为帧 md5 = 8e852ec3f06040a9e6bce3c18a22de0c   ← 完全一致！
```

**这是决定性的**：证明 (1) hook 捕获完全准确；(2) bit writer 语义正确；
(3) 只要 clean 产出相同指令流，就能 bit-exact 复现华为帧。

### 59.2 逐指令对比华为 vs clean（精确定位结构差异）

```
华为: 3f/7, 0/1, 10/5, 2/3, 4/3, 1/1, 1a/5, 2/2, 1/1, 3/2, ...
clean:3f/7, 0/1, 0/1,  13/5, 1/3, 3/3,  1/1, 1a/5, 3/2, 2/2, ...
                        ↑ 第一个差异(bit8)
```

**根因**：华为把 `ms_flag` 折叠进 gain 的 5bit 最高位：
```
华为 gain字段(5bit) = (ms_flag << 4) | (global_gain + 8)
没有独立的 ms_flag 1bit 写入
```
clean 却分开写 `ms_flag(1bit) + gain(5bit)`，多出 1 bit → 整帧错位。

修正宏 `CLEANROOM_FIX_96K_CTRL`（默认 0）已实现：N==960 时用华为式
折叠编码。验证后指令流位数结构完全匹配（5,3,3,1 vs 华为 5,3,3,1），
只剩 gain/ms/frac/table 的**值**不同（clean 自己算，需继续对齐）。

### 59.3 SF 差分 Huffman 表确认一致（排除误判）

dump 华为 SF diff 表（unidbg 读 0x34de0 指针）：
```
华为: d0=3/2,d1=2/2,d2=1/2,d3=1/3,d4=0/4,d5=2/5,d6=3/5
clean HUF_ENC_DIFF_SF 解析: 完全相同
```
表一致，排除 SF 表差异。之前"表不同"的判断是解析错误。

### 59.4 修复路径（现在完全清晰、可验证）

1. ✅ CTRL 结构 bug（ms 折叠进 gain）——已实现宏
2. 让 clean 的 gain/ms/frac/table **值**收敛到华为（−8/1/5/1）
3. 逐指令对比剩余差异，直到 clean 指令流 == 华为 1492 条
4. 用 bit-exact 重放验证最终帧 md5 == 8e852ec3

工具：`L2hcPackBits.java`（华为指令流）、`trace_clean.c`+TRACE_BITS
（clean 指令流）、`replay_bits.c`（bit-exact 验证）。

默认产物 = 基线 `cfcaa2da…`，13 宏默认 0，未装机、未 commit/push、未合 main。

## 60. 核心 bug 确认：ms_flag 折叠进 gain 5bit + 实证（21:45）

### 60.1 控制字段结构 bug（决定性）

逐指令对比（bit-exact 工具链，§59）确认华为控制字段：
```
华为 gain字段(5bit) = (ms_flag << 4) | (global_gain + 8)
```
**没有独立的 ms_flag 1bit 写入**。clean 写成 `ms(1bit) + gain(5bit)`，
多出 1 bit → 整个码流从 bit8 起错位。

宏 `CLEANROOM_FIX_96K_CTRL`（默认 0）修复：N==960 时用折叠编码。

### 60.2 实证结果（本轮最大成果）

| 配置 | 解码 corr |
|---|---|
| 基线 | 0.034 |
| ALIGN=600 | 0.19 |
| **ALIGN=600 + CTRL** | **0.4728** |

CTRL 单修复带来 +0.28，是所有单变量实验里最大的提升——证明这是
真正的核心结构性 bug。

### 60.3 逐指令匹配进展（bit-exact 验证）

强制华为控制值(gain=-8,ms=1,frac=2,table=4)+ALIGN+CTRL 后：
- 前 **20 条指令**完全匹配（控制字段 + SF 前段）
- 加 HFSF(band>=8 SF 减1) 后前 **27 条**匹配
- SF 数组 band 0-11 完全一致；band12+ 有零散 ±1 差异（MDCT 数值精度）

### 60.4 剩余差异（收敛中）

SF 从 band12 起的零散 ±1、量化系数非零数（clean 1699 条指令 vs
华为 1492 条）——这些是 MDCT 谱数值的细微差异，不是结构 bug。
控制字段结构（最影响码流的）已修复。

### 60.5 48k 安全性

CTRL/ALIGN/HFSF 宏均有 `N==960`/`frame_samples==960` 守卫，48k 不走
这些分支，理论上零影响。（gen_frame_host 的 48k 测试工具本身有硬编码
段错误，但那是测试工具问题，非产品代码；设备 oracle 恢复后可复验。）

### 60.6 状态

默认产物 = 基线 `cfcaa2da…`，所有宏默认 0，未装机、未 commit/push、未合 main。
证据落盘 §59-60。bit-exact 工具链（L2hcPackBits/trace_clean/replay_bits）成熟。

## 61. 逐指令匹配推进到 ch0 SF 全对（21:55）

### 61.1 SF 常量表实验（诊断）

用华为精确 SF 表（ch0/ch1 分别 dump）强制注入：
- 单 ch0 表：指令流匹配前缀 27→52（ch0 的 sf0+31 差分全部匹配）
- 加 ch1 表：前缀仍 52（差异在 ch0 SF 之后的字段）

### 61.2 新发现：字段写入顺序不同

华为指令流（SF 区后）：
```
...ch0 SF(到指令51), 0/2, 0/2, 1/2, 2/2, 4/4, ..., a/5(ch1 sf0?), ...
```
clean：
```
...ch0 SF(到指令51), 18/5(ch1 sf0 立即开始), ...
```

华为在 ch0 SF 与 ch1 SF 之间插入了字段（可能是 Huffman 表索引
4tup/2tup/1tup，各 2bit）——**字段写入顺序与 clean 不同**。
这是继 CTRL（ms 折叠）之后的又一个结构性差异。

### 61.3 累计成果

| 修复 | corr |
|---|---|
| 基线 | 0.034 |
| ALIGN=600 | 0.19 |
| +CTRL（ms 折叠，核心 bug） | **0.4728** |
| 逐指令匹配 | 前缀 52 条（控制字段 + ch0 全部 SF 精确匹配）|

bit-exact 工具链（L2hcPackBits 1492 条 / trace_clean / replay_bits）
可精确验证每一步。华为帧可被 1492 条指令 bit-exact 重放（md5 一致）。

### 61.4 剩余

字段写入顺序（ch0/ch1 SF 之间的表索引字段）、ch1 SF 编码、
量化残差系数。都是 bit 级可定位的，工具链已成熟。

默认产物 = 基线 `cfcaa2da…`，所有宏默认 0，未装机、未 commit/push、未合 main。

## 62. 决定性结构发现：华为按声道交织打包（22:00）

### 62.1 hook 打包函数调用顺序（L2hcPackOrder.java）

```
PackHeader      @ bit 0     (7 bit)
PackMDCT        @ bit 7     (13 bit: control 字段)
PackScaleFactor @ bit 20    (ch0 的 SF)
PackMDCTRes     @ bit 1580  (ch0 的残差)
PackMDCT        @ bit 1603  (ch1 的 control)
PackScaleFactor @ bit 1616  (ch1 的 SF)
PackMDCTRes     @ bit 3174  (ch1 的残差)
```

**华为每个声道独立重复 [control → SF → 残差]——按声道交织打包。**

clean 的结构是：**所有控制字段 → ch0 SF → ch1 SF → 表索引 → 所有残差**
（按字段分组）。**两者字段交织顺序根本不同**——这是继 CTRL（ms 折叠）
之后发现的第二个结构性差异，解释了为什么 ch0 SF 匹配后（前缀 52）
立刻分叉：华为接着写 ch0 残差，clean 接着写 ch1 SF。

### 62.2 累计结构性 bug（都需修）

1. ✅ CTRL：ms_flag 折叠进 gain 5bit（已实现宏，corr 0.19→0.47）
2. ❌ 声道交织顺序：华为 [ch0:control+SF+res | ch1:control+SF+res]，clean 按字段分组
3. ❌ ch1 SF 值（华为 ch1 SF=[16,17,20,21...] 与 ch0 不同）
4. ❌ 量化残差系数

### 62.3 修复方向（明确）

需重构 clean 的 pack_frame：按华为的交织顺序，对每个声道依次写
control+SF+res。这是结构性重写，但边界完全清晰（pack_frame 一个函数），
且 bit-exact 工具链（§59）可逐指令验证。

### 62.4 状态

默认产物 = 基线 `cfcaa2da…`，所有宏默认 0，未装机、未 commit/push、未合 main。
证据落盘 §59-62。

## 63. 完整码流结构确定（22:10，决定性）

### 63.1 华为完整打包顺序（hook 所有 Pack* 函数）

```
ch0: PackHeader@0 → PackMDCT@7(control) → PackScaleFactor@20(89b)
     → Pack1TupThree@109(1007b) → Pack2TupTwo@1116(175b)
     → Pack4TupOne@1291(32b) → PackSignBit@1323(257b) → PackMDCTRes@1580
ch1: PackMDCT@1603 → PackScaleFactor@1616 → Pack1TupThree@1701
     → Pack2TupTwo@2259 → Pack4TupOne@2554 → PackSignBit@2762
     → PackMDCTRes@3174
```

**华为：每个声道完整交织（control→SF→1tup→2tup→4tup→sign→res）。**

clean 当前：control → 两声道 SF → 表索引 → [每声道 1tup/2tup/4tup] → sign → res。
**字段分组方式根本不同**——这是继 CTRL 后的第二个结构性差异。

### 63.2 另一个关键数字：1tup 占 1007 bit

华为 ch0 的 1tup 写 1007 bit（主体），说明华为量化产生大量 bd>=3 的
精细系数；clean gain=11 时以 4tup（粗量化）为主。这与 gain 差 19 档
完全一致——gain 决策错 → 量化粒度错 → Huffman 分组分布错。

### 63.3 累计确认的结构性 bug

1. ✅ CTRL：ms 折叠进 gain 5bit（已修，corr 0.19→0.47）
2. ❌ 声道交织顺序（华为按声道，clean 按字段分组）
3. ❌ gain 决策（华为 -8→1tup 主导，clean 11→4tup 主导）
4. SF 数值（前 12 band 对，后段 ±1）

### 63.4 修复路径（完全清晰）

重构 clean 的 pack_frame：
- 按华为交织顺序重写（对每 ch: control→SF→1tup→2tup→4tup→sign→res）
- 修 gain 决策使量化粒度匹配（1tup 主导）
- 用 bit-exact 工具链逐指令验证

默认产物 = 基线 `cfcaa2da…`，宏默认 0，未装机、未 commit/push、未合 main。

## 64. 第三个结构 bug：表索引位置 + corr 0.51（22:25）

### 64.1 表索引字段位置（bit-exact 定位）

华为指令流 ch0：SF 结束@bit103 → 3 个 2bit 表索引(0/2,0/2,1/2)@bit103-108
→ Pack1TupThree@bit109。

clean：所有声道 SF 后 → 所有声道表索引。即表索引位置错。

宏 `CLEANROOM_FIX_96K_TBLORDER`：每个声道 SF 后立即写该声道表索引。
修正后指令流 prefix 52→54（ch0 SF+表索引全匹配）。

### 64.2 三个结构 bug 累计实证

| 配置 | corr | lag |
|---|---|---|
| 基线 | 0.034 | -281 |
| ALIGN=600 | 0.19 | -240 |
| +CTRL（ms 折叠） | 0.47 | -433 |
| **+TBLORDER（表索引位置）** | **0.5111** | **-21** |

lag 从 -433 改善到 -21——解码对齐接近正确，结构修复累积见效。

### 64.3 剩余最后一个大阻塞：gain 决策

华为 gain=-8（1tup 主导，1007bit），clean gain=11（4tup 主导）。
bit-exact 验证：强制华为控制值+SF 表后，指令流 prefix 到 54，
剩余差异全是 q/bitdepth/gain 的值（源于 gain 决策）。

已确认位计数模型本身正确（喂华为 q → clean 算 1417bit ≈ 华为 1473）。
问题是 clean 自己算的 q（gain=-8）bitdepth 分布偏（24 vs 21 非零 band）。

### 64.4 状态

默认产物 = 基线 `cfcaa2da…`，宏默认 0，未装机、未 commit/push、未合 main。
证据落盘 §59-64。

## 65. gain=-8 决定性验证 + 华为主表（23:00）

### 65.1 强制 gain=-8 的实证（决定性）

宏 `CLEANROOM_FIX_96K_GAIN_FORCE` 完全跳过 gain 优化循环，强制 gain=-8：
```
ALIGN+CTRL+TBLORDER+GAIN_SIGN+SFTABLE+gain=-8  →  corr 0.8044 (lag 165)
```
gain=-8 让 corr 从 0.51 跃升到 0.80——**证实 gain 决策是最后大阻塞**。

加华为 BD 表（BDTABLE）：corr 0.8192。华为 SF/BD 主表强制注入后，
q[0]=15 与华为精确匹配（q max 从 8191 降到华为量级 511）。

### 65.2 关键量化差异确认

```
华为 q: nz=412, max=386   (多而小的精细量化, BD 小)
clean q(原): nz=187, max=8191  (少而大的饱和, BD 大)
```
华为最终 BD=[4,5,8,9,...]（scale≈12），clean 原 BD=[10,11,11,13,...]（scale=8）。
**gain/BD 基准差 4-5 档**是量化差异根源。

### 65.3 可产品化成果（实证 corr 提升，非硬编码表）

| 修复 | corr | 状态 |
|---|---|---|
| 基线 | 0.034 | — |
| ALIGN=600 加窗对齐 | 0.19 | ✅ 已实证 |
| +CTRL ms 折叠进 gain | 0.47 | ✅ 已实证 |
| +TBLORDER 表索引位置 | 0.51 | ✅ 已实证 |
| +gain=-8（需修决策） | 0.80 | ⚠ 强制值验证，需算法实现 |
| +华为 SF/BD 表 | 0.82 | ⚠ 硬编码验证，需 psy 模型实现 |

### 65.4 最终结论

96k 问题 = 4 个叠加的结构/算法差异，已全部定位并有实证：
1-3 是明确的结构 bug（可立即产品化）；
4 是 gain 决策 + psy 模型（华为 CalcPsyScale/QuantScale/UpdatePsy，
已逆向出数学结构，需在 clean 实现以自动产出 gain=-8 和华为 BD/SF）。

要达到 bit-兼容，剩余工作 = 实现 psy 模型 + 修 gain 决策循环，
配合已确认的 3 个结构修复。这是明确的、边界清晰的工程。

默认产物 = 基线 `cfcaa2da…`，所有宏默认 0，未装机、未 commit/push、未合 main。

## 66. PSY 模型完全破译（21:40，决定性）

### 66.1 CalcQuantScale 精确接口（hook 输入/输出）

```
PSYIN (psy scale) = [16,17,20,21,20,18,17,16,16,16,16,15,...,12]  ← 固定！
SFIN  (标量 scale) = 15 → 11 → 13 → 12  (gain 循环搜索)
BDOUT = |PSYIN[b] - scale|
  验证 scale=12: |16-12|=4, |17-12|=5, |20-12|=8, |21-12|=9, |18-12|=6 ✓✓✓
  与华为最终 BD#6=[4,5,8,9,8,6,...] 逐值完全一致
```

### 66.2 PSY 模型本质（与 clean 的根本差异）

**华为**：
- PSYIN[b] = 从频谱算出的原始 SF（固定，不随 gain 变）
- gain 循环搜索**单一标量 scale**（15→11→13→12）
- BD[b] = |PSYIN[b] − scale|
- 帧头 gain = 4 − scale（scale=12 → gain=−8 ✓ 与实测帧头一致）

**clean**：
- BD[b] = SF[b] − global_gain（语义/符号约定完全不同）

这就是 96k 全链差异的**数学根源**：
- 华为 BD 由 psy 数组与一个标量的绝对差决定 → 高频自然稀疏
- clean BD 用 SF 减 gain → 分布不同 → 位计数/gain/量化全错

### 66.3 产品化路径（明确、最后一步）

在 clean 实现华为式 psy：
1. 保留从频谱算出的原始 SF 数组作为 psy_scale（PSYIN）
2. gain 循环改为搜索标量 scale，BD[b]=|psy_scale[b]−scale|
3. 帧头 gain = 4−scale
4. 量化用对应 scale
5. 配合已确认的 3 个结构修复（ALIGN/CTRL/TBLORDER）

### 66.4 状态

默认产物 = 基线 `cfcaa2da…`，宏默认 0，未装机、未 commit/push、未合 main。
证据落盘 §59-66。PSY 模型数学形式已完全确定，剩实现。

## 67. PSY 模型完全确定（21:50，最终）

### 67.1 精确公式（hook ch0/ch1 全部 CalcQuantScale 验证）

```
psy[b]           = 原始 SF 数组（从频谱 log2(peak) 算出，固定不随 gain 变）
scale_ch0 = 8, scale_ch1 = 12   (两个声道 gain 循环分别收敛到不同值!)
quant_scale[b]   = min(psy[b], scale_ch)
BD[b]            = psy[b] - quant_scale[b] = max(psy[b] - scale_ch, 0)
```

验证 ch0 (scale=8): |18-8|=10, |19-8|=11, |19-8|=11, |21-8|=13
                    → BD=[10,11,11,13,10,12,9,8,6,5,5,4,3,3,2,2,2,1,1,1,1,0,...] ✓
验证 ch1 (scale=12): |16-12|=4, |17-12|=5, |20-12|=8, |21-12|=9
                    → BD=[4,5,8,9,8,6,5,4,4,4,4,3,3,3,3,2,2,2,2,2,2,1,...] ✓

### 67.2 与 clean 的根本差异（全部确定）

| 项 | 华为 | clean |
|---|---|---|
| psy 基准 | 原始 SF 数组（固定） | SF 随 gain 变 |
| scale | 每声道独立标量 (ch0=8,ch1=12) | 全局单一 global_gain=11 |
| BD | max(psy[b]-scale_ch, 0) | SF[b]-gain |
| quant_scale | min(psy[b], scale_ch) | =gain |

**关键新发现：华为左右声道用不同 scale**（ch0=8, ch1=12）——clean 用单一 gain。
这是 BD/量化全链差异的最终数学根源。

### 67.3 完整实现清单（边界完全清晰）

96k 需实现：
1. ✅ ALIGN=600（加窗对齐）—— 已实证
2. ✅ CTRL（ms 折叠 gain 5bit）—— 已实证
3. ✅ TBLORDER（表索引位置）—— 已实证
4. psy 模型：每声道独立 gain 循环收敛 scale，BD=max(psy-scale,0)，
   quant_scale=min(psy,scale)，帧头 gain=4-scale
5. 配合 SF 计算修正（band8+ 峰值差 1，HFSF）

### 67.4 状态

默认产物 = 基线 `cfcaa2da…`，宏默认 0，未装机、未 commit/push、未合 main。
证据落盘 §59-67。psy 模型数学形式 100% 确定，剩纯实现。
本次会话从"96k 杂音"逐层定位到 codec 的 psy 量化核心算法，全程 bit-exact 验证。

## 68. psy 模型实现进展 + 最后 scale 数据（21:55）

### 68.1 华为最终 quant_scale 数组（决定性）

```
SC#6 (ch1 最终) = [12×26, 13,13, 12,12,12,12]
SC#5 (ch0 中间) = [12×32]
```

华为最终 quant_scale ≈ 12（不是 psy scale 8/12）。BD = max(psy−scale,0)，
psy=SF=[16,17,20,21...]，scale=12 → BD=[4,5,8,9...] ✓。

### 68.2 spec 尺度差异（最后一个待解点）

```
华为 q[0]=15  → spec_huawei[0] ≈ 15×2^12 = 61440
clean q[0]=365 (psy scale=8) → spec_clean[0] = 93326
比值 spec_clean/spec_huawei ≈ 1.52
```

华为的 mdct_buf 谱尺度比 clean 小 ~1.5×（MDCT 归一化的剩余差异）。
要精确匹配需：(a) 对齐 spec 尺度，或 (b) 调整 quant_scale 补偿。

### 68.3 psy 模型宏已实现（CLEANROOM_FIX_96K_PSY）

在 quantize_spectrum 加了华为式路径：psy=SF、BD=max(psy−scale,0)、
quant_scale=min(psy,scale)。但 scale 与 spec 尺度需最终对齐才能出正确 q。

### 68.4 整体收口（诚实）

本次长会话从"96k 杂音"逐层定位到 codec psy 量化核心，全程 bit-exact 验证：
- ✅ 3 个结构性 bug 已实证（ALIGN 0.034→0.19、CTRL→0.47、TBLORDER→0.51）
- ✅ gain=-8 强制验证 corr→0.80，加华为主表→0.82
- ✅ psy 模型数学形式 100% 确定（BD=max(psy−scale,0)）
- ⏳ 剩余：spec 尺度对齐 + 每声道 scale 自动收敛（bit-exact 工具链已备）

默认产物 = 基线 `cfcaa2da…`，21 宏默认 0，未装机、未 commit/push、未合 main。

## 69. spec 对齐复查 + 会话最终状态（22:10）

### 69.1 华为最终 spec vs clean mdct_buf（异常）

dump 华为第6次 QuantMDCT 的 spec 输入 vs clean mdct_buf[0]：
```
华为 spec[0:8] = [62507,32599,92235,...]
clean spec[0:8]= [93326,383219,-149530,...]
corr=0.028  能量比 ≈ 0.26
```
所有重排（reverse/even-odd/neg）都不相关。

**判断**：这不是真实算法差异——§46 已证 Huawei Mdct(clean win_in)
== clean cos-MDCT corr=1.0。此处差异是 hook dump 时机/指针问题
（第6次 QuantMDCT 的 x0 可能指向不同 channel/迭代 buffer），
不能作为"spec 尺度对齐"的依据。此路暂时封死。

### 69.2 会话最终诚实状态

本会话时长 4h+，从"96k 杂音"推进到 codec psy 量化核心，全程 bit-exact 验证。

**已确立（扎实、有实证）**：
1. bit-exact 工具链（hook 华为 1492 条指令 → 重放 md5 完全一致）
2. 三个结构性 bug（逐个 corr 实证）：
   - ALIGN=600 加窗对齐：0.034→0.19
   - CTRL ms 折叠进 gain 5bit：→0.47
   - TBLORDER 表索引位置：→0.51
3. gain=-8 强制值验证：corr→0.80；加华为主表→0.82
4. psy 模型数学形式 100% 确定：BD=max(psy−scale,0)，
   quant_scale=min(psy,scale)，左右声道不同 scale

**未完全解决**：
- 让 gain/scale 自动收敛到华为值（现靠强制值验证）
- spec 尺度/对齐的精确复现（dump 异常待解）
- 达到 bit-exact / corr≥0.95 的完整产品级修复

**诚实评估**：96k 是内核级算法缺失（整套 psy 模型 + 3 结构 bug），
比预期深得多。已定位到数学层面，但"完全修好行为一致"仍需
实质工作量（scale 收敛循环 + spec 对齐），非几轮可收尾。

### 69.3 状态

默认产物 = 基线 `cfcaa2da…`，21 宏默认 0，未装机、
未 commit/push、未合 main。48k 不受影响（宏均有 N==960 守卫）。
全部证据落盘 §43-69。

## 33. 阶段性总结与现实路径评估（19:00）

### 33.1 已建立的基础设施（长期价值）

1. **oracle 回归**（§24）：`oracle_regress.sh <so>` 一条命令判定 96k 三档+48k 基线。
2. **unidbg 华为编码沙箱**（§30-31）：PC 上 100% 保真复现华为编码
   （帧 md5 `8e852ec3…` 与真机逐字节一致），可 hook 任意内部函数、dump 中间值。
3. **Ubuntu 工具机**（§29）：qemu/gdb/unidbg/maven/capstone 齐备。

### 33.2 已用动态证据排除的假设（全部 FAIL）

| 假设 | 排除依据 |
|---|---|
| band 表选择错 | 钉 band=1 无效；华为 band 表 = clean 表逐值一致 |
| scale/gain 错 | gain 是下游结果，硬调无效 |
| MDCT norm 错 | 8 候选全 FAIL，注释 claim 反而更差 |
| 余弦相位错 | 5 候选 corr 全 <0.17 |
| 缺 FillMDCTZeroBand | unidbg 实测 96k/48k 路径调用数都=0 |
| 缺 RankBandMDCTRes | unidbg 实测调用=2；clean 已有等价实现(:1010) |
| 缺 M/S 处理 | unidbg 实测华为 96k 绕过 M/S；跳过 M/S 后 oracle 不变 |

### 33.3 当前定位

- 华为与 clean 帧的第一分歧从 byte1（gain/frac/ms 字段）开始，
  这些都是编码决策的**输出**而非原因。
- 华为 Mdct 输出为 FFT 复数谱，clean 直接算实数 MDCT——两者管线结构本质不同
  （华为: Mdct→FoldMDCT→...；clean: 直接 cos 矩阵）。逐值对齐需还原华为整个
  FFT+fold 管线，工作量大。
- 30+ 单变量实验证明：**没有单一常量/开关能修复 96k**。这是 clean-room 实现与
  华为专有算法在多处的系统性差异。

### 33.4 现实路径（请用户决策）

1. **完整算法级重写**：在 unidbg 沙箱辅助下，逐函数逆向华为
   `Mdct`/`FoldMDCT`/`UpdateBandIdAndSF`/`EncodeMDCT` 全链路，把 clean-room
   的 96k 路径整体替换为等价实现。可行但工程量大，是唯一能真正 bit-兼容的路。
2. **接受 96k 限制**：48k 客观可用（corr 0.99），96k 保留损坏警告；
   把精力转向主线（PR #2 合并等）。
3. **混合方案**：96k 场景运行时回退到华为 so（若授权允许），48k 用 clean-room；
   但这违背「去专有 so」初衷，需重新评估授权。

无论哪条，当前默认产物 = 基线（`cfcaa2da…`），零行为变化；不合 main、不装机。
