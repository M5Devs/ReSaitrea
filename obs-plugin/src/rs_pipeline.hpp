// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_PIPELINE_HPP
#define RESAITREA_OBS_RS_PIPELINE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "resaitrea/queued_sink.h"

#include "rs_config.hpp"
#include "rs_packet_map.hpp"

namespace rs {

struct TargetStats {
  std::string url;
  std::string kind;
  bool primary = false;
  bool started = false;
  std::uint64_t delivered = 0;  // handed over by the hub
  std::uint64_t dropped = 0;    // shed by AdaptiveScheduler (B-frames)
  std::uint64_t refused = 0;    // queue full / sink not running
  std::uint64_t sent = 0;       // actually written by the transport
  std::uint64_t failed = 0;     // transport error
  std::size_t queue_depth = 0;
  std::size_t peak_queue_depth = 0;
  bool congested = false;
  std::string error;
};

struct PipelineStats {
  bool running = false;
  std::uint64_t published = 0;
  std::uint64_t forwarded = 0;
  std::uint64_t dropped = 0;
  std::uint64_t refused = 0;
  std::vector<TargetStats> targets;
};

// Owns one PacketHub and the sinks built from a PipelineConfig.
//
// `publish()` is called from the encoder thread and must stay cheap: sinks queue
// and send on their own worker threads, and AdaptiveScheduler sheds B-frames on
// congested secondary targets without ever touching the primary.
class Pipeline {
 public:
  // Builds a sink for one target. Tests inject fakes; the default builds the
  // real WebSocket / SRT / FFmpeg transports.
  using SinkFactory = std::function<std::shared_ptr<resaitrea::QueuedSink>(
      const TargetConfig&, std::string* error)>;

  Pipeline();
  ~Pipeline();

  Pipeline(const Pipeline&) = delete;
  Pipeline& operator=(const Pipeline&) = delete;

  void set_sink_factory(SinkFactory factory);

  // Starts every enabled target. On failure every already-started sink is torn
  // down again and the pipeline stays stopped.
  bool start(const PipelineConfig& config, std::string* error = nullptr);
  // Drains each sink (bounded), then stops it. Idempotent.
  void stop();

  [[nodiscard]] bool running() const;

  // Returns the number of targets that accepted the packet.
  std::size_t publish(const FrameInfo& frame);

  [[nodiscard]] PipelineStats stats() const;
  [[nodiscard]] PipelineConfig config() const;
  [[nodiscard]] std::string last_error() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Builds the real transport for a target; the default SinkFactory.
std::shared_ptr<resaitrea::QueuedSink> make_transport_sink(
    const TargetConfig& target, std::string* error);

}  // namespace rs

#endif  // RESAITREA_OBS_RS_PIPELINE_HPP
