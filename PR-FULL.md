# Add L2HC 2.0 codec support for Huawei earbuds (first-class codec)

> PR: `LostMyMind/CodecInjectorL2HC` (`main`) → `wxxsfxyzm/CodecInjector` (`main`)
> Head: `d90aba1`. 49 commits, clean fast-forward (upstream has no commits that are missing here).

**Note on revision:** this description was first posted with the initial PR submission. Since then
several important fixes and improvements were committed (rate/bitrate rework, pairing-time capability
injection, audio-path repair, dynamic bitrate, isolation hardening). This is a **complete, updated
description covering both the original submission and everything added afterward** — replace the old
body with it in full rather than reading it as an incremental patch.

## Summary

This PR adds a **first-class L2HC 2.0 A2DP codec** for Huawei earbuds (verified on FreeClip 2 and
FreeBuds 6i paired to a Xiaomi 17 Pro Max / Android 17, HyperOS 4.0.6 and 4.0.8). It follows this project's existing `port::CodecPlugin` model: one
new **Gradle submodule** (`:codec-l2hc`, built into the same APK — not a separate LSPosed module) plus
a handful of `core` hook helpers. The Huawei encoder is shipped in the APK and `dlopen`ed at runtime,
and configuration lives in device-protected prefs.

It supports all four rates (44.1 / 48 / 88.2 / 96 kHz) via the framework's existing "Bluetooth audio
sample rate" dropdown, with dynamic bitrate tiers (including real 960/640 kbps "overclock" options),
adaptive bitrate, and coexists with hardware-offloaded codecs: L2HC stays on the software datapath
while LDAC and friends keep using the DSP.

## Why L2HC cannot be ported the way SSC was

This is the single most important thing for a reviewer to know, because SSC is the template in this
repo and following it verbatim is what makes L2HC fail.

