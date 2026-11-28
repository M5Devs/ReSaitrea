# ReSaitrea - Architecture & Spec (GPLv3)

## Overview
ReSaitrea is an open-source, cross-platform multi-streaming & screen-recording ecosystem.
Core philosophy: **Encode Once, Distribute Smartly** without killing user bandwidth.

## Tech Stack
- **Core (`core/`)**: C++20, CMake, FFmpeg (`libavformat`, `libavcodec`, `libavutil`), `libsrt`, IXWebSocket (pinned `v13.0.0` via FetchContent, TLS + zlib on; system OpenSSL on desktop, mbedTLS `v3.6.2` via FetchContent for the Android NDK). Exposed via clean C-ABI headers for JNI & plugins.
- **Relay (`relay/`)**: Headless C++20 daemon + `Dockerfile` (deployable on Render Free Tier via WSS, Oracle Free Tier via SRT, or Google Colab/Cloud via `rclone`).
- **Desktop (`obs-plugin/`)**: OBS Studio Output Plugin (C++20 / Qt).
- **Mobile (`android/`)**: Kotlin, Jetpack Compose, Foreground Service (`MediaProjection` + `MediaCodec`), OpenGL ES overlays, connected to `core/` via JNI.

## Reference Repositories
- OBS Plugin structure: https://github.com/obsproject/obs-plugintemplate
- OBS Multi-output pattern: https://github.com/sorayuki/obs-multi-rtmp
- SRT Transport: https://github.com/Haivision/srt
- Android MediaProjection / OpenGL reference: https://github.com/pedroSG94/RootEncoder

## Core Components (`core/`)
1. **PacketHub**: Thread-safe, reference-counted (`std::shared_ptr<const EncodedPacket>`) fan-out queue. Accepts encoded video/audio packets once and dispatches them to N sinks (local MP4/MKV muxer + network outputs) with zero redundant encoding.
2. **AdaptiveScheduler**: Monitors per-sink send queue depth/latency. If upload bandwidth degrades, prioritizes the primary sink and drops non-reference B-frames on secondary sinks without corrupting keyframes.
3. **Transports**:
   - Standard RTMP/RTMPS & SRT outputs.
   - **WebSocket Tunnel (`WSS`)**: Encapsulates binary media packets over HTTPS/WSS so users can stream once to a free Render/cloud relay without needing open RTMP ports.
   - **Rclone Cloud Bridge**: Spawns/controls `rclone` (`serve http` / `rc` API) to either stream pre-recorded cloud media or upload/pull live HLS/TS chunks.

## Milestones (Execute One at a Time)

### Milestone 1: `core/` Foundation & Unit Tests - DONE
- CMake C++20 project `libresaitrea`, GoogleTest `v1.17.0` via FetchContent.
- `EncodedPacket` (PTS/DTS, stream index, keyframe/B-frame flags, refcounted
  payload), `PacketHub` (zero-copy fan-out to `IPacketSink`), `AdaptiveScheduler`
  (primary priority + B-frame shedding under backpressure), C ABI in
  `core/include/resaitrea/c_api.h`.
- 48 tests covering zero-copy pointer identity and backpressure shedding.

### Milestone 2: Transports & Headless Relay (`relay/`) - DONE

#### RSWire, the tunnel wire protocol (`core/include/resaitrea/wire.h`)

One fixed 36-byte little-endian header per message, then `payload_size` bytes:

| offset | size | field | notes |
|-------:|-----:|-------|-------|
| 0 | 4 | magic | `'RSW1'` (`0x31575352`) |
| 4 | 1 | version | `1` |
| 5 | 1 | type | `1` packet, `2` stream start, `3` stream end, `4` keep-alive |
| 6 | 1 | media kind | `0` video, `1` audio, `2` data |
| 7 | 1 | reserved | must be `0` |
| 8 | 2 | flags | bit0 keyframe, bit1 B-frame |
| 10 | 2 | reserved | must be `0` |
| 12 | 4 | stream index | int32 |
| 16 | 8 | pts | int64, in the sender's time base |
| 24 | 8 | dts | int64 |
| 32 | 4 | payload size | uint32, `<= Limits::max_payload` (8 MiB default) |

Control messages are header-only. `FrameReader` decodes incrementally from any
chunking (half a header, several frames per message) and latches into a failed
state on corruption so a transport can drop the peer instead of desynchronising.
The same framing is used over WebSocket and SRT, so one decoder serves every
transport.

