# ReSaitrea OBS Studio plugin (Milestone 3B)

An OBS output type plus a Dock UI that encodes **once** and fans the stream out
to several destinations through `libresaitrea`'s `PacketHub`.

```
 OBS encoder ──encoder_packet──► rs_output (obs_output_info)
                                      │  rs_packet_map
                                      ▼
                              Pipeline: shared_ptr<EncodedPacket>
                                      │
                                 PacketHub + AdaptiveScheduler
                                 │                          │
                        primary sink              secondary sinks
                    WebSocketSink (relay)      FFmpegMuxSink / SRT / WSS
                    never sheds                shed B-frames when slow
```

## Two modes

| Mode | Configuration | What happens |
| --- | --- | --- |
| **Stream once** (tunnel) | Relay URL (`ws://`, `wss://`, `srt://`) + optional token | One upstream connection to the ReSaitrea relay, which redistributes to the real destinations. Upload bandwidth stays at 1x. |
| **Direct fan-out** | Only local targets (`rtmp://`, `rtmps://`, `file`, `/path/out.mkv`) | The plugin multiplexes into every destination locally; each target costs its own upload. |

The relay is always the **primary** sink (target index 0) when it is configured:
it never sheds a frame. Local targets are secondary and are the ones the
`AdaptiveScheduler` throttles.

## Build

```bash
sudo apt install build-essential cmake ninja-build pkg-config git \
     libobs-dev libobs-frontend-api-dev qt6-base-dev \
     libavformat-dev libavcodec-dev libavutil-dev libsrt-gnutls-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The plugin is skipped with a status message when `libobs` or Qt6 is missing, so
`core/` and `relay/` stay buildable on machines without OBS. Disable it
explicitly with `-DRESAITREA_BUILD_OBS_PLUGIN=OFF`.

Artifacts:

```
build/obs-plugin/resaitrea-obs.so            loadable module
build/obs-plugin/tests/resaitrea_obs_tests   plugin logic (no OBS required)
build/obs-plugin/tests/resaitrea_obs_live_tests  real libobs integration
```

## Install

**System-wide** (distribution layout):

```bash
sudo cmake --install build
# /usr/lib/<triplet>/obs-plugins/resaitrea-obs.so
# /usr/share/obs/obs-plugins/resaitrea-obs/locale/en-US.ini
```

**Per-user** (no sudo, what OBS scans first):

```bash
dest=~/.config/obs-studio/plugins/resaitrea-obs
mkdir -p "$dest/bin/64bit" "$dest/data"
cp build/obs-plugin/resaitrea-obs.so "$dest/bin/64bit/"
cp -r obs-plugin/data/locale "$dest/data/"
```

Restart OBS afterwards; `~/.config/obs-studio/logs/*.txt` should show
`[resaitrea] output 'resaitrea_fanout' registered`.

## Use it

1. **Settings → Output → Output Mode: Advanced → Streaming → Video Encoder**
   (any H.264/HEVC/AV1 encoder) and **Output Type: `ReSaitrea (encode once,
   multi-target)`**.
2. Either fill the output properties (relay URL/token, local targets one per
   line, primary index) or use the **ReSaitrea dock** (`View → Docks`), which is
   the friendlier path: relay field, token field, a target table and live
   counters per target.
3. **Start Streaming.** The dock shows `Live`, bytes in, and per-target
   `sent / dropped / queue` so you can see a slow destination being throttled.

The dock writes a preset to `obs_module_config_path("preset.json")`
(`<obs-config>/plugin_config/resaitrea-obs/preset.json`). When the output type
has no targets in its own settings, it falls back to that preset, so the dock
alone is enough to get streaming.

## Backpressure behaviour

`AdaptiveScheduler` looks at each sink's queue depth on every packet:

| Secondary queue depth | Action |
| --- | --- |
| `< high_watermark` (default 30) | forward everything |
| `>= high_watermark` | drop droppable B-frames, keep keyframes and P-frames |
| `>= critical_watermark` (default 120) | drop every non-keyframe |
| `<= low_watermark` (default 5) | hysteresis: forward everything again |

Keyframes are **never** dropped, on any sink. The primary sink is never
throttled and reports `dropped == 0` — `ObsPipeline.ShedsBFramesOnSlowSecondaryButNeverOnPrimary`
asserts exactly that against a sink whose worker is held to simulate a stalled
network.

## Source map

| File | Role |
| --- | --- |
| `src/plugin-main.cpp` | `obs_module_load` / `obs_module_post_load` / `obs_module_unload`: register the output, add the dock, load the preset |
| `src/rs_output.cpp` | `obs_output_info` vtable: create/destroy/start/stop/`encoded_packet`/update, encoder codec + extradata hints, preset fallback |
| `src/rs_packet_map.cpp` | `encoder_packet` → `EncodedPacket`: timebase rescale to 1/1000, B-frame detection (`pts < dts`), track index mapping |
| `src/rs_pipeline.cpp` | sink factory (URL → `WebSocketSink` / `SrtSink` / `FFmpegMuxSink`), `PacketHub` wiring, stats snapshot, rollback on partial start |
| `src/rs_config.cpp` | settings ⇄ `PipelineConfig`, JSON preset (nlohmann), URL → `TargetKind` |
| `src/rs_registry.cpp` | process-wide "active pipeline" so the dock can read stats from the OBS thread |
| `src/rs_dock.cpp` | Qt6 dock: config form, target table, live counters |

`rs_output`, `rs_pipeline`, `rs_config`, `rs_packet_map` and `rs_registry` never
include OBS or Qt headers, which is what lets 38 unit tests run without OBS.

## Tests

```bash
ctest --test-dir build -R resaitrea_obs --output-on-failure
```

| Suite | Covers |
| --- | --- |
| `resaitrea_obs_tests` | config parsing/JSON/clamping, packet mapping, pipeline fan-out, shedding, rollback, registry, dock widget behaviour (offscreen Qt) |
| `resaitrea_obs_live` | real `obs_startup`, output registration, `obs_data` defaults/update, 30 packets through a real FFmpeg muxer into MPEG-TS, preset fallback (runs under `xvfb-run`) |
| `resaitrea_obs_module_load` | `dlopen` of the built `.so` + `obs_module_load`/`obs_module_unload`, proving the module has no unresolved symbols |

The live suites need an X display; without `xvfb-run` they log
`libobs cannot start without a display` and skip instead of failing.

## Troubleshooting

- **Dock missing**: OBS was running when the module was installed, or the
  frontend was not ready. The dock is created in `obs_module_post_load` only
  when `obs_frontend_get_main_window()` is non-null; check `View → Docks`.
- **"Select 'ReSaitrea' as the streaming output type"**: the dock drives the
  regular OBS streaming output, so the output type must be `ReSaitrea`.
- **Start fails with "no output target configured"**: neither the output
  properties nor the dock preset list a relay or a local target.
- **A target shows a growing `dropped` count**: that destination cannot keep
  up; only B-frames are being shed, so the stream stays decodable. Raise
  `critical_watermark` if you see non-keyframe loss.
