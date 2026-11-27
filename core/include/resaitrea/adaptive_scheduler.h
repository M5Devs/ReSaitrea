// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_ADAPTIVE_SCHEDULER_H
#define RESAITREA_ADAPTIVE_SCHEDULER_H

#include <cstddef>
#include <mutex>
#include <unordered_map>

#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_sink.h"

namespace resaitrea {

// Thresholds for the backpressure policy. Kept at namespace scope because a
// default argument cannot rely on a nested type's default member initializers.
struct SchedulerConfig {
  std::size_t high_watermark = 8;      // enter congestion at this depth
  std::size_t critical_watermark = 32; // shed all non-key frames at this depth
  std::size_t low_watermark = 2;       // leave congestion at this depth
  bool drop_b_frames = true;           // enable B-frame shedding
  bool drop_non_key_when_critical = true;  // enable aggressive shedding

  // Detects inverted watermarks so a misconfiguration is visible to callers.
  [[nodiscard]] bool valid() const noexcept {
    return low_watermark <= high_watermark &&
           high_watermark <= critical_watermark;
  }
};

// Decides, per packet and per sink, whether the packet may be delivered.
//
// Policy (bandwidth protection without corrupting the stream):
//   * The primary sink is never shed - it receives 100% of the packets.
//   * A secondary sink becomes congested when its queue depth reaches
//     `high_watermark` and stays congested until the depth falls back to
//     `low_watermark` (hysteresis, so the drop decision does not flap).
//   * While congested, non-reference B-frames are dropped; P/I frames and all
//     keyframes still go through.
//   * If the queue keeps growing past `critical_watermark`, every non-key frame
//     is dropped on that sink. Keyframes are never dropped.
//
// The scheduler is thread-safe: evaluate() may be called concurrently for the
// same or different sinks.
class AdaptiveScheduler {
 public:
  enum class Action {
    Forward,          // deliver the packet
    DropBFrames,      // drop: congested, packet is a droppable B-frame
    DropAllNonKey,    // drop: critical congestion, packet is not a keyframe
  };

  using Config = SchedulerConfig;

  explicit AdaptiveScheduler(Config config = SchedulerConfig{});

  [[nodiscard]] const Config& config() const noexcept { return config_; }

  // Returns the action for this packet on this sink. `is_primary` sinks are
  // always forwarded and their congestion state is left untouched.
  Action evaluate(const IPacketSink& sink, const EncodedPacket& packet,
                  bool is_primary);

  // Drops the tracking state of a sink that is no longer attached.
  void forget(const IPacketSink* sink);

  [[nodiscard]] bool is_congested(const IPacketSink* sink) const;

 private:
  struct SinkState {
    bool congested = false;
  };

  const Config config_;
  mutable std::mutex mutex_;
  std::unordered_map<const IPacketSink*, SinkState> states_;
};

}  // namespace resaitrea

#endif  // RESAITREA_ADAPTIVE_SCHEDULER_H
