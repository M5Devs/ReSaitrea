# ReSaitrea for Android

Screen recorder with a live tunnel. One encode, two destinations: the MP4 on the
device and, optionally, the relay - which fans the same packets out to the rest
of the network.

This is Milestone 3A of [`ARCHITECTURE.md`](../ARCHITECTURE.md): the app, the
JNI bridge into `libresaitrea`, and the relay pairing flow.

## What it does

| Feature | How |
| --- | --- |
| Screen capture | `MediaProjection` -> `VirtualDisplay` -> H.264 surface encoder |
| Audio | Mic (`AudioRecord`) + internal audio (`AudioPlaybackCapture`, Android 10+), mixed as PCM and encoded once to AAC-LC |
| Recording | `MediaMuxer` into `DCIM/ReSaitrea`, published through `MediaStore` |
| Pause | Encoders suspended, timestamps re-based by `PresentationClock`, so the clip has no dead gap |
| Floating controls | Draggable pill drawn by hand: pause, stop, screen brush, facecam toggle |
| Screen brush | Full-screen overlay window whose strokes are captured by `MediaProjection` |
| Facecam | CameraX preview in a `TYPE_APPLICATION_OVERLAY` bubble, recorded in place |
| Live mode | Encoded frames published into the core's `PacketHub`; one `WebSocketSink` to the relay |
| Relay pairing | QR code (ZXing) -> `resaitrea://pair?url=...&token=...`, JSON or bare URL |
| Quick trim | `MediaExtractor` + `MediaMuxer`, sample copy without re-encode |

## Data path

```
SurfaceFlinger --(VirtualDisplay)--> encoder input Surface
                                         |
                                  MediaCodec (H.264)
                                         |
                 +-----------------------+-----------------------+
                 |                                               |
        MediaMuxer.writeSampleData                  rs_hub_publish(borrowed)
                 |                                               |
        DCIM/ReSaitrea/*.mp4                        PacketHub -> WebSocketSink -> relay
```

The tunnel path is **zero copy**: `rs_packet_create_borrowed()` points the
`EncodedPacket` straight at the codec's output buffer, and the codec buffer is
released only when the last reference to the packet dies
(`rs_payload_release_fn` -> `CodecBufferReleaser.release()`). Audio frames are
copied instead, because `MediaCodec` recycles small audio buffers immediately.

## Layering

- `core/` (shared with the desktop app and the OBS plugin) owns the packet type,
  the hub, the scheduler and the wire protocol. It is built here with
  `RESAITREA_ENABLE_FFMPEG=OFF` and `RESAITREA_ENABLE_SRT=OFF`; the app records
  with `MediaMuxer` and tunnels with the core's `WebSocketSink`.
- `app/src/main/cpp/rs_jni.cpp` is the only native file. It exposes ten
  `Java_dev_resaitrea_app_live_HubNative_*` entry points over
  `core/include/resaitrea/c_api.h`; no core header leaks into Kotlin.
- `app/src/main/java/dev/resaitrea/app/core/` is pure Kotlin with no Android
  imports, so it is unit-tested on the JVM (timestamps, mixing, NAL framing,
  URL and QR parsing, formatting).

## Build

Requirements: JDK 17+, Android SDK 34 with build-tools 34.0.0, NDK 26.1.10909125,
CMake 3.22+. `ANDROID_HOME` must point at the SDK.

```bash
cd android
./gradlew assembleDebug           # APK: app/build/outputs/apk/debug/
./gradlew testDebugUnitTest       # JVM tests, no device needed
./gradlew lintDebug               # Android lint
./gradlew assembleRelease         # R8 + resource shrinking
```

The NDK build fetches IXWebSocket (BSD-3-Clause) through the core's CMake, so
the first build needs network access. `-DRESAITREA_ENABLE_WEBSOCKET=ON` is the
default; `wss://` needs a TLS-enabled IXWebSocket build - this configuration is
`ws://` only and rejects `wss://` at attach time with a clear error.

## Running on a device

1. Install the APK, open the app and grant microphone + notification access.
2. Allow "display over other apps" (`SYSTEM_ALERT_WINDOW`) for the floating pill.
3. Optional: scan the relay's pairing QR in Settings -> Live mode.
4. Tap the record button. Android shows the screen-capture consent dialog, then
   the pill appears; drag it anywhere, tap it to expand.
5. Stop from the pill, the notification or the Quick Settings tile.

The relay side is the same one the desktop app and the OBS plugin use; see
`relay/` and `obs-plugin/`.

## Tests

`app/src/test/java/dev/resaitrea/app/core/` holds 75 JVM tests:

| Test | Covers |
| --- | --- |
| `PresentationClockTest` | pause compensation, drains while suspended, repeated pauses |
| `TrimSpecTest` | trim range validation and clamping |
| `AudioMixTest` | mixing, clipping, padding, gains, RMS, resampling |
| `NalFormattingTest` | Annex-B vs AVCC framing, NAL types, keyframe detection, codec config record |
| `RelayEndpointTest` | URL normalisation, token handling, redaction |
| `PairingTest` | deep link / JSON / bare URL pairing codes |
| `EncoderSettingsTest` | clamping, labels, scaling, suggested bitrates |
| `RecordingNamingTest` | file naming, sanitising, collision suffixes |
| `StatsFormatTest` | human-readable counters and durations |
| `OverlayGeometryTest` / `CountdownStateTest` | overlay placement and the countdown |

Capture, encoding and muxing need a device and are exercised manually; there is
no emulator in CI (no hardware acceleration).

## Known gaps

- **No EGL/OpenGL compositor.** Overlays are ordinary windows, so SurfaceFlinger
  composites them into the `VirtualDisplay` for free; a GL pass would only be
  needed for effects baked into the encoded stream (blur, watermarks), which
  this milestone does not ship.
- **Video only via `Surface`.** There is no Software/`MediaCodec` buffer-input
  path for video, so devices without a hardware H.264 encoder cannot record.
- **`wss://` requires a TLS build** of IXWebSocket, as noted above.
- **Trim re-encodes nothing**, so the cut points snap to the nearest keyframe for
  video; audio samples are cut exactly.

## License

GPL-3.0-or-later, same as the rest of ReSaitrea. Third-party components and their
licenses are listed in [`../NOTICE`](../NOTICE).
