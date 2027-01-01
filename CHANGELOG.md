# Changelog

Fork note: this repository is a fork of
[LostMyMind/CodecInjectorL2HC](https://github.com/LostMyMind/CodecInjectorL2HC), based on
its 1.0.7 code (2026-12-18). Everything below is this fork's own work, done independently
and verified on-device; it is neither authored nor reviewed by the upstream project, and
all commits stay in this fork. See `docs/fork-modifications.md` for details (Chinese).

## 1.0.16 (2027-01-01)

- **Stronger scene contrast for the phone-side spatial scenes** (L2HC render path):
  wet level ×1.67 (≈-18..-26 dB vs dry, Freeverb-default loudness), per-scene pre-delay
  (theatre 4 ms / cinema 14 ms / hall 22 ms — the main room-size cue), and presets retuned
  monotonically across four dimensions (RT60 ≈0.5/1.5/2.3 s, damping 0.70/0.50/0.22,
  stereo spread 0.3/1.2/1.9 ms).
- New wet RMS telemetry `l2hc_scene_rms` (dry/wet RMS every 256 frames) so the actual
  wet/dry dB ratio can be read from the log instead of guessed by ear.
- The scene reverb lives in the encode path, so the scene differences hold on every
  bitrate tier: adaptive, 320, 640 and 960 kbps alike.

## 1.0.15 (2027-01-01)

- **Fixed: the scene reverb was inaudible.** The Freeverb *input* scaling (0.015) was
  mistakenly applied to the wet *output* as well, putting the reverb ≈70 dB down, so all
  three scenes sounded identical. Wet scale is now 1.2, and presets are recalibrated
  against the exact RT60 formula (3·d/log10(1/fb)).

## 1.0.14 (2027-01-01)

- **Scene presets are now audible on L2HC.** A Freeverb-style stereo reverb engine
  (`l2hc_spatial.cpp`: 8 combs + 4 allpasses per channel, independent L/R state, denormal
  guards) is inserted after the phone-side Dolby stage and before L2HC encoding:
  theatre (short, dark, narrow), cinema (mid), concert hall (long, bright, widest).
  Scene 0 stays a zero-cost passthrough.

## 1.0.13 (2027-01-01)

- **Adaptive bitrate v2.** The adaptive tier now always *starts at 960 kbps* (the old
  logic followed the earbuds' declared 320 and wasted the codec), and only steps down
  (960 → 640 → 320) on send-queue congestion or write failures; the queue drains quietly
  for 5 s and steps back up. Minimum dwell of 3 s per tier, no long cooldowns, no audible
  gaps. Verified by a 5-minute on-device capture: ≈95% duty at 960, zero dropped frames.

## 1.0.12 (2027-01-01)

- **Transient congestion relief for the fixed bitrate tiers.** Fixed tiers still never
  step down permanently, but when the send queue backs up (≥20 frames) the encoder
  temporarily drops to 320 kbps to drain the backlog, then returns to the selected tier
  after 2.5 s of quiet, with a 15 s cooldown. Brings 640 stability in line with 320.
- New launcher icon.

## 1.0.11 (2026-12-22)

- **Fixed the 960 kbps right-ear static.** When the stack fragments an oversized media
  packet it does not prepend the L2HC continuation header to the second fragment, so the
  frame tail (right channel / high-frequency residual) was misaligned. `Packetizer::emit()`
  now pre-formats each fragment with its correct header while still enqueuing a single
  BT_HDR per frame. Pacing due-rounding was also smoothed (nearest-rounding, immediate
  2-frame catch-up on 19 ms tick gaps). New `l2hc_frame_frags` telemetry and a
  "frame shape · N fragments" row in the app.

## 1.0.10 (2026-12-21)

- **MIUI reconfig gate is now located by instruction scanning.** The call site of the
  `is_aidl_enabled()` gate (whose bypass fixes "silent after codec switch") drifted with
  a ROM update (hard-coded 0x6ada30 → actual 0x6adc4c). The hook now walks all executable
  segments via `dl_iterate_phdr`, finds every BL → `is_aidl_enabled` call site, and picks
  the gate by the instruction shape after the call (tbz/adrp/ldrb pattern), with the
  static addresses as a fallback — future ROM updates no longer break the self-heal.

## 1.0.9 (2026-12-21)

- **Fixed: switching to AAC was impossible while L2HC was active.** AAC needs a codec
  preference priority above 1200000 (L2HC's slot priority) to win the selection; L2HC
  selectability is temporarily disabled during the switch.

## 1.0.8 (2026-12-21)

- **L2HC 96 kHz / 960 kbps hardening** (carried from the pre-release commits):
  one encoded frame → one AVDTP media packet (stack handles RTP-compatible fragmentation
  above the peer MTU); transient enqueue failures skip the frame instead of permanently
  muting the stream; RTP timestamps only advance on fully written frames.
- **Driver-level flow control:** watermark guard on the stack send queue (≥24 frames →
  drop the current frame, RTP clock keeps advancing, the earbuds' concealment hides it);
  keep up to 2 catch-up frames per tick (this ROM's audio tick is ≈92 Hz, so catch-up is
  required to hold 100 fps); removed the soft limiter that starved production to ~92 fps.
- **Bitrate no longer locks to 320:** the vendor GetParam readback returns the codec's
  internal quantized values (960 reads back 720/640), so it is diagnostic-only now and
  shown as "codec internal bitrate"; the app's one-per-second poll no longer overwrites
  the user's fresh selection.
- **Codec switch auto-recovery:** switching L2HC ↔ AAC is verified after 1.5 s with real
  AVDT write success times (`port::write_ok_count()` / `ms_since_last_write()`, not the
  misleading `isA2dpPlaying`); on failure the module physically reconnects and re-applies
  the preference — no manual "reconnect audio" needed.
- **Standalone control app "Simple FreeClip2 L2HC":** bitrate (adaptive/320/640/960),
  sample rate, bit depth, codec, spatial mode and scene selection in one page; live
  streaming status (ms since last frame), frame shape (compressed size × fragments).
  Settings persist in the bluetooth process and survive reboots without opening the app.
- Huawei earbud spatial audio on AAC (firmware-side rendering + earbud IMU head tracking)
  with byte-verified SPP frames and regression tests; `0x0B` frame dropped as it is the
  incoming-call head-gesture control, unrelated to spatial audio.

## 1.0.7 (2026-12-15)

- **Head tracking recenters adaptively** (Galaxy Buds and AirPods), after Apple's "bleed to zero"
  centering instead of AOSP's fixed 6 s of stillness:
  - forward follows once the head's average direction has stayed put for 2 s, whether the head
    is still or moving around one direction (looking around, shaking it on one side);
  - it glides there at a rate that grows with the offset: slowly for small offsets, so slight
    tilts are not pulled away, quickly for large ones (up to 60 degrees per second);
  - a new head turn stops the glide at once; the head itself is always tracked directly.
- **Fixed: choosing another codec in developer options did nothing while SSC or AAC-ELD was
  active.** Both registered the highest priority as their default, so a codec the user picked
  only tied with them and lost. They now take the stack's default (still above every built-in
  codec, so they are still chosen on a new connection).
- **Fixed: switching between SSC / AAC-ELD and a built-in codec (AAC, SBC, ...) during a
  connection** was silent, or fell back to the phone speaker on the way back. HyperOS' stack does
  not start the audio HAL session for the new codec on such a switch; the module now does.
- README links the SSC coding loss benchmark from the encoder's description.
- DexKit 2.3.1.
- The KernelSU module `spatializer-zn` is unchanged since 1.0.6.

## 1.0.6 (2026-12-14)

**HyperOS' own Spatializer on CodecInjector's codecs**, with the optional `spatializer-zn` KernelSU
module, and the earbuds' spatial audio setting in charge of HyperOS' sound effect.

- **System Spatializer on software Bluetooth** (optional KernelSU module `spatializer-zn/`,
  Zygisk Next, audio HAL only). HyperOS' Spatializer normally reaches only offloaded Bluetooth;
  the module lets it render to CodecInjector's software codecs:
  - **Rendering:** multichannel content such as Apple Music's Dolby Atmos (7.1.4) is rendered
    before any downmix (`isSpatialized=true`), and HyperOS' Dolby and MiSound effects apply.
  - **Head tracking:** the earbuds' head pose (Galaxy Buds and AirPods) drives the system
    Spatializer.
  - **Two outputs on one stream:** each output gets its own Bluetooth proxy, and the two are mixed
    into the one stream, so notifications play over music and switching sound effects does not
    interrupt the stream.
  - Verified with Galaxy Buds4 Pro over SSC and AirPods Pro 3 over AAC-ELD.
- **No double rendering.** While the system Spatializer is active, CodecInjector's own Dolby stage
  passes audio through and only supplies the head pose. When the Spatializer goes off, it takes
  over again.
- **The earbuds' spatial audio setting drives HyperOS' sound effect** (new `System Framework`
  scope): the Galaxy Buds manager's 360 audio switch, or the mode on HyperOS' AirPods page. On
  selects Dolby, off selects original sound. HyperOS keeps one effect for all Bluetooth devices, so
  each device's own setting is applied again when its stream starts.
- **Galaxy Buds own the sound effect while SSC is in use, as on One UI:**
  - **Settings:** the Sound page's "音质音效" entry says "正在使用 Galaxy Buds 音效" and opens the
    Buds manager's Sound quality and effects page (360 audio) instead of MiSound. With no Buds
    manager running it opens MiSound as before.
  - **Security app** (new scope `com.miui.securitycenter`), video toolbox floating window: the
    Dolby button is hidden; Sound enhancement (音效增强) shows the Buds' **360 音频** and
    **头部跟踪** switches, which set the Buds manager's own switches (its page and the earbuds
    stay in step). The other effect switches there are blocked.
- **Without `spatializer-zn` nothing changes:** the sound effect link, the Settings entry and the
  Security app's changes apply only when the system Spatializer can render to the earbuds (asked
  of the audio policy); otherwise CodecInjector's own Dolby stage renders and HyperOS' sound effect
  controls are left alone, as in 1.0.5.
- LSPosed does not add new scope entries to an enabled module: tick `System Framework` and the
  Security app (`com.miui.securitycenter`) by hand.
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

## 1.0.5-l2hc (2026-12-09)

Huawei L2HC 2.0 support for the FreeClip 2.

- **L2HC 2.0 codec injection.** Registered as vendor codec index 16, codec ID
  `0x0000004c37027dff` (vendor `0x027d`, codec `0x4c37`), 24-bit, 48/96 kHz. The sample rate follows
  the system "Bluetooth audio sample rate" developer option and persists across connections;
  switching it renegotiates and restarts the session automatically, with no reconnect.
- **Native stack encoding path.** Reuses the stack's Huawei `libl2hcV2.so` encoder (bundled in the
  APK) through the stack's own enqueue path — no offload, no direct channel. PCM passes through the
  Dolby Spatializer before encoding. The `0C 00` AVDTP framing was added to SET_CONFIGURATION so the
  stack recognises the codec.
