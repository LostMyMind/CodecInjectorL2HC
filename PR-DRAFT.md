# PR #2 description — update draft

> This is **not a new PR**. PR `wxxsfxyzm/CodecInjector#2` (LostMyMind:main → upstream:main) is already  
> open, and its head is this exact commit (`d90aba1`). This text is a proposed **replacement for the  
> PR description**, because the current one was last updated 2026-12-12 14:19 and several statements  
> in it no longer match the code. Keep the sections that are still accurate; update only what is  
> listed below.



---

## Header — replace

```
> PR: LostMyMind/CodecInjectorL2HC (main) → wxxsfxyzm/CodecInjector (main)
> Head: d90aba1. 49 commits, clean fast-forward (upstream has no commits missing here).
```

The existing Summary, "Why L2HC cannot be ported as a plain codec", and the per-commit list of the  
original implementation (`:codec-l2hc`, native path, initial 48/96k, settings, docs, pitfalls,  
reverse-engineering archive, abandoned KSU approach, limitations, test environment) are still valid —  
do not repeat them. The changes below supersede only what they explicitly mention.

---

## 1. Replace the rate/bitrate parts of "Rate, bitrate and settings"

The old description says the rate is chosen by `prefer_96k_for()` and stored as a `rate_96k` boolean,  
with a five-slot fixed ladder `{960,640,320,192}`. **That is no longer the code.**

- **Rate preference is Hz, not a boolean.** `PREF_RATE_HZ` stores 44100 / 48000 / 88200 / 96000.  
  On first connect with no stored preference it defaults to the **highest rate the peer declares**;  
  afterwards the user's choice is kept across reconnects and Bluetooth restarts. The old boolean is  
  migrated once. All four rates work through the framework dropdown.
- **Auto-select no longer writes the sample rate at all.** Auto-select only selects the codec; rate  
  is owned solely by the switch / correction / first-default paths, which already have throttles.  
  Keeping a single writer avoids a stale codec callback overwriting a user-initiated rate change.
- **Rate switching reconfigures in place.** Switching the developer dropdown now uses AVDTP  
  reconfigure instead of a physical disconnect/reconnect; a Q6 `session_restart` hook rebuilds the  
  HAL session so MIUI's `Ignore calling startSession()` does not leave the stream silent.
- **Bitrate steps are dynamic, not five fixed slots.** Display entries are built from what the peer  
  declares: declared tiers are named by position (connection / balanced / quality), and the fixed  
  tiers 320/640/960 that the peer did **not** declare are exposed as "overclock" tiers which really  
  run at that rate. Verified: selecting 640 gives `event=l2hc_bitrate a=640`; 960 ran 30 s at full  
  enqueue rate without instability. `setQualityMode` uses a dynamic clamp to the entry count — the  
  old `mode <= 4` clamp silently turned mode 5 (960) back into adaptive.
- Correction: the old description says "48 kHz is `0x10`". The single-hot masks are 44.1=`0x02`,  
  48=`0x04`, 88.2=`0x08`, 96=`0x10`; the combined `0x14` is never sent.

## 2. Add to "What's in the PR" — pairing-time SDP injection and the msgid 35 trigger chain

This was in the code (`70000bf`) but missing from the old description. It matters because without it  
**some Huawei earbuds never report L2HC at all after a factory reset**:

- Root cause observed: after factory reset the earbud's `0xFE35` query found zero records in the  
  phone's SDP database, and msgid 35 (device description, the Fusion Pairing trigger) was never sent,  
  so codec ID `4C37` disappeared from the negotiated capabilities.
- Fix: `l2c_sdp_forge` parses the stack's `SDP_CreateRecord` / `SDP_AddServiceClassIdList` /  
  `SDP_AddAttribute` and writes a UUID `0xFE35` service record at the **first Hiecho frame of the very  
  first connection** — after the earbud's query would have run, before the SDP database is finalized.  
  That is the only remaining window in which the earbud's advertised capability can still be changed.
- `l2c_echo_rsp` ports the full reply rule table from the earlier project, each rule checked against  
  Huawei-device captures; where the old rules disagreed with the captures, the captures win.
- The protocol layer adds proactive frames: capability request (msgid 1), device description  
  (msgid 35), service advertisement (msgid 17), account hash (msgid 44), audio capability (msgid 45).  
  Together these make the earbud return an **L2HC audio-capability block** during pairing, so L2HC  
  appears in the selectable list on connections where it previously did not.

