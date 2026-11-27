# ReSaitrea - Architecture & Spec (GPLv3)

## Overview
ReSaitrea is an open-source, cross-platform multi-streaming & screen-recording ecosystem.
Core philosophy: **Encode Once, Distribute Smartly** without killing user bandwidth.

## Tech Stack
- **Core (`core/`)**: C++20, CMake, FFmpeg (`libavformat`, `libavcodec`, `libavutil`), `libsrt`, WebSocket client/server (e.g., Boost.Beast or libwebsockets or IXWebSocket). Exposed via clean C-ABI headers for JNI & plugins.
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
### Milestone 1: `core/` Foundation & Unit Tests (CURRENT TASK)
- Initialize `core/` with CMake (C++20) and FetchContent/vcpkg for tests (Catch2 or GoogleTest).
- Implement `EncodedPacket`, `PacketHub` (fan-out to multiple mock sinks), and `AdaptiveScheduler` (priority + B-frame drop logic under simulated backpressure).
- Implement a clean C-API header (`include/resaitrea/c_api.h`) so Kotlin JNI and OBS can interact with `PacketHub`.
- Write thorough unit tests proving zero-copy packet sharing and backpressure frame-dropping, and ensure `cmake --build` + `ctest` pass 100%.
