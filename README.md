# ReSaitrea

Encode once, distribute smartly: a cross-platform multi-streaming and
screen-recording ecosystem that fans one encoded stream out to many targets
without extra CPU or upload bandwidth.

Status: **Milestone 3B complete** - core library, transports, the headless relay
daemon and the OBS Studio plugin. See [ARCHITECTURE.md](ARCHITECTURE.md) for the
design and the RSWire wire protocol.

## Layout

```
core/    libresaitrea: EncodedPacket, PacketHub, AdaptiveScheduler, RSWire,
         WebSocket/SRT/FFmpeg transports, C ABI (include/resaitrea/c_api.h)
relay/   resaitrea-relay daemon, Dockerfile, render.yaml
obs-plugin/  OBS output type + Qt6 dock (encode once, fan out to many)
```

## Build

Dependencies (Debian/Ubuntu):

```bash
sudo apt install build-essential cmake ninja-build pkg-config git \
     libssl-dev zlib1g-dev \
     libavformat-dev libavcodec-dev libavutil-dev libsrt-gnutls-dev

# only for the OBS plugin (skipped automatically when missing)
sudo apt install libobs-dev libobs-frontend-api-dev qt6-base-dev xvfb
```

> Use `libsrt-gnutls-dev`, not `libsrt-openssl-dev`: FFmpeg links the GnuTLS SRT
> flavour and loading both copies crashes in libsrt's static destructors.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## Run the relay

```bash
./build/relay/resaitrea-relay \
    --listen-ws 0.0.0.0:8080 --token secret \
    --out rtmp://a.rtmp.youtube.com/live2/KEY \
    --out /recordings/session.ts --out-format mpegts
```

Publishers connect to `ws://host:8080/stream?token=secret` (or `wss://` behind a
TLS terminator) and send RSWire frames; `GET /healthz` returns live statistics.
Deploy on Render with `relay/render.yaml`, or anywhere Docker runs:

```bash
docker build -f relay/Dockerfile -t resaitrea-relay .
docker run -p 8080:8080 -e RELAY_TOKEN=secret \
    -e RELAY_OUTPUTS=rtmp://host/app/key resaitrea-relay
```

## License

GPLv3.