This complements — but is distinct from — the proactive Echo1 at AVDTP link-up that the old  
description already covers. Link-up is for an established pairing; this is for first pairing and  
factory-reset pairing.

## 3. Add to "What's in the PR" — the audio-path repair (direction A2)

L2HC injection alone was not enough: on the target device (2509FPN0BC / Android 17 / HyperOS 4) a  
plain injection produced a codec list but sound from the speaker. Two independent ROM behaviours caused it:

1. On reconnect the first `SET_CONFIGURATION` landed on AAC; switching to L2HC afterwards hit MIUI's  
   `Ignore calling startSession()`, so the A2DP datapath never started.
2. MIUI's AudioPolicyManager did not rebuild the a2dp output on the codec change, so a successful  
   stack-level switch did not move the audio patch.

Fix, in system_server (`OutputRebuildProbe` + `SystemServerDexKit`, both new): hook  
`BtHelper.getCodecWithFallback`; on an AAC→L2HC identity change reflectively call  
`makeA2dpDeviceUnavailableNow(address, AAC, false)` then `makeA2dpDeviceAvailable(btInfo, L2HC, ...)`  
so output and patch are rebuilt with consistent codec state. Framework methods are located by DexKit  
feature matching with reflection fallback, never hard-coded signatures; every lookup failure returns  
early rather than hooking an arbitrary method. Native side adds the Q6 `session_restart` rebuild,  
deliberately **not** gated on `session_started` (the first AAC session uses hardware offload and never  
passes that hook).

**A new scope is required: `system` (system_server) in `scope.list`.** All four methods above live in  
system_server (`services.jar` / `framework.jar`) and the DexKit lookups resolve against its  
classloader; LSPosed only installs hooks into scoped processes. Without it the stack half still runs  
but nothing rebuilds the output and audio still comes from the speaker — half the fix is inert.  
Note the keyword is `system` (not `system_server`); LSPosed shows it as "System Framework / android".  
Existing users must tick it manually on upgrade; LSPosed does not auto-apply newly added scopes.  
This is called out in the release notes.  

Scope note: the A2 cycle keys on an AAC→L2HC **identity change**. A pure device drop where the codec
does not change does not trigger it; that case is a separate, acknowledged gap.

## 4. Append to "Verification"

- A2 fix: full reproduction/repair 12-12 12:42 with `createAudioPatch`, `deviceIds` showing the BT  
  device and `state=STARTED 1track`, PCM frames confirmed writing. Acceptance was always the ear +  
  `dumpsys audio` player `deviceIds` — stack/HAL logs alone were not treated as success.
- Rate switching: clean log, two 48↔96 round trips — preference written correctly, `rate_select`  
  adopted, `session_restart` rebuilt the HAL session at the right rate, `reconfig_ok`, no write-back  
  race, no `datapath is not ready`.
- Isolation: on an LDAC earbud three sample-rate changes produced `autosel_check sel=false cur=false`  
  and zero preference writes / reconnects. Native and Java paths are gated on runtime negotiation  
  state (`new_registered_codec`, `CODEC.matches(current)`) — no device whitelist.

## 5. Append to "Known limitations / out of scope"

- Sample-rate preference is **global**, not per-device. An earbud that does not support the stored  
  rate gets an ineffective preference write; it falls back safely but does one needless reconfig.
- The "earbud declares 640 kbps but 640 is still labelled overclock" report is **not fixed here**.  
  Suspected cause: `codec_bitrate_mask()` reads the selected config at `kOta` rather than the peer  
  capability at `kPeerCapability`; needs the affected earbud's capability dump to confirm.

## 6. Add to the test environment / summary — encoder provenance

The bundled `libl2hcV2.so` was compared byte-for-byte with the file pulled from a Huawei P50 Pro  
(BAL-AL00, 4.2.0.203): 216632 bytes, **one byte different**, a version stamp at offset 211697  
(`0x16c2` vs `0x16d7`). The code validates no version field — it `dlopen`s the library and resolves  
`AudioL2hcEnc*` by symbol name — so a user-supplied encoder pulled from their own Huawei device is  
functionally interchangeable. This is relevant to the license question of bundling a proprietary  
binary in a GPL project; the maintainer should decide whether to keep bundling or require users to  
supply the file themselves.  

Footnote: the occasional Bluetooth process restart on first connect is MIUI UMMS low-memory cleanup
(`scene=pressure rsn=low_memory`, keyed on `free` rather than `avail`), SIGTERM with no tombstone — not
a crash in this module.