#### Transport classes (`core/include/resaitrea/`)

| type | direction | notes |
|------|-----------|-------|
| `QueuedSink` | - | bounded queue + worker thread; `on_packet` never blocks, `queue_depth()` is the backpressure signal |
| `WebSocketSink` | client | `ws://` / `wss://`, optional `?token=`, auto-reconnect, one RSWire frame per binary message |
| `WebSocketSource` | server | accepts the tunnel on `path`, verifies the token, answers plain HTTP (`/healthz`) on the same port |
| `FFmpegMuxSink` | output | any libavformat target: RTMP/RTMPS, MP4/MKV/TS files, option passthrough |
| `SrtSink` / `SrtSource` | both | SRT caller / listener carrying the same RSWire frames |

Sinks never see a copy of the payload: `PacketHub` hands the same
`shared_ptr<const EncodedPacket>` to every sink, and each transport serialises it
on its own worker thread.

#### Relay daemon (`relay/`)

```
resaitrea-relay --listen-ws 0.0.0.0:8080 --token <secret> \
                --out rtmp://primary/KEY --out srt://backup:9000 --out /rec/session.ts
```

* Ingest: WebSocket tunnel (always) and optional SRT listener (`--listen-srt`).
* Fan-out: repeatable `--out`; the first (or `--primary N`) output is the
  primary that never sheds frames, the rest are secondary and drop B-frames when
  their queue crosses `--high-watermark`, escalating to all non-key frames at
  `--critical-watermark`.
* Configuration precedence: defaults < `--config file.json` < environment < flags.
  Environment: `PORT`, `RELAY_TOKEN`, `RELAY_WS_PATH`, `RELAY_SRT_LISTEN`,
  `RELAY_WS_CERT`, `RELAY_WS_KEY`, `RELAY_OUTPUTS`, `RELAY_PRIMARY`,
  `RELAY_HIGH_WATERMARK`, `RELAY_CRITICAL_WATERMARK`, `RELAY_LOW_WATERMARK`,
  `RELAY_STATS_INTERVAL`, `RELAY_RCLONE_BINARY`, `RELAY_RCLONE_REMOTE`,
  `RELAY_RCLONE_PATH`, `RELAY_RCLONE_INGEST`, `RELAY_RCLONE_LOOP`,
  `RELAY_RCLONE_INTERVAL`.
* `GET /healthz` on the ingest port returns JSON (uptime, published/forwarded/
  dropped counts, per-output queue depth) so PaaS health checks and dashboards
  work without a second port.
* TLS: `--ws-cert`/`--ws-key` (or `RELAY_WS_CERT`/`RELAY_WS_KEY`) serve the
  tunnel directly over `wss://`; without them a TLS terminator (Render, nginx)
  is expected in front.
* Deployment: `relay/Dockerfile` (multi-stage, non-root) and `relay/render.yaml`
  (Render free tier, `healthCheckPath: /healthz`). Render terminates TLS, so
  publishers connect to `wss://<service>.onrender.com/stream?token=...`.

#### Build & test

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Options: `RESAITREA_WITH_WEBSOCKET`, `RESAITREA_WITH_FFMPEG`, `RESAITREA_WITH_SRT`
(auto-detected via pkg-config, each degrades to a warning), `RESAITREA_BUILD_RELAY`.
Tests cover RSWire chunking/corruption, the WebSocket loopback (sink → hub →
source → hub → sink), `wss://` with the self-signed fixture pair in
`core/tests/data/tls`, the health endpoint, token rejection, malformed-frame
handling, FFmpeg record/read-back, SRT loopback, the rclone bridge, redaction
and relay config precedence (109 cases).

> **Debian/Ubuntu note:** FFmpeg links `libsrt-gnutls`, so the project must use
> `libsrt-gnutls-dev` too. Mixing the OpenSSL and GnuTLS SRT flavours loads two
> copies of libsrt and crashes in its static destructors at exit.

### Milestone 3: Desktop & Mobile - DONE

#### Milestone 3B: OBS plugin (`obs-plugin/`) - DONE