- **Bitrate steps.** A "L2HC playback quality" developer option with adaptive, 960, 640, 320 and
  192 kbps steps; the adaptive ladder starts at 960 kbps, steps down on ACL congestion and recovers
  after a long clean run. The choice persists per device.
- **Settings integration.** L2HC is listed in developer options' codec list and device details page,
  with its own playback quality setting aligned with SSC's.


## 1.0.5 (2026-11-26)

**SSC no longer needs Samsung's encoder.** The module now carries its own open SSC encoder and
includes no proprietary binaries, so releases can be published.

- **Open SSC encoder.** SSC turned out to be CELT (the music codec in Opus) with a few changes. The
  module now encodes it itself, built on libopus 1.3.1 (BSD, `third_party/opus`).
  - The format was worked out by running Samsung's encoder in an arm64 emulator and checking every
    rule against it:
    - a 24-bit range coder;
    - SSC's own 22-band modes with no pre-emphasis;
    - no post-filter tapset;
    - TF symbols only at the normal bitrates;
    - a second allocation table above 192 kbps;
    - the coded band count from the frame header;
    - a 4-byte frame header.
  - A test decoder written along the way reads Samsung's streams symbol for symbol.
  - Frame sizes match Samsung's at every bitrate, and encoding takes under 1% of real time.
  - Verified with Galaxy Buds4 Pro at every bitrate: UHQ 584/291/152 kbps and 48 kHz
    192/128/88 kbps.
  - 886 kbps is not offered: Buds4 Pro firmware plays nothing at that rate.
