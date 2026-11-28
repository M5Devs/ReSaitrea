# ReSaitrea - Architecture & Spec (GPLv3)

## Overview
ReSaitrea is an open-source, cross-platform multi-streaming & screen-recording ecosystem.
Core philosophy: **Encode Once, Distribute Smartly** without killing user bandwidth.

## Tech Stack
- **Core (`core/`)**: C++20, CMake, FFmpeg (`libavformat`, `libavcodec`, `libavutil`), `libsrt`, IXWebSocket (pinned `v13.0.0` via FetchContent, TLS + zlib on). Exposed via clean C-ABI headers for JNI & plugins.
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
  `RELAY_OUTPUTS`, `RELAY_PRIMARY`, `RELAY_HIGH_WATERMARK`,
  `RELAY_CRITICAL_WATERMARK`, `RELAY_LOW_WATERMARK`, `RELAY_STATS_INTERVAL`.
* `GET /healthz` on the ingest port returns JSON (uptime, published/forwarded/
  dropped counts, per-output queue depth) so PaaS health checks and dashboards
  work without a second port.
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
source → hub → sink), the health endpoint, token rejection, malformed-frame
handling, FFmpeg record/read-back, SRT loopback and relay config precedence.

> **Debian/Ubuntu note:** FFmpeg links `libsrt-gnutls`, so the project must use
> `libsrt-gnutls-dev` too. Mixing the OpenSSL and GnuTLS SRT flavours loads two
> copies of libsrt and crashes in its static destructors at exit.

### Milestone 3: Desktop & Mobile (IN PROGRESS)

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
  namespace `dev.resaitrea.app`, minSdk 26 / targetSdk 34.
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
- JNI surface is ten `Java_dev_resaitrea_app_live_HubNative_*` functions over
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
  `assembleRelease` (R8) and `lintDebug` are clean, and 75 JVM unit tests cover
  the pure-Kotlin layer.

#### Remaining

- Optional effects baked into the encoded stream (EGL compositor for blur /
  watermark) and a software-encoder fallback for devices without a hardware
  H.264 encoder.
- `wss://` needs a TLS-enabled IXWebSocket build; the app build is `ws://`.