- `obs_output_info` module `resaitrea_fanout` (flags `AV | ENCODED`) + a Qt6
  Dock. Two modes over the same pipeline: **stream once** through
  `WebSocketSink` to the relay (primary, never sheds), or **direct fan-out** to
  several `FFmpegMuxSink` / `SrtSink` destinations (secondaries).
- `rs_output.cpp` maps `encoder_packet` → `EncodedPacket` (timebase 1/1000,
  `pts < dts` → B-frame, track → stream index), inherits the encoder's codec
  name and extradata, and pushes into `rs::Pipeline` (PacketHub +
  AdaptiveScheduler). The dock edits a JSON preset that the output falls back to
  when its own settings are empty.
- Layering: `rs_config` / `rs_packet_map` / `rs_pipeline` / `rs_registry` include
  neither OBS nor Qt, so 38 unit tests run headless; `rs_output` is the only
  libobs glue and is exercised by 7 live tests against real `obs_startup`,
  real `obs_data` and a real FFmpeg muxer, plus a `dlopen` of the built module.
- The dock is created in `obs_module_post_load` and only when the frontend's
  main window exists, so the plugin still loads under `--headless`/CI.
- Build: `RESAITREA_BUILD_OBS_PLUGIN` (auto-skips without libobs or Qt6).
  Tests: `resaitrea_obs_tests`, `resaitrea_obs_live`, `resaitrea_obs_module_load`
  (the live ones run under `xvfb-run` and skip without a display).

#### Milestone 3A: Android app (`android/`) - DONE

- Kotlin + Jetpack Compose (`Material 3`) foreground service Android app,
  namespace `com.m5dev.resaitrea`, minSdk 26 / targetSdk 34.
- Capture: `MediaProjection` → `VirtualDisplay` → H.264 surface encoder
  (`MediaCodec`), `MediaMuxer` into `DCIM/ReSaitrea` via `MediaStore`. Audio is
  mic + `AudioPlaybackCapture` (API 29+), mixed as PCM and encoded once to
  AAC-LC, so the MP4 has a single audio track.
- Pause suspends the encoders and re-bases every timestamp through
  `PresentationClock`, so a paused take has no dead gap; resume forces an IDR.
- Floating controls: a hand-drawn draggable pill (pause / stop / brush /
  facecam) in a `TYPE_APPLICATION_OVERLAY` window, a full-screen brush overlay
  and a CameraX facecam bubble. They are ordinary windows, so SurfaceFlinger
  composites them into the `VirtualDisplay` - no EGL pass is needed.
- Live mode: `rs_jni.cpp` publishes each encoded frame into the core's
  `PacketHub` with `rs_packet_create_borrowed()`, i.e. zero copy from the codec
  buffer, and releases the buffer from `rs_payload_release_fn` when the last
  sink is done. One `WebSocketSink` (primary) tunnels to the relay; audio
  frames are copied because the codec recycles them immediately.
- JNI surface is ten `Java_com_m5dev_resaitrea_live_HubNative_*` functions over
  `core/include/resaitrea/c_api.h` (`rs_hub_add_websocket_sink`,
  `rs_hub_get_ws_stats`, `rs_packet_create_borrowed`, ...). No core header is
  exposed to Kotlin.
- Pairing: QR code (ZXing core) carrying `resaitrea://pair?url=…&token=…`, JSON
  or a bare relay URL; `core/Pairing.kt` normalises all three.
- Also ships: Quick Settings tile, notification actions, quick trim
  (`MediaExtractor` + `MediaMuxer`, no re-encode), pause-aware stats and
  drop/queue counters from the tunnel.
- Build: `android/CMakeLists.txt` adds the repository root as a subdirectory
  with `RESAITREA_ENABLE_FFMPEG=OFF` / `RESAITREA_ENABLE_SRT=OFF`; the core
  cross-compiles for `arm64-v8a` and `x86_64`. `assembleDebug`,
  `assembleRelease` (R8) and `lintDebug` are clean, and 88 JVM unit tests cover
  the pure-Kotlin layer.

#### Remaining

- Optional effects baked into the encoded stream (EGL compositor for blur /
  watermark) and a software-encoder fallback for devices without a hardware
  H.264 encoder.

### Milestone 4: Cloud Bridge, TLS & Crash Reporting - DONE

#### Package identity

