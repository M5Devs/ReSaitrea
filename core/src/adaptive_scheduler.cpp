// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/adaptive_scheduler.h"

#include <algorithm>

namespace resaitrea {

namespace {

// Never let an inverted configuration disable hysteresis: clamp instead of
// throwing so a bad config coming through the C ABI cannot kill the hub.
SchedulerConfig clampConfig(SchedulerConfig config) {
  config.critical_watermark =
      std::max(config.critical_watermark, config.high_watermark);
  config.low_watermark = std::min(config.low_watermark, config.high_watermark);
  return config;
}

}  // namespace

AdaptiveScheduler::AdaptiveScheduler(Config config)
    : config_(clampConfig(config)) {}

AdaptiveScheduler::Action AdaptiveScheduler::evaluate(const IPacketSink& sink,
                                                     const EncodedPacket& packet,
                                                     bool is_primary) {
  if (is_primary) {
    return Action::Forward;
  }

  const std::size_t depth = sink.queue_depth();

  bool congested;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    SinkState& state = states_[&sink];
    if (!state.congested && depth >= config_.high_watermark) {
      state.congested = true;
    } else if (state.congested && depth <= config_.low_watermark) {
      state.congested = false;
    }
    congested = state.congested;
  }

  if (!congested) {
    return Action::Forward;
  }

  // Keyframes always survive: shedding one would break every downstream
  // decoder until the next GOP.
  if (packet.is_keyframe()) {
    return Action::Forward;
  }

  if (config_.drop_non_key_when_critical &&
      depth >= config_.critical_watermark) {
    return Action::DropAllNonKey;
  }

  if (config_.drop_b_frames && packet.is_b_frame()) {
    return Action::DropBFrames;
  }

  return Action::Forward;
}

void AdaptiveScheduler::forget(const IPacketSink* sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  states_.erase(sink);
}

bool AdaptiveScheduler::is_congested(const IPacketSink* sink) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = states_.find(sink);
  return it != states_.end() && it->second.congested;
}

}  // namespace resaitrea