- **No proprietary binaries.** Samsung's `libScalable_Encoder.so` is no longer loaded, and the build
  never packages it, even if a copy is left in `jniLibs`. The license's additional permission no
  longer mentions it.
- **New log line `event=ssc_link`.** Logged when a stream starts, it shows whether the link allows
  3 Mbps EDR. Buds4 Pro only support 2 Mbps, which is why 584 kbps is their top rate.
- New host test for the open encoder: frame sizes, headers, and an encode/decode round trip.

## 1.0.4 (2026-11-26)

**Upgrade note: the package name changed, so LSPosed treats this as a new module.** After
installing, enable CodecInjector in LSPosed and tick its scope again. Also uninstall the old
`io.github.wxxsfxyzm.galaxybudsport`, or both modules will be active at once. Settings are kept.

- Renamed to CodecInjector throughout:
  - package: `io.github.wxxsfxyzm.codecinjector`;
  - entry class: `CodecInjectorModule`;
  - log tags: `CodecInjector`, `CodecInjectorBuds`, `CodecInjectorSettings`,
    `CodecInjectorAirPods`;
  - broadcast action prefixes and the native namespace renamed to match.
- Preference files renamed. The first time a renamed file is read, the old file's contents are
  moved over and the old file is deleted. This covers per-device UHQ, the Buds' 360 audio and head
  tracking switches, and the AirPods spatial audio mode.
- R8 now also shrinks DexKit's Java layer. The APK goes from 1.5 MB to 1.14 MB, and `classes.dex`
  from 515 KB to 133 KB.

## 1.0.3 (2026-11-26)

