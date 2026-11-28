// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_WEBSOCKET_TRANSPORT_H
#define RESAITREA_WEBSOCKET_TRANSPORT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "resaitrea/queued_sink.h"
#include "resaitrea/wire.h"

namespace resaitrea {

// True when this build can open wss:// connections (IXWebSocket was compiled
// with a TLS backend: mbedTLS on Android, OpenSSL on desktop).
[[nodiscard]] bool websocket_tls_supported() noexcept;

// Client side of the WSS tunnel: encodes packets with RSWire and pushes them
// over a WebSocket binary message stream. This is how a device reaches a relay
// that only exposes an HTTP port (Render, Cloud Run, Fly, ...).
struct WebSocketSinkConfig {
  std::string url;    // ws://host:port/path or wss://host/path
  std::string token;  // optional, appended as ?token=...
  std::size_t max_queue = 256;  // outgoing queue; also the backpressure depth
  bool per_message_deflate = false;
  int ping_interval_seconds = 20;
  bool auto_reconnect = true;
  int reconnect_min_wait_ms = 250;
  wire::Limits limits{};

  // TLS material, used when the URL is wss://. Empty ca_file means the system
  // trust store; a PEM path pins a private CA (self-signed relays, tests).
  std::string tls_ca_file;
  std::string tls_client_cert_file;
  std::string tls_client_key_file;
  // Test-only escape hatch: skip certificate/hostname validation.
  bool tls_insecure_skip_verify = false;
};

class WebSocketSink final : public QueuedSink {
 public:
  explicit WebSocketSink(WebSocketSinkConfig config);
  ~WebSocketSink() override;

  // Starts the connection (asynchronous) and the sender thread.
  bool start(std::string* error = nullptr) override;
  void stop() override;

  // Blocks until the socket is open (or the timeout elapses).
  bool wait_connected(std::chrono::milliseconds timeout);
  [[nodiscard]] bool is_connected() const;

  [[nodiscard]] const std::string& url() const;

  // Last transport error seen by the socket thread ("" when the link is fine).
  [[nodiscard]] std::string last_error() const;

 protected:
  bool send_one(const PacketPtr& packet) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

struct WebSocketSourceStats {
  std::uint64_t connections = 0;   // accepted WebSocket clients
  std::uint64_t rejected = 0;      // bad token / wrong path / closed early
  std::uint64_t packets = 0;       // RSWire packets handed to the handler
  std::uint64_t control_frames = 0;
  std::uint64_t malformed = 0;     // corrupt RSWire data (connection dropped)
  std::uint64_t bytes = 0;
  std::uint64_t http_requests = 0;
};

// Server side of the tunnel: accepts WebSocket clients on `path`, decodes
// RSWire frames and hands packets to the handler. Plain HTTP requests (health
// checks) are answered on the same port, which is what a PaaS needs.
struct WebSocketSourceConfig {
  std::string host = "0.0.0.0";
  int port = 0;  // 0 = let the OS choose
  std::string path = "/stream";
  std::string token;  // optional shared secret
  std::string health_path = "/healthz";
  std::size_t max_payload = wire::kDefaultMaxPayload;

  // Terminate TLS here: when both are set the same port serves wss:// and
  // https:// (PEM paths). Ignored by builds without a TLS backend.
  std::string tls_cert_file;
  std::string tls_key_file;
  // Optional CA bundle for client certificates (mutual TLS).
  std::string tls_ca_file;
};

class WebSocketSource {
 public:
  // Called on the WebSocket network thread: must be fast and thread-safe.
  using PacketHandler = std::function<void(const PacketPtr&)>;
  using HealthProvider = std::function<std::string()>;

  explicit WebSocketSource(WebSocketSourceConfig config);
  ~WebSocketSource();

  WebSocketSource(const WebSocketSource&) = delete;
  WebSocketSource& operator=(const WebSocketSource&) = delete;

  bool start(std::string* error = nullptr);
  void stop();

  void set_packet_handler(PacketHandler handler);
  // Body served on `health_path` (JSON by convention).
  void set_health_provider(HealthProvider provider);

  [[nodiscard]] int port() const;
  [[nodiscard]] WebSocketSourceStats stats() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace resaitrea

#endif  // RESAITREA_WEBSOCKET_TRANSPORT_H
