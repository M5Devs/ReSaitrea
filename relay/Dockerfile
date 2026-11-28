# syntax=docker/dockerfile:1

# ---------- build ----------
FROM debian:trixie-slim AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git pkg-config ca-certificates \
        libssl-dev zlib1g-dev \
        libavformat-dev libavcodec-dev libavutil-dev libsrt-gnutls-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF \
        -DRESAITREA_BUILD_RELAY=ON \
    && cmake --build build --target resaitrea-relay -j"$(nproc)" \
    && strip build/relay/resaitrea-relay

# ---------- runtime ----------
FROM debian:trixie-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        libavformat61 libavcodec61 libavutil59 \
        libsrt1.5-gnutls libssl3t64 zlib1g \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --create-home relay

COPY --from=build /src/build/relay/resaitrea-relay /usr/local/bin/resaitrea-relay

USER relay
ENV PORT=8080
EXPOSE 8080

# Render terminates TLS at the edge, so the relay speaks plain ws:// on $PORT.
ENTRYPOINT ["/usr/local/bin/resaitrea-relay"]
CMD ["--listen-ws", "0.0.0.0:8080"]