- Namespace, `applicationId`, Kotlin source trees, proguard rules, the Quick
  Settings tile component and every JNI symbol use `com.m5dev.resaitrea`
  (`Java_com_m5dev_resaitrea_live_HubNative_*`). Nothing may reintroduce
  `dev.resaitrea.app`: the JNI lookup is by exact symbol name, so a stale
  package would break live streaming silently.

#### `wss://` on Android (`core/cmake/MbedTLS.cmake`)

- IXWebSocket needs a TLS backend, and the NDK ships neither OpenSSL nor a
  package-config file for it. mbedTLS v3.6.2 is fetched with `FetchContent`
  (static, `ENABLE_TESTING`/`ENABLE_PROGRAMS` off, `framework` submodule only)
  so it cross-compiles for every ABI with no prebuilt tree.
- `MbedTLS.cmake` must run **before** `IXWebSocket.cmake`: IXWebSocket reads
  `USE_MBED_TLS`, `MBEDTLS_FOUND`, `MBEDTLS_INCLUDE_DIRS` and
  `MBEDTLS_LIBRARIES` from the cache instead of calling `find_package`.
- Desktop builds keep using the system OpenSSL (faster, distro-maintained);
  `websocket_tls_supported()` reports which backend was compiled in, and a
  non-TLS build rejects `wss://` at attach time with an actionable error.
- `WebSocketSink`/`WebSocketSource` accept `tls_ca_file`,
  `tls_client_cert_file`, `tls_client_key_file` and an explicit
  `tls_insecure_skip_verify` opt-in; the same knobs are in
  `rs_ws_sink_config` for Kotlin and the relay (`--ws-cert` / `--ws-key`).

#### rclone cloud bridge (`core/include/resaitrea/rclone_bridge.h`)

- `RcloneBridge` starts `rclone serve http <remote>[:path]` on an ephemeral
  loopback port with `--rc`/`--rc-no-auth`, waits for `/rc/noop`, and exposes
  `base_url()`, `stats()` and `last_error()`. `stop()` terminates the child and
  reaps it, so the relay leaves no orphan.
- `RcloneMediaIngest` drives the demuxer: it lists the remote over the rclone
  HTTP endpoint (`lsjson`), opens a media file through `avformat`'s `http`
  protocol, and publishes its packets into the same `PacketHub` as the live
  tunnel - i.e. pre-recorded cloud media is fanned out exactly like a live
  stream (`--rclone-ingest`, `--rclone-loop`, `--rclone-interval`).
- Enabled by `RESAITREA_ENABLE_RCLONE` (default ON on desktop, OFF for
  Android/Kotlin, which cannot fork). The relay hard-fails at configure time
  when the bridge is off, because its flags and `/healthz` block are part of
  the daemon.
- `GET /healthz` gains a `rclone` block: `running`, `base_url`, request/byte/
  failure counters, redacted `last_error` and per-file ingest passes.

#### Crash reporting and redaction

- `core/src/redact.cpp` (`redact_secrets`, `redact_file`, `Redactor` on the
  JVM side) removes `?token=`, `Authorization:` headers, RTMP/SRT URLs with
  embedded credentials and `rclone` `--rc-*`/pass values from any text.
- Core paths redact at the source: `rs_pipeline.cpp` stores a redacted
  `last_error`, the relay redacts `last_error`/`base_url` in `/healthz`, so a
  crash dump or a dashboard never carries a stream key.
- Android: `crash/CrashHandler.kt` installs an `UncaughtExceptionHandler` from
  `ReSaitreaApp.onCreate()`, writes a redacted report (version, build type,
  device, thread, top/bottom stack frames) through `core/CrashReport.kt` and
  `CrashReportStore`, and offers "Copy report" in `ui/CrashReportSheet.kt` on
  the next launch. Nothing is uploaded automatically.
- Tests: `test_redact.cpp` (core), `RedactorTest.kt` + `CrashReportStoreTest.kt`
  (JVM, 13 cases).

### Milestone 5: Recording Correctness, Onboarding & Video Repair - DONE

#### Why an MP4 comes out unplayable

`MediaMuxer` writes the `moov` atom in `stop()`. Everything that skips or breaks
that call leaves `ftyp` + `mdat` and nothing a player can open. The Android
recorder had four ways to get there, all fixed:

