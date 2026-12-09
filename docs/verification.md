# Verification

## Before the device

```sh
scripts/host-tests.sh                   # SSC negotiation, codec state, frames, bitrate, packets, dispatch
./gradlew testDebugUnitTest assembleDebug
```

## Install

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell cmd bluetooth_manager disable && adb shell cmd bluetooth_manager enable
adb shell am force-stop com.samsung.accessory.budsunitemgr
```

## Logs

```sh
adb logcat -s CodecInjector CodecInjectorBuds CodecInjectorSettings
```

| Tag / stage | What it shows |
|---|---|
| `CodecInjector stage=module event=installed` | native hooks installed in the Bluetooth process |
| `stage=module event=symbol_missing` / `hook_failed` | a symbol was not found in this Bluetooth build |
| `event=ssc_encoder_init a=<mtu> b=<48000\|96000>`, `event=dolby_started` | an SSC session started, and its rate |
| `event=aeld_encoder_init a=<mtu> b=<payload capacity>`, `event=aeld_enqueue`, `event=aeld_fault` | an AAC-ELD session started, its first packets, a stopped stream |
| `event=l2hc_vendor_config a=<rate> b=<bitrate>`, `event=l2hc_encoder_init a=<rate> b=<frame samples>` | an L2HC encoder session started, its rate/bitrate and frame size |
| `event=l2hc_bitrate a=<bps>`, `event=l2hc_quality_mode a=<mode>`, `event=l2hc_rate_select a=<rate>` | L2HC active bitrate, selected quality mode and negotiated rate |
| `event=generic_encoder`, `event=codec_bound`, `event=codec_init_begin/end` | the encoder hook and codec object were set up (shared by all plugins) |
| `event=ssc_bitrate a=<bps>` | the encoder bitrate changed (adaptive level or fixed mode) |
| `stage=l2hc_quality`/`stage=l2hc_rate` | quality and 96 kHz preference restored/persisted/applied in Java |
| `event=uhq_preferred`, `event=quality_mode` | the per-connection UHQ preference and the bitrate mode |
| `stage=dolby event=stats` | per 500 frames: `timeouts`, `write_full` and `bad` should be 0; `max_wait_us` stays well below a frame |
| `CodecInjectorBuds stage=buds_settings event=installed / uhq_installed` | DexKit resolved the Buds manager's targets |
| `stage=buds_tap event=attach_sent / yaw` | the head tracking stream and its yaw |
| `CodecInjectorSettings stage=settings_codec / settings_quality` | the Settings hooks and the inserted quality preference |

## Checklist

1. **SSC 48 kHz.** Connect the Buds and play. The Bluetooth device details page shows "SSC", and the
   developer options codec list shows SSC as selected.
2. **Spatial audio and head tracking.** In the Buds manager, turn 360 audio and head tracking on.
   Turn the head about 90° left: the sound stays in front, so it moves to the right ear.
   Turn Bluetooth off and on, reconnect, and check the direction again; this covers both buds' roles.
3. **UHQ.** Turn on "advanced sound quality" in the Buds manager. The stream renegotiates to 96 kHz
   (`ssc_encoder_init b=96000`), with sound, spatial audio and head tracking working.
   Reconnect: it returns at 96 kHz for this device only. Turn it off: back to 48 kHz.
4. **Playback quality.** In developer options, open "SSC playback quality". The entries follow the
   profile (584/291/152 or 192/128/88 kbps). A fixed mode changes `ssc_bitrate` at once, without a
   reconnect. After reconnecting, the mode is adaptive again.
5. **Stability.** Listen for clicks or dropouts in long playback, and check `stage=dolby event=stats`.

## L2HC checklist (FreeClip 2)

The native codec events above all share the `CodecInjector` tag; the Java quality/rate stages are
under `CodecInjector` and `CodecInjectorSettings`. With the earbud connected, the log must show
`event=codec_bound` and `event=l2hc_encoder_init`, and audio must come from the A2DP device, not the
speaker. If the stream falls back to the speaker, the generic `A2DP_GetEncoderInterface` hook did not
take effect.

1. **48 kHz default.** Connect the FreeClip 2 and play. The device details page labels the codec
   "L2HC". The log shows `event=l2hc_vendor_config a=48000 b=640` (bitrate depends on the selected
   mode; 640 kbps is the adaptive starting step after the 960 kbps tier). Packets should be accepted
   steadily — `enqueue_fail` stays at 0 and there is no ABORT/CLOSE.
2. **Playback quality.** In developer options open "Bluetooth audio L2HC codec: playback quality".
   The five entries are adaptive / 960 / 640 / 320 / 192 kbps. Picking a fixed step changes
   `event=l2hc_bitrate` at once with no reconnect. Reconnect: the chosen step is restored from
   device-protected preferences (`stage=l2hc_quality restored=`).
3. **96 kHz.** In developer options set "Bluetooth audio sample rate" to 96 kHz. The stream
   renegotiates: `event=l2hc_rate_select a=96000`, `event=l2hc_vendor_config a=96000 b=<bitrate>`,
   `event=l2hc_encoder_init a=96000 b=960`. Playback continues with sound and spatial audio, no
   ABORT/CLOSE, and no manual reconnect. Set it back to 48 kHz and confirm it returns to
   `a=48000 b=480`.
4. **Adaptive stability.** With mode 0, play for several minutes under normal conditions. The RTP
   stream runs at about 100 frames/s; there should be no periodic dropout (the old ~4 s gap came
   from an RTP clock that ran ~6.8% slow). `enqueue_fail` should stay flat; a step down under
   congestion and a slow step back up after a clean run are expected.
5. **Coexistence.** While L2HC plays, play through the Buds/AirPods on SSC/AAC-ELD to confirm the
   software/hardware split: L2HC stays on the software datapath while LDAC-class codecs remain
   offloaded. Switching codecs must not disturb the other codec's hooks.

## Dolby HAL smoke test

`tools/dolby_hal_smoke` drives the Dolby Spatializer directly, without Bluetooth:

```sh
tools/dolby_hal_smoke/build.sh
adb shell mkdir -p /data/local/tmp/dhal
adb push tools/dolby_hal_smoke/build/dolby_hal_smoke /data/local/tmp/dhal/
adb shell su -c '/data/local/tmp/dhal/dolby_hal_smoke list'
adb shell su -c 'cd /data/local/tmp/dhal && ./dolby_hal_smoke run ccd4cf09-a79d-46c2-9aae-06a1698d6c8f in.wav out.wav rate=96000 yaw=60'
```

The input is a 44-byte-header float32 stereo WAV. The options are `rate=`, `yaw=<deg>`, `sweep`,
`ht=0|1`, `level=`, `in714` and `src=<ch>`.