- Release builds are shrunk with R8, without obfuscation, so JNI names and log stack traces stay
  readable. The APK goes from 3.6 MB to 1.5 MB. Only the parts of the Kotlin standard library that
  DexKit actually uses are kept, and Kotlin metadata files are no longer packaged.
- The native library is renamed from `libgalaxybudsport.so` to `libcodecinjector.so`.

## 1.0.2 (2026-11-26)

- **Galaxy Buds3 Pro manager support** (`com.samsung.accessory.paranmgr`). Not yet verified with
  the earbuds.
  - The 360 audio, head tracking and UHQ switches all work.
  - The switch states are read from the protocol messages the manager sends to the earbuds, not
    from its obfuscated UI code.
  - Samsung's own sensor library stays off, so it doesn't conflict with this module's head
    tracking.
  - Head tracking data uses the same SPP protocol as the Buds4 Pro.
- Key events are also written to the LSPosed module log, so remote testers only need to export
  the LSPosed logs.
- Module description added (English and Chinese), shown in LSPosed's module list.

## 1.0.1 (2026-11-26)

The project is renamed from Galaxy Buds Port to CodecInjector and gains AirPods support.

**AirPods**

- **AAC-ELD encoding.** Uses the parameters Apple devices send to AirPods: 48 kHz stereo,
  480-sample frames, 265 kbps CBR, Apple's AU framing. Encoding uses the FDK AAC encoder already in
  the Bluetooth stack, so no extra library is needed.
- **Dolby spatial audio.** AirPods and Galaxy Buds share the same Dolby spatial audio processing.
- **AirPods head tracking.**
  - Motion data comes over HyperOS' own AirPods channel rather than a separate connection, so the
    system's battery and noise control features keep working.
  - The motion service is found by name. Verified on AirPods Pro 3.
- **HyperOS' AirPods settings page.**
  - The spatial audio switch is replaced by a drop-down: off, fixed, head tracking, saved per
    device.
  - The AAC switch is removed, because toggling it while AAC-ELD is active leaves the stream
    silent.

**Head tracking (Galaxy Buds and AirPods)**

- Recentering is ported from AOSP's head tracking processor: once the head has stayed within 10.5°
  for 6 seconds, that direction becomes the new forward, and the stage glides there at up to
  0.8 rad/s.
- Up/down (pitch) added. Pitch is measured against gravity: a level head is level, and the sound
  stage stays level in the room.
- One Galaxy Buds role reports a tilted world frame. That role now uses the measured turn and nod
  axes, so nodding no longer shifts the vocals sideways.

**Fixes and improvements**

- Fixed: the 96 kHz (UHQ) preference sometimes didn't apply when the earbuds started the
  connection.
- Fixed: the module stopped sending audio after the Bluetooth stack rejected AAC-ELD packets
  during a pause.
- AirPods and Galaxy Buds share the spatial audio processing: switching back to SSC re-applies the
  Buds manager's 360 audio switch.
- The code is split into `core` (shared parts), `codec-ssc` and `codec-aeld` modules, with `app`
  putting them together.
- Acknowledgements: protocol research from LibrePods, HyperPods-X, aap-head-tracker and HeadTracker
  (this project is an independent implementation); the recentering logic follows AOSP
  `libheadtracking` (Apache 2.0).

## 1.0.0 (2026-11-25)

First release, then called Galaxy Buds Port: Samsung SSC software encoding for Galaxy Buds on
HyperOS 4.

- **Encoding:** SSC 48 kHz and SSC UHQ 96 kHz, encoded on the CPU with Samsung's encoder library.
- **Bitrate:** adapts to the transmit queue, or can be fixed in developer options.
- **Dolby spatial audio:** the phone's own Dolby spatial audio processing (through the AIDL audio
  effect HAL), applied before encoding.
- **Galaxy Buds head tracking:** pose data is read from the Galaxy Buds manager's own SPP
  connection.
- **Galaxy Buds manager integration:** the manager's 360 audio, head tracking and UHQ ("advanced
  sound quality") switches control this module directly; UHQ is saved per device.
- **System Settings integration:** SSC appears in developer options' codec list, with an SSC
  playback quality setting, and the device details page shows the codec in use.
- **Compatibility:** Bluetooth stack functions are resolved by symbol name at runtime, and the
  manager's obfuscated methods are located with DexKit, so system and app updates usually need no
  re-adaptation.

## Known limitations

- Only Xiaomi HyperOS 4 (Android 17, arm64) is supported.
- Galaxy Buds3 Pro support is not yet verified with the earbuds. Head tracking axes for other
  models may need to be recaptured and calibrated.
- The open SSC encoder always signals full bandwidth in the frame header (Samsung's encoder signals
  where the content ends). It is tuned like libopus; on loud low-frequency tones it still trails
  Samsung's encoder.
