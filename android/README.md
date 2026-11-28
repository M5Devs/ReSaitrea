# ReSaitrea for Android

Screen recorder with a live tunnel. One encode, two destinations: the MP4 on the
device and, optionally, the relay - which fans the same packets out to the rest
of the network.

This is Milestones 3A and 4 of [`ARCHITECTURE.md`](../ARCHITECTURE.md): the app,
the JNI bridge into `libresaitrea`, the relay pairing flow, `wss://` on the NDK,
and local crash reporting.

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
| `wss://` | mbedTLS is fetched by the core's CMake and linked into IXWebSocket for every ABI |
| Crash reports | Redacted report written on an uncaught exception, offered on the next launch |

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

The MP4 path is ordered so the file is always finalised: the muxer is created
once, starts only after every expected track reported a format with codec
config, every sample is clamped to a strictly increasing timestamp, and the
destination (a pending `MediaStore` row + `ParcelFileDescriptor` on Android 10+)
is closed and un-pended only after `muxer.stop()` and `muxer.release()`. See
`core/muxer/Mp4Recorder.kt`.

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
  `Java_com_m5dev_resaitrea_live_HubNative_*` entry points over
  `core/include/resaitrea/c_api.h`; no core header leaks into Kotlin.
- `app/src/main/java/com/m5dev/resaitrea/core/` is pure Kotlin with no Android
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

The NDK build fetches IXWebSocket (BSD-3-Clause) and mbedTLS (Apache-2.0)
through the core's CMake, so the first build needs network access.
`core/cmake/MbedTLS.cmake` runs before `IXWebSocket.cmake` and points
IXWebSocket at the mbedTLS tree, so the APK speaks `wss://` on `arm64-v8a` and
`x86_64` with no prebuilt TLS library. `websocket_tls_supported()` reports the
backend; a build configured without TLS still rejects `wss://` at attach time
with an actionable error rather than failing silently.

Settings -> Live mode takes the relay URL (`ws://` or `wss://`) and the shared
token; `https://` is normalised to `wss://`. `wss://` verifies the relay against
the CA bundle mbedTLS was built with (system CAs), and Settings warns before you
attach to a `wss://` relay on a build without TLS. The C ABI also exposes
`tls_ca_file`, `tls_client_cert_file`, `tls_client_key_file` and an explicit
`tls_insecure_skip_verify` opt-in for embedders that terminate TLS themselves.

## Running on a device

1. Install the APK and open the app. The home screen shows what is still
   missing; tapping record opens the setup sheet with one button per
   requirement (microphone, notifications on Android 13+, camera when the
   facecam is on, and "display over other apps" for the floating controls).
2. Optional: scan the relay's pairing QR in Settings -> Live mode.
3. Tap the record button. Android shows the screen-capture consent dialog, then
   a 3-2-1 countdown (an overlay window when overlay access exists, otherwise
   in the app), then capture starts - the countdown is not part of the take.
4. The pill appears; drag it anywhere, tap it to expand. Stop from the pill, the
   notification or the Quick Settings tile.
5. If a take was interrupted (process killed, crash), the next launch repairs it
   automatically; anything left over is listed under Recordings -> Repair.

The relay side is the same one the desktop app and the OBS plugin use; see
`relay/` and `obs-plugin/`.

## Tests

`app/src/test/java/com/m5dev/resaitrea/core/` holds 88 JVM tests:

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
| `RedactorTest` | token/header/URL redaction, including nested and malformed input |
| `CrashReportStoreTest` | report parsing, retention, version field, deep stacks |
| `Mp4RecorderTest` | muxer ordering (no track after start, start only when every track is known, stop before release), PTS clamping, codec-config rejection, error reporting |
| `Mp4RepairTest` | box walking, AVCC/Annex-B access units, SPS parsing, headerless and truncated files, mdat size 0 |
| `RecorderRequirementsTest` | onboarding order, blocking vs optional permissions, Android 13 gating |
| `RecordingJournalTest` | journal escaping, malformed lines, staleness |

`MediaMuxer` is not available on the JVM, so `Mp4Recorder` is driven through a
`MuxerBackend` fake that records the exact call order; the ordering rules it
asserts are the ones `MediaMuxer` enforces. Capture, encoding, `MediaStore` and
the overlay windows need a device and are exercised manually; there is no
emulator in CI (no hardware acceleration).

## Known gaps

- **No EGL/OpenGL compositor.** Overlays are ordinary windows, so SurfaceFlinger
  composites them into the `VirtualDisplay` for free; a GL pass would only be
  needed for effects baked into the encoded stream (blur, watermarks), which
  this milestone does not ship.
- **Video only via `Surface`.** There is no Software/`MediaCodec` buffer-input
  path for video, so devices without a hardware H.264 encoder cannot record.
- **Crash reports stay on the device.** `CrashHandler` writes a redacted report
  into `filesDir/crash` and offers "Copy report"; nothing is uploaded, so
  triaging still needs the user to paste it somewhere.
- **Trim re-encodes nothing**, so the cut points snap to the nearest keyframe for
  video; audio samples are cut exactly.
- **Repair assumes the frame rate.** A rebuilt take (no `moov`) gets evenly
  spaced timestamps at the encoder's configured fps and loses its audio, because
  neither is stored outside the sample table. Renaming/re-timing them would need
  a full re-encode.

## License

GPL-3.0-or-later, same as the rest of ReSaitrea. Third-party components and their
licenses are listed in [`../NOTICE`](../NOTICE).