| | SSC | L2HC 2.0 |
|---|---|---|
| Getting the earbud to offer the codec | register the codec; normal A2DP negotiation is enough | earbud only starts codec discovery **after** a private L2CAP Hiecho/**Echo1** exchange; registering alone yields no L2HC capability |
| Capability source | codec table only | Echo1 audio-SDP replies + L2HC CIE |
| CIE shape | short `09 00 ff 75 …` vendor element | 12-byte CIE (`vendor 0x027d`, `codec 0x4c37`), must be wrapped in AVDTP framing `0c 00` on the wire |
| Rate | fixed by encoder | chosen by framework dropdown (`kUser+8`); must be consistent in **two** places or the earbud ABORTs |
| Encoder | open libopus CELT, bundled as source | proprietary `libl2hcV2.so`, loaded at runtime from our own `nativeLibraryDir` |

Because of this, the PR contains an Echo1 handshake implementation (`a26f8f8`) and a set of native
path repairs that have no SSC equivalent.

## What's in the PR

**1. New module `:codec-l2hc`** (`6047692`, `a26f8f8`, `57de96d`, `c62f436`, `be01960`)
- Codec plugin at index 16, codec id `0x0000004c37027dff`, marked `no_offload_extension()` so the
  stack puts it on the software datapath declaratively — no runtime identity guessing.
- Echo1 handshake: answers msgid 1 (service capability list, **SID 10 = audio**), svc5/cmd1
  (Echo1 SDP, product id marks completion), msgid 45 (13-byte audio capability, asked before and
  after SET_CONFIGURATION) and generic ACKs (filtered by svc/cmd so Echo1 is not corrupted).
  A **proactive** Echo1 is sent at AVDTP link-up (`bta_av_conn_cback`), before GET_CAPABILITIES.
- Java feature / JNI controls / quality setting, wired into the module and release build.

**2. Native audio path** (`95e5479`, `799ffa4`, `9eb99eb`, `10d65b6`, `119d577`)
- Route through the **generic** `A2DP_GetEncoderInterface` dispatcher, not just the vendor entry —
  the stack uses the generic one; hooking only the vendor entry yields no encoder and playback falls
  back to the speaker.
- Repair the AVDTP START handle with the live SCB (a newly registered codec has no cached handle →
  `ERR_BAD_STATE(3)`), gated to this codec's software session only.
- Initialize the encoder at the negotiated rate; write the RTP header ourselves (the stack skips
  `build_header` for this codec).
- Complete the path: `0c 00` AVDTP framing around the CIE, CIE-based rate parsing, and a monotonic
  10 ms pacing loop. Send via the stack's own `bta_av_data_path → AVDT_WriteReqOpt` — no private
  L2CAP channel.

**3. Pairing-time SDP injection and the msgid 35 trigger chain** (`70000bf`)
- Necessary because otherwise **some Huawei earbuds never report L2HC after a factory reset**: the
  earbud's `0xFE35` query found zero records in the phone's SDP database and msgid 35 (device
  description, the Fusion Pairing trigger) was never sent, so codec ID `4C37` vanished from the
  negotiated capabilities.
- `l2c_sdp_forge` parses the stack's `SDP_CreateRecord` / `SDP_AddServiceClassIdList` /
  `SDP_AddAttribute` and writes a UUID `0xFE35` service record at the **first Hiecho frame of the very
  first connection** — after the earbud's query, before the SDP database is finalized; the only window
  in which its advertised capability can still be changed.
- `l2c_echo_rsp` ports the full reply rule table from our own earlier, now-abandoned KSU + LSPosed
  project (described in the Background section below), each rule checked against Huawei-device
  captures (captures win where they disagree).
- Proactive frames: capability request (msgid 1), device description (msgid 35), service advertisement
  (msgid 17), account hash (msgid 44), audio capability (msgid 45). Together these make the earbud
  return an **L2HC audio-capability block** during pairing, so L2HC appears in the selectable list on
  connections where it previously did not. Distinct from the link-up proactive Echo1 above: that is
  for established pairings, this is for first / factory-reset pairings.

**4. Audio-path repair ("direction A2")** (`efaee20`, `4257720`, `59383ec`, `4da210f`)
- L2HC injection alone gave a codec list but sound from the speaker. Two independent MIUI behaviours:
  the first `SET_CONFIGURATION` on reconnect lands on AAC and switching to L2HC hits `Ignore calling
  startSession()`; and AudioPolicyManager does not rebuild the a2dp output on the codec change.
- In system_server (`OutputRebuildProbe` + `SystemServerDexKit`, new): hook `BtHelper.getCodecWithFallback`;
  on an AAC→L2HC identity change reflectively call `makeA2dpDeviceUnavailableNow(address, AAC, false)`
  then `makeA2dpDeviceAvailable(btInfo, L2HC, ...)`, rebuilding output and patch with consistent state.
  Framework methods are located by DexKit feature matching with reflection fallback — no hard-coded
  signatures, and every lookup failure returns early. Native side adds the Q6 `session_restart` rebuild,
  deliberately not gated on `session_started` (the first AAC session uses hardware offload).
- **New scope required: `system` (system_server).** All four methods live in system_server and DexKit
  resolves against its classloader; LSPosed only installs hooks into scoped processes. Without it the
  stack half runs but nothing rebuilds the output — half the fix is inert. The keyword is `system`
  (not `system_server`); LSPosed shows it as "System Framework / android". **Existing users must tick
  it manually on upgrade** — LSPosed does not auto-apply new scopes. The A2 cycle keys on an AAC→L2HC
  identity change; a pure device drop with no codec change does not trigger it (separate, acknowledged gap).

**5. Rate, bitrate and settings** (`293e410`, `bd1c77d`, `751835d`, `a6af2f3`, `9176290`,
`0530c43`, `4d5ad4e`, `bfb5e17`, `cb146d8`, `84d098d`, `e6b042e`, `f875fb1`, `9b49bdd`)
- All four rates — 44.1 / 48 / 88.2 / 96 kHz — through the existing developer-option dropdown. Single-hot
  CIE masks: 44.1=`0x02`, 48=`0x04`, 88.2=`0x08`, 96=`0x10`. The combination mask `0x14` / bitrate
  `0x0F70` seen in some captures is never used — it advertises a combination the earbud never declared
  and causes an ABORT after ~32 frames.
- `select_codec` (selected CIE) and `make_config_adapter` (on-wire SET_CONFIGURATION) share one
  decision so the two can never disagree; `CodecPlugin::make_config` gained a `const void* codec`
  argument to pass the object through.
- Rate switching reconfigures in place over AVDTP instead of a physical disconnect/reconnect; a Q6
  `session_restart` hook rebuilds the HAL session so MIUI's `Ignore calling startSession()` does not
  leave the stream silent. Auto-select only selects the codec — it never writes the sample rate, which
  is owned solely by the switch / correction / first-default paths (a single writer avoids a stale
  callback overwriting a user-chosen rate).
- The rate preference is a stored Hz value (`PREF_RATE_HZ`), not a boolean: on first connect with no
  preference it defaults to the highest rate the peer declares, and afterwards the user's choice is
  kept across reconnects and Bluetooth restarts. The old boolean is migrated once.
- Dynamic bitrate tiers built from what the peer declares: declared tiers are named by position
  (connection / balanced / quality); fixed tiers 320/640/960 the peer did **not** declare are exposed
  as "overclock" tiers that really run at that rate. Mode 0 is adaptive (step down on sustained
  `enqueue_fail`, step up after a long clean run); `setQualityMode` clamps to the dynamic entry count.
  Changing tier affects a live stream immediately. Quality mode and rate persist in device-protected
  prefs.
- Settings integration: L2HC appended to the developer codec list and labelled on the device page;
  a "playback quality" drop-down inserted in the networking category, anchored to the SSC entry's
  order (`sscOrder + 1`) instead of globally reindexing the category (two bridges share it).
- Prefix `L2HC V2` was used briefly and removed — only one L2HC codec remains (`bfb5e17`).

**6. Docs** (`f2861e5`, `09ddf0c`, `8ed1114`, `e62960e`, `2794358`, `abad20a`, `d4e4bdc`, `453392c`, `cc06385`)
- README (EN/CN) device table and bitrate steps aligned with the code; CHANGELOG fork entry;
  `docs/architecture.md` gains an L2HC chapter (incl. Echo1 and the SSC-porting pitfalls);
  `docs/verification.md` gains an L2HC acceptance checklist. `docs/ssc-benchmark.md` is untouched —
  it benchmarks the open SSC encoder and has no equivalent tool for a proprietary codec.

## Pitfalls solved (for reviewers who want the details)

- **Registering a codec is not selecting it.** With no Echo1, the earbud never advertises L2HC.
- **Fixing selectable after the fact does not work.** Re-asking msgid 1 on msgid 45 gets an 18-byte
  reply, but the ROM does not rebuild the selectable list on an existing Hiecho link — it reads SID 10
  only on a **fresh** A2DP connection. Hence the proactive, link-up-time Echo1.
- **Self-loop frame storm.** Our own Echo1 frames enter the stack's echo table; they must be
  identified and dropped or request/reply loops forever.
- **Reply by svc/cmd identity, not payload shape.** A generic ACK that also matches Echo1 breaks the
  audio-SDP exchange.
- **Bare CIE fails.** Without the `0c 00` AVDTP framing the stack sees an empty SET_CONFIGURATION and
  the link drops after ~32 packets.
- **Rate must come from the CIE**, not from a fixed byte offset — after framing, `kOta[8]` happens to
  be `0x4c` and its `0x08` bit was misread as 96 kHz, causing a CLOSE every ~4.5 s.
- **RTP pacing cannot follow the stack's emit callback.** `enqueue_callback` skips ~1 tick every
  13 frames (92.4/s); a timestamp per emitted frame runs 6.8 % slow and jitters the sink into an
  underrun every ~4 s. A monotonic 10 ms slot accumulator (due capped at 4, re-anchored every
  100 ms) yields ~100.1 fps.
- **Settings order.** Copying SSC's `setOrder(i*2)` global reorder made the two quality bridges
  (SSC and L2HC, same category) overwrite each other and push L2HC to the top. Anchoring to the SSC
  entry fixes it.
- **Reinstall does not refresh the menu.** Settings caches the drop-down; kill `com.android.settings`
  after installing (this is a test note, not a code path).

## Verification

Verified on Xiaomi 17 Pro Max (Android 17, HyperOS 4.0.6 and 4.0.8) + FreeClip 2 and FreeBuds 6i,
release-signed build, LSPosed scope enabled:

- Default rate: on first pairing/connect with no stored preference the rate defaults to the highest
  the earbud declares, then the user's choice is kept across
  reconnects. Codec label `L2HC`, `event=l2hc_vendor_config a=48000 b=640`, `enqueue_fail` at 0,
  no ABORT/CLOSE, audio from A2DP (not speaker).
- 96 kHz switch: `event=l2hc_rate_select a=96000` → `event=l2hc_vendor_config a=96000 b=640` →
  `event=l2hc_encoder_init a=96000 b=960`, then `session_restart a=48000 b=96000`; renegotiates and
  rebuilds the session automatically, **no manual reconnect**, no ABORT/CLOSE.
- Bitrate: the available steps are built dynamically from peer-declared tiers plus undeclared fixed
  tiers as "overclock" options; switching a step changes `event=l2hc_bitrate` at once on a live stream,
  and the chosen step is restored after reconnect from prefs. Selecting 640 gives `event=l2hc_bitrate
  a=640`; 960 ran 30 s at full enqueue rate without instability.
- Adaptive stability: ~100 fps, no periodic dropout, flat `enqueue_fail`.
- Coexistence: with a WH-1000XM6 on LDAC, the session stays
  `A2DP_HARDWARE_OFFLOAD_ENCODING_DATAPATH` (`ldac_enc_module.so.1` loaded, bluetooth CPU ~0 ticks),
  confirming L2HC's software path does not displace DSP offload.

- A2 fix: full reproduction/repair 12-12 12:42 — `createAudioPatch`, `deviceIds` showing the BT
  device, `state=STARTED 1track`, PCM frames confirmed writing. Acceptance was always the ear +
  `dumpsys audio` player `deviceIds`; stack/HAL logs alone were not treated as success.
- Rate switching: clean log, two 48↔96 round trips — preference written correctly, `rate_select`
  adopted, `session_restart` rebuilt the HAL session at the right rate, `reconfig_ok`, no write-back
  race, no `datapath is not ready`.
- Isolation: on an LDAC earbud three sample-rate changes produced `autosel_check sel=false cur=false`
  and zero preference writes / reconnects. Native and Java paths are gated on runtime negotiation
  state (`new_registered_codec`, `CODEC.matches(current)`) — no device whitelist.

All native events use tag `CodecInjector`, format `stage=<module> event=<name> a=<int> b=<int>`;
see `docs/verification.md` for the full checklist and log reference.

## Shared reverse-engineering artifacts

The reverse engineering behind this PR produced a reference archive that may help others working on
Huawei's Hiecho / L2HC stack — HCI captures and logs from the P50 Pocket / Hiecho work, the overseas
(global) P60 Pro HarmonyOS firmware with its Bluetooth libraries and symbol tables, plus the notes
behind the pitfalls above. Sharing it here in the hope it saves other developers time:

https://pan.quark.cn/s/fa512264e7b6

(The archive's README documents exactly what each part is and which parts are scrubbed.)

## Background: the earlier, abandoned approach

A few files in that archive are dated November — they come from a separate, earlier project that is
now abandoned, kept only as reverse-engineering reference. That version ran as a KSU/Zygisk module
and borrowed the LHDC codec slot (index 12) to carry L2HC, which required root, a boot script that
overlaid the Huawei libraries into `/system`, ~20 native hooks and an A/B profile switch (DSP offload
vs. software encoding) with runtime guessing of whether the active session was really LHDC or L2HC.
That identity ambiguity was the source of most of its complexity and is why it was dropped in favour
of the approach in this PR: L2HC as a first-class codec (index 16) that simply declares no offload
extension, so the stack routes it in software while LDAC keeps using the DSP. None of the old
project's runtime code is used here.

## Known limitations / out of scope

- **1500 kbps is not reachable from the host.** The earbud can do it on HarmonyOS, but it needs a
  four-layer combination: earbud-side capability advertisement, Huawei vendor properties, UHD
  negotiation (msgid 39 `{1691,1686,10}`) and a controller-private VSC/PHY. A packetizer-MTU
  experiment (forced to 1300) proved ineffective — the stack re-fragments at AVDT using its own
  peer MTU (~883). This PR does not attempt it.
- **L2HC V3 is not supported.** Reverse engineering shows the real V3 engine is
  `AudioHybridEncoder*` (L2HC + LLEncoder dual core); this PR uses the 2.0-compatible
  `AudioL2hcEnc*`. A V3 attempt (dual plugin, then single codec with a variant setting) was
  abandoned: two plugins sharing one codec id collapse at selectable de-duplication, and the variant
  setting reverted on leaving developer options.
- Sample-rate preference is **global**, not per-device; an earbud that does not support the stored
  rate gets one ineffective preference write before falling back.
- The "earbud declares 640 kbps but 640 is still labelled overclock" report is **not fixed here**.
  Suspected cause: `codec_bitrate_mask()` reads the selected config at `kOta` rather than peer
  capability at `kPeerCapability`; needs the affected earbud's capability dump to confirm.

- No changes to SSC/AAC-ELD behaviour; `docs/ssc-benchmark.md` is intentionally unchanged.

## Test environment

- Device: Xiaomi 17 Pro Max, Android 17, HyperOS 4.0.6 and 4.0.8; LSPosed with `com.android.bluetooth`,
  `com.android.settings` and `system` (System Framework) in scope; release build signed with the
  project's release key (debug signatures are not injected).
- Earbuds: Huawei FreeClip 2 and FreeBuds 6i.
- Encoder: Huawei `libl2hcV2.so` bundled under `app/src/main/jniLibs/arm64-v8a/`.
- Build: local Gradle 9.9.2 + JDK 21 (`-Porg.gradle.java.installations.paths=…`), `assembleRelease`.

Encoder provenance: the bundled `libl2hcV2.so` was compared byte-for-byte with the file pulled from a
Huawei P50 Pro (BAL-AL00, 4.2.0.203) — 216632 bytes, **one byte different**, a version stamp at offset
211697 (`0x16c2` vs `0x16d7`). The code validates no version field (`dlopen` + `AudioL2hcEnc*` symbols),
so a user-supplied encoder pulled from their own Huawei device is functionally interchangeable. The
maintainer should decide whether to keep bundling this proprietary binary in a GPL project or require
users to supply it.

Footnote: the occasional Bluetooth process restart on first connect is MIUI UMMS low-memory cleanup
(`scene=pressure rsn=low_memory`, keyed on `free` rather than `avail`), SIGTERM with no tombstone — not
a crash in this module.