- **Timestamps that go backwards.** Pause/resume re-bases the timeline through
  `PresentationClock`; frames already queued by the encoder arrive with the new
  shift and can be *lower* than the last written one. `MediaMuxer` throws
  `timestampUs X < lastTimestampUs Y` and the exception was swallowed, so
  `stop()` never ran. `Mp4Recorder` (`core/muxer/`) now clamps every sample to
  strictly increasing timestamps per track and counts the clamps.
- **Tracks added after `start()`.** `MediaMuxer` silently drops a track added
  after `start()`. The old code recreated the whole muxer when the audio format
  arrived first, leaking the first muxer and losing a track. `Mp4Recorder` adds
  tracks only while stopped, starts exactly once, and starts only after every
  expected track reported `INFO_OUTPUT_FORMAT_CHANGED` with usable codec config
  (SPS/PPS for video, AudioSpecificConfig for AAC). A late track is rejected
  with an error instead of being dropped.
- **No end-of-stream drain.** `signalEndOfInputStream()` (video) and an
  `BUFFER_FLAG_END_OF_STREAM` input buffer (audio) are now queued and drained
  before `codec.stop()`, so the tail of every take - and the final keyframe -
  reaches the muxer.
- **Closing the destination too early.** Recording goes straight into a pending
  `MediaStore` row through a `ParcelFileDescriptor`
  (`capture/RecordingTarget.kt`). The descriptor is closed and `IS_PENDING` is
  cleared to `0` only *after* `muxer.stop()` and `muxer.release()`; a failure
  leaves the row pending instead of publishing a truncated file.

Recovery data outlives the process: `RecordingJournalStore` writes one journal
entry per take (target URI or working file), removed only when the take
finalises. `service/RecordingRecovery.kt` runs on the next service creation and
hands every leftover to the repair tool.

#### Repair tool (`core/repair/Mp4Repair.kt`, `capture/Mp4Repairer.kt`)

Two strategies, cheapest first:

1. `MediaExtractor` can still read the container (tables survived, the tail is
   damaged): every sample it reports is copied with its original timing and
   both tracks.
2. The container is unusable (no `moov` at all): a pure-Kotlin scanner walks the
   `mdat`, re-groups `[length][NAL]` units (AVCC) or `00 00 01` units
   (Annex-B, re-framed to AVCC) into access units, recovers SPS/PPS from the
   bitstream, parses the SPS for the real width/height, and synthesises evenly
   spaced timestamps at the encoder's frame rate. Audio is not recoverable
   without a sample table; the UI says so.

The box walker handles `size == 0` (to end of file) and `size == 1`
(largesize), and the scanner stops at the first truncation instead of inventing
frames. JVM tests build the exact shape a crash leaves (`ftyp` + `mdat`, no
`moov`, optional truncated tail, AVCC and Annex-B) and assert sample counts,
codec config, timing and keyframe flags.

#### Permissions and onboarding

`core/RecorderRequirements.kt` is a pure decision table (sdk, grants, configured
features) so the ordering is testable:

| Requirement | Blocking | Asked how |
| --- | --- | --- |
| `MIC` | yes | `RECORD_AUDIO` runtime request |
| `NOTIFICATIONS` (API 33+) | yes | `POST_NOTIFICATIONS` runtime request |
| `CAMERA` (facecam on) | yes | `CAMERA` runtime request |
| `OVERLAY` (pill / brush / facecam / countdown) | no | `ACTION_MANAGE_OVERLAY_PERMISSION` |

`ui/PermissionSheet.kt` shows one row per missing requirement with a button that
runs the matching request; the overlay row is optional and the sheet offers
"Record anyway". The service re-checks at capture time and reports what it could
not show (`RecorderStatus.warning`), so a refused overlay window is visible in
the app, not just in logcat.

#### Countdown

The 3-2-1 now runs **inside the service** (`overlay/CountdownWindow.kt` when
overlay access exists, the same numbers mirrored to the in-app
`CountdownOverlay` otherwise) and capture begins only after the last tick, so
the countdown itself is never recorded. This also fixes the tile path, which has
no activity in front.

#### Notification and foreground service

The recording channel is created by `ReSaitreaApp.ensureChannel()`, called from
the service too (a tile start may beat the activity), and the service checks
`areNotificationsEnabled()` / channel importance so a hidden notification
becomes a warning. The foreground type mask is requested explicitly
(`mediaProjection`, plus `microphone` and `camera` when the permissions are
actually granted), which is required on Android 14.
