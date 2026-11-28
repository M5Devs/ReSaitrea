// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_SRT_TRANSPORT_H
#define RESAITREA_SRT_TRANSPORT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resaitrea/queued_sink.h"
#include "resaitrea/wire.h"

namespace resaitrea {

// Parsed `srt://host:port?latency=120&mode=caller` URL. Kept SRT-free so it can
// be unit tested without a live socket.
struct SrtUrl {
  std::string host;
  int port = 0;
  std::string mode = "caller";  // caller | listener
  int latency_ms = 120;
  int timeout_ms = 0;  // 0 = library default
  std::vector<std::pair<std::string, std::string>> extra;
};

bool parse_srt_url(std::string_view url, SrtUrl& out, std::string* error);

// SRT caller that sends RSWire-framed packets to a listener.
struct SrtSinkConfig {
  std::string url;  // srt://host:port?latency=120
  std::size_t max_queue = 256;
  int send_timeout_ms = 1000;
  wire::Limits limits{};
};

class SrtSink final : public QueuedSink {
 public:
  explicit SrtSink(SrtSinkConfig config);
  ~SrtSink() override;

  bool start(std::string* error = nullptr) override;
  void stop() override;

  [[nodiscard]] bool is_connected() const;
  [[nodiscard]] std::string last_error() const;
  [[nodiscard]] const std::string& url() const;

 protected:
  bool send_one(const PacketPtr& packet) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

struct SrtSourceStats {
  std::uint64_t connections = 0;
  std::uint64_t packets = 0;
  std::uint64_t control_frames = 0;
  std::uint64_t malformed = 0;
  std::uint64_t bytes = 0;
};

// SRT listener that accepts one publisher, decodes RSWire frames and hands
// packets to the handler on its reader thread.
struct SrtSourceConfig {
  std::string url;  // srt://0.0.0.0:9000?latency=120
  std::size_t max_payload = wire::kDefaultMaxPayload;
};

class SrtSource {
 public:
  using PacketHandler = std::function<void(const PacketPtr&)>;

  explicit SrtSource(SrtSourceConfig config);
  ~SrtSource();

  SrtSource(const SrtSource&) = delete;
  SrtSource& operator=(const SrtSource&) = delete;

  bool start(std::string* error = nullptr);
  void stop();

  void set_packet_handler(PacketHandler handler);
  [[nodiscard]] int port() const;
  [[nodiscard]] SrtSourceStats stats() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace resaitrea

#endif  // RESAITREA_SRT_TRANSPORT_H
