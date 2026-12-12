# 版本发布说明

## 1.0.5-l2hc-2（2026-12-12）

这是 L2HC 版本的稳定性更新，主要解决"耳机显示已连接、声音却从手机外放或没有声音"的问题，
以及耳机 L2HC 能力未被正确激活的情况，并让四种音质档位都能正常工作。以下改动普通用户均可感知。

**修复的问题：**

- **修复耳机连上了却从手机外放 / 没有声音。** 现在连接华为耳机后能稳定用耳机出声，
  不再出现"显示已连接但手机喇叭在响"的情况，首次连接时有时无声的问题也一并修复。
- **修复耳机 L2HC 能力未被正确激活。** 改善了配对和连接时的识别流程，让耳机的 L2HC 能力
  被正确激活；耳机晚一点上报能力的情况也能正常处理。
- **修复四个采样率档位中部分档位无声音。** 44.1k / 48k / 88.2k / 96k 四档现在都能正常出声，
  在系统"蓝牙音频采样率"里切换后无需手动重连，声音会自动切换过来。
- **修复切换采样率后设置被改回的问题。** 之前选好的音质档位偶尔会被自动改回默认值；
  现在会一直记住你的选择，重启手机、断开重连都保留。首次使用时会按耳机支持的最高档位自动设置。
- **修复高码率档位只是显示、实际没生效的问题。** 960k / 640k 等高档位现在是真实生效的音质，
  不再是"选了但没变化"。
  **注意：部分耳机本身不支持高码率，强行使用可能出现杂音、断续或无声。模块提供强制启用选项，
  但由此产生的任何问题不予保障，请按耳机的实际支持能力选择。**
- **修复可能影响其它蓝牙耳机的问题。** 现在只有确认支持 L2HC 的耳机才会走模块逻辑，
  使用 LDAC / AAC / SBC 的普通耳机行为不受影响。

**改进：**

- **音质档位更清晰。** "L2HC 播放音质"里的档位名称改为与实际码率一致的标注，
  自适应档会从耳机支持的最高音质开始，连接质量下降时自动下调，恢复后再升回来。

升级说明：包名不变，可在原版上直接覆盖安装，旧的音质和采样率设置会自动迁移、不会丢失。

**但安装后有一件必须做的事：本次新增了「系统框架」作用域，不勾选则外放修复不生效。**
请打开 LSPosed → 模块 → CodecInjector → 作用域，在原有的「蓝牙」「设置」等条目之外，
新增勾选「系统框架（System Framework / android）」，然后重启手机。
若漏掉这一步，仍会出现耳机已连接、声音却从手机外放的问题。

---

# Release Notes

## 1.0.5-l2hc-2 (2026-12-12)

A stability release for the L2HC build, focused on the "earbud shows connected but sound comes from
the phone speaker, or there is no sound at all" failure, on the earbud's L2HC capability not being
activated correctly, and on making all four sample-rate tiers work. Everything below is
user-visible.

**Fixes:**

- **Fixed sound coming from the phone speaker, or no sound, while the earbud shows connected.**
  Huawei earbuds now reliably play through the earbud instead of the phone's speaker; the
  occasional silence on first connect is fixed as well.
- **Fixed the earbud's L2HC capability not being activated correctly.** Pairing and connection
  handling is improved so the capability is activated reliably, including when the earbud reports
  it late.
- **Fixed missing audio on some of the four sample-rate tiers.** All four tiers — 44.1, 48, 88.2
  and 96 kHz — now produce sound. Changing the system "Bluetooth audio sample rate" no longer
  needs a manual reconnect; the stream switches over on its own.
- **Fixed the chosen rate being reset after a switch.** Your selected rate used to be occasionally
  overwritten by the default; it is now remembered across phone restarts and disconnects. On first
  use it is set automatically to the highest tier the earbud supports.
- **Fixed the high bitrate tiers being display-only.** 960k and 640k are now real, active audio
  quality levels rather than options that changed nothing.
  **Note: some earbuds do not support high bitrates. Forcing them may cause crackling, dropouts or
  silence. The module offers a force-enable option, but provides no guarantee for any resulting
  issues — please choose a tier your earbud actually supports.**
- **Fixed a possible impact on other Bluetooth earbuds.** The module logic is now applied only to
  earbuds that confirm L2HC support; LDAC / AAC / SBC earbuds behave as before.

**Improvements:**

- **Clearer quality options.** The "L2HC playback quality" labels now match the actual bitrates.
  Adaptive mode starts from the earbud's highest supported quality, steps down when the link
  quality drops and steps back up once it recovers.

Upgrade note: no package-name change — you can install over the previous version directly, and
existing quality/rate settings are migrated automatically.

**One mandatory step after installing: this release adds a new "System Framework" scope, and the
speaker-fix will not work unless you enable it.** Open LSPosed → Modules → CodecInjector → Scope,
and check **System Framework / android** in addition to the existing Bluetooth / Settings entries,
then reboot. Skipping this step will still leave sound coming from the phone speaker even when the
earbud shows connected.
