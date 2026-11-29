# System Spatializer on software A2DP (`spatializer-zn`)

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
  the Bluetooth route.
  - On selects Dolby, which enables the system Spatializer.
  - Off switches Dolby off, and HyperOS falls back as when Dolby is switched off by hand.
  - It acts only while Bluetooth A2DP is the media route.
  - Every entry point in system server catches all errors, so a failure there only logs.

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
| `CodecInjector stage=effect_link event=applied/unchanged/skipped` | the earbuds' switch changed the sound effect (or did not need to) |

## Verified

Verified on a Xiaomi 17 Pro Max (HyperOS 4) with Galaxy Buds4 Pro over SSC:
- Apple Music's Dolby Atmos (7.1.4) is rendered by the system Spatializer (`isSpatialized=true`),
  with head tracking.
- HyperOS' Dolby and MiSound effects apply.
- Notifications mix into the music.
- Switching sound effects does not interrupt the stream.
