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

| 路径 | 做法 | 判断 |
|---|---|---|
| **1（选用）** | zip 层替换 APK 内 `lib/arm64-v8a/libl2hcV2.so` → zipalign → apksigner 重签 → 覆盖安装 | **推荐**。`sibling_path` 一定命中，dlopen 走 APK 的 nativeLibraryDir，规避 SELinux / linker namespace 限制；不动一行源码；单变量干净 |
| 2（否决） | 把 clean so 直接放 `/data/local/tmp/libl2hcV2.so`，指望 `kFallbackPaths[4]` | **不会生效**：sibling 恒成功（APK 自带 so），`!lib` 条件永不满足；且 `com.android.bluetooth` 域 dlopen `shell_data_file` 大概率被 SELinux / Android linker namespace 拒（待核实，但不作为主路径） |
| 3（否决） | 改 `kFallbackPaths` 顺序 / 加编译期开关强制指定路径 | 要重新走 gradle + 引入代码变量，违背单变量与「先落盘」边界；仅在路径 1 失败时再评估 |

`try_open()`（`l2hc_vendor.cpp:54-97`）的兼容性已由 12-13 逐位对比实验实证：
clean-room so 导出同名 `AudioL2hcEncGetSize/Init/GetParam/SetParam/Apply`，
`GetSize=27344`（在 `1024..32MB` 合法区间内）、`Init=0`、`SetParam=0`、
`Apply=0`、`out_bytes=400`，与 `VendorParams`(16B)/`VendorIo`(88B) 布局一致。
即 **ABI 层已验证可用，本实验只验证码流层是否可解码**。

---

## 2. 前置条件（14:48 只读核对结果）

| 项 | 实测值 |
|---|---|
| 设备 | `ed35afed` / 2509FPN0BC / Android 17，`adb shell id` = uid 2000(shell)，无 root |
| 当前装机 APK | `/data/app/~~CC9L1n-0G8uOWjymzk7XQw==/io.github.wxxsfxyzm.codecinjector-BvzrdhKae_Yadx_B8_c5vQ==/base.apk` |
| 装机 APK md5 | `b064ffd0f972bcdca8ad009aa39d6d54` |
| 本地 release APK | `app/build/outputs/apk/release/app-release.apk`，md5 **完全相同** → 直接可作回滚源 |
| APK 内华为 so | `lib/arm64-v8a/libl2hcV2.so`，216632 B，md5 `dfcfe47883240b84e1f260a16556c9e6` |
| clean-room so | 真机 `/data/local/tmp/libl2hc_clean.so`，47872 B（12-13 14:34，NDK30/clang21 编译） |
| 逐位对比产物 | `/data/local/tmp/{bitmatch,libl2hcV2.so,frame_huawei.bin,frame_clean.bin}` 均在 |
| 签名 | `keystore.properties` 存在（86 B，不入库、不外泄）；build-tools `36.0.0` 有 `apksigner.bat` / `zipalign.exe`；`app/build.gradle:60,66` debug/release 同一 signingConfig |
| 打点格式 | `core/src/main/cpp/port_api.h:11-12`：tag `CodecInjector`，`stage=module event=<name> a=<int> b=<int>` |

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
| 生效指纹 | 流在发 | 耳朵 / `deviceIds` | 结论 |
|---|---|---|---|
| 27344 | 是 | 有声、蓝牙 deviceIds | **非 bit-exact 码流可解码** → bit-exact 不是去专有 so 的必要条件，转方案 C/A 的成本评估 |
| 27344 | 是 | 静音 / 噪声 / 断流、扬声器 | **非 bit-exact 码流不可解码**（或需逐段定位差异）→ 才值得评估 A（全量反编译重写） |
| 27344 | 否（`faulted`/`encode_error`/`vendor_reject`） | — | 编码器参数/帧长兼容问题，不是耳机解码问题；单独定位，勿混入出声结论 |
| 91688 或 unavailable | — | — | 实验未生效，不得下结论，回滚并排错 |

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

| 结论 | 出处 |
|---|---|
| sibling 优先、fallback 兜底 | `codec-l2hc/src/main/cpp/l2hc_vendor.cpp:30-36, 101-112` |
| `GetSize` 打进 `l2hc_vendor_open` 的 a 参数 | `l2hc_vendor.cpp:72-95` |
| 编码参数与码流 emit 路径 | `codec-l2hc/src/main/cpp/l2hc_interface.cpp:284-313, 318-395` |
| 打点 tag / 格式 | `core/src/main/cpp/port_api.h:11-12` |
| 391/400 字节差异、padding 模式、编译命令 | `docs/l2hc-clean-room-encoder-investigation.md:34-75, 89-97` |
| 同签名配置 | `app/build.gradle:42-68` |
| 装机/回滚 APK md5 一致 | 本次 14:48 `adb exec-out cat ... | md5sum` 实测 |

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
