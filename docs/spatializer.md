# System Spatializer on software A2DP (`spatializer-zn`) and the sound effect

HyperOS' system Spatializer (Dolby, with multichannel rendering such as Dolby Atmos 7.1.4 from
Apple Music) normally works on Bluetooth only for offloaded codecs, which the Bluetooth chip
encodes. CodecInjector's codecs (SSC, AAC-ELD) are software A2DP: the Bluetooth process encodes
them. `spatializer-zn` is an optional KernelSU/Magisk module that lets the system Spatializer
render to software A2DP as well. Without it, CodecInjector spatializes with its own Dolby stage,
which only receives the stereo mix after Android has downmixed multichannel tracks.

## Requirements and install

- KernelSU or Magisk, with [Zygisk Next](https://github.com/Dr-TSNG/ZygiskNext): the module is a
  Zygisk Next native module injected only into `/vendor/bin/hw/audiohalservice.qti`.
- Build `spatializer-zn/build.sh`, install `spatializer-zn/build/codecinjector-spatializer.zip`
  as a module, and reboot.
- To stop it: disable or remove the module and reboot, or, for a quick test, disable it and
  restart the audio HAL (`kill $(pidof audiohalservice.qti)`; init restarts it).

## Why the system Spatializer cannot reach software A2DP

The audio policy only uses the Spatializer on a device that an output with
`AUDIO_OUTPUT_FLAG_SPATIALIZER` can be routed to. On HyperOS 4 the audio HAL describes its
topology itself (`Config source: AIDL HAL`):

- The `primary` module has the `spatial_out` mix port, routed to `bt_a2dp_out`, the offloaded
  A2DP device.
- Software A2DP is the separate `bluetooth` module (`android.hardware.bluetooth.audio_sw.so`, on
  AOSP's default HAL implementation), with only `a2dp output`.

So for the earbuds the policy reports `can spatialize media 5.1: false on bt_a2dp` and keeps the
Spatializer off; multichannel tracks go to the stereo mixer and are downmixed there.

## What the module changes

All targets are resolved by symbol at runtime. If one is missing, that part is skipped and the HAL
stays as it is. The module hooks the service's `dlopen` and forwards each call with the caller's
address (`__loader_dlopen`), so the vendor libraries load in their own linker namespace.

1. **Spatializer output.** The `bluetooth` module's topology is built in code by
   `internal::getConfiguration(Module::Type)`. The module library imports it, so that import is
   PLT-hooked when the library loads:
   - `a2dp output` is copied as `a2dp spatial output`, with the SPATIALIZER flag;
   - the copy is added to the routes to the A2DP device ports.

   The policy then reports `can spatialize: true` for the earbuds.
2. **One Bluetooth proxy per stream.** `ModuleBluetooth` caches one `BluetoothAudioPortAidl` proxy
   per device and moves it into the first stream it creates (`fetchAndCheckProxy`), so the second
   output would get none and stay silent.
   - Each further stream gets its own proxy (`findOrCreateProxy`). If the HAL has not recorded the
     stream's connection yet, the proxy is created for the connected A2DP device.
   - A proxy registered after the Bluetooth session started never gets the session's ready event.
     It is set to STANDBY, so its stream can start.
3. **Two outputs, one Bluetooth stream.** Spatialized media and everything else (notifications,
   system sounds) now reach the same Bluetooth session through two outputs, and both are active
   for a while whenever the Spatializer or a sound effect is switched.
   - **`writeData`:** while two proxies write, the first one writes to the session. The other's
     PCM is mixed into its blocks with saturation, and its writes wait until the primary has taken
     them, so the two cannot drift apart.
   - **Handover:** when the former secondary becomes the only writer, it first writes out what it
     still had queued.
   - **`suspend` / `stop`:** while the other proxy is started and writing, these only change the
     calling proxy's state.
   - **`start`:** while the stream is already running, a proxy joins it without a new request.
4. **Head tracking.** The system Spatializer (`miSpatializer`) gets no head pose, because there is
   no head tracker sensor. CodecInjector's Bluetooth process sends the earbuds' pose to its own
   Dolby Spatializer instance in the same HAL process.
   - The module forwards the head tracking mode, connection mode and pose data to every live
     `miSpatializer` instance.
   - It replays the mode to instances created later.
   - It keeps head tracking on when audioserver sets it to DISABLED.

## CodecInjector side

- **No double rendering.** The Bluetooth process follows the system Spatializer through Android's
  `Spatializer` API. While the Spatializer is enabled and available on the current route,
  CodecInjector's Dolby stage passes audio through untouched. It keeps sending the head pose, which
  the module forwards. When the Spatializer goes off, the stage takes over again.
- **Sound effect follows the earbuds' switch.** With the `System Framework` scope (`system` in
  `scope.list`), the earbuds' spatial audio switch (360 audio) drives HyperOS' sound effect for
  the Bluetooth route (`SystemEffectLink`, through `AudioEffectCenter`):
  - On selects Dolby, which enables the system Spatializer.
  - Off selects `none`, HyperOS' original sound, which disables it. Switching Dolby off would not
    do: HyperOS then falls back to MiSound (which keeps the Spatializer on), and
    `setEffectActive("misound", false)` means Dolby, the two being each other's opposite.
  - It acts only while Bluetooth A2DP is the media route.
  - Every entry point in system server catches all errors, so a failure there only logs.

## Galaxy Buds own the sound effect (as on One UI)

On One UI, Settings' sound quality entry says the Galaxy Buds' sound effects are in use while they
are connected, and opens the Galaxy Buds app. While SSC is the active A2DP codec, the module does
the same on HyperOS, so the 360 audio switch is the one control:

- **Settings** (`SoundEffectEntry`). The Sound page's entries that open MiSound
  (`headset_settings`, and `headset_settings_sound` where the layout shows it) get the summary
  "正在使用 Galaxy Buds 音效". A tap opens the Buds manager's Sound quality and effects page
  (`SoundEffectActivity`, with the 360 audio switch):
  1. That page needs a `signature|privileged` permission HyperOS Settings does not hold. So
     Settings asks the managers by ordered broadcast (`BUDS_EFFECT_PAGE`), and the one holding the
     earbuds' session answers with a PendingIntent for its own page.
  2. Settings sends it from the foreground. HyperOS (`ActivityStarterImpl.isAllowedStartActivity`)
     still blocks a start by a background app's PendingIntent unless that app holds the "display
     pop-up windows while running in the background" permission. In system server, after that
     check denies, exactly this start is allowed: a Buds manager's `SoundEffectActivity` with a
     system-uid real caller.
  3. With no answer (no manager running) the entry opens MiSound as before.
- **Security app** (`SecurityEffectGuard`, scope `com.miui.securitycenter`). The video toolbox
  floating window enables its Dolby, surround and immersive sound buttons from
  `AudioEffectCenter.isEffectAvailable`. In that app's processes it reports every effect
  unavailable while SSC is active, which greys the buttons out, and `setEffectActive` calls are
  ignored. Both are HyperOS framework methods, not the app's obfuscated code.
- The SSC state (`SscActive`: the active A2DP device's codec) is cached and refreshed on Bluetooth
  device, codec and connection changes.

## Logs

```sh
adb logcat -s CodecInjectorZn CodecInjector
```

| Line | Meaning |
|---|---|
| `CodecInjectorZn event=spatial_port_added id=… routes=3` | the spatializer output was added |
| `event=module_hooked`, `proxy_hook`, `mix_hooks …`, `mispatializer_hooked`, `dolby_spatializer_hooked` | each part installed (0 = success) |
| `event=stream_proxy mix=… proxy=1`, `proxy_for_stream`, `proxy_standby` | the streams got started proxies |
| `event=mixing`, `port_joined`, `port_suspend_kept_stream`, `handover_flush` | two outputs shared the stream |
| `event=head_tracking_forwarded tag=5/6/7 targets=N` | head tracking reached N system Spatializer instances |
| `CodecInjector stage=spatial event=system_spatializer active=…` | CodecInjector handed rendering to (or took it back from) the system Spatializer |
| `CodecInjector stage=effect_link event=applied/unchanged/skipped` | the earbuds' switch changed the sound effect (`before=… after=…`), or did not need to |
| `CodecInjectorSettings stage=effect_entry event=bound/state/opened`, `start_allowed` | the Settings entry was taken over, followed SSC, and opened the Buds page |
| `CodecInjectorSecurity stage=effect_guard event=state/blocked` | the Security app's sound effect buttons follow SSC; a switch was ignored |

## Verified

Verified on a Xiaomi 17 Pro Max (HyperOS 4) with Galaxy Buds4 Pro over SSC:
- Apple Music's Dolby Atmos (7.1.4) is rendered by the system Spatializer (`isSpatialized=true`),
  with head tracking.
- HyperOS' Dolby and MiSound effects apply.
- Notifications mix into the music.
- Switching sound effects does not interrupt the stream.
