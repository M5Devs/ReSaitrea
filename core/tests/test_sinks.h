// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_TESTS_TEST_SINKS_H
#define RESAITREA_TESTS_TEST_SINKS_H

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resaitrea/packet_hub.h"

namespace resaitrea::test {

// Sink that records every packet it receives. `depth_per_packet` models a slow
// consumer: each accepted packet adds to the pending queue, which the
// AdaptiveScheduler reads as backpressure until drain() is called.
class MockSink final : public IPacketSink {
 public:
  MockSink(std::string name = "mock", std::size_t depth_per_packet = 0,
           bool accept = true)
      : name_(std::move(name)),
        depth_per_packet_(depth_per_packet),
        accept_(accept) {}

  bool on_packet(const PacketPtr& packet) override {
    if (!accept_) {
      refused_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    packets_.push_back(packet);
    depth_.fetch_add(depth_per_packet_, std::memory_order_relaxed);
    return true;
  }

  [[nodiscard]] std::size_t queue_depth() const noexcept override {
    return depth_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] std::string_view name() const noexcept override { return name_; }

  void drain() { depth_.store(0, std::memory_order_relaxed); }

  // Directly forces a queue depth, for scheduler tests that do not want to feed
  // packets just to build backpressure.
  void set_depth_for_test(std::size_t depth) {
    depth_.store(depth, std::memory_order_relaxed);
  }

  [[nodiscard]] std::size_t count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packets_.size();
  }

  [[nodiscard]] std::vector<PacketPtr> packets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packets_;
  }

  [[nodiscard]] std::size_t count_keyframes() const {
    const auto all = packets();
    return static_cast<std::size_t>(std::count_if(
        all.begin(), all.end(),
        [](const PacketPtr& p) { return p->is_keyframe(); }));
  }

  [[nodiscard]] std::size_t count_b_frames() const {
    const auto all = packets();
    return static_cast<std::size_t>(std::count_if(
        all.begin(), all.end(),
        [](const PacketPtr& p) { return p->is_b_frame(); }));
  }

  [[nodiscard]] std::size_t refused() const {
    return refused_.load(std::memory_order_relaxed);
  }

 private:
  const std::string name_;
  const std::size_t depth_per_packet_;
  const bool accept_;
  mutable std::mutex mutex_;
  std::vector<PacketPtr> packets_;
  std::atomic<std::size_t> depth_{0};
  std::atomic<std::size_t> refused_{0};
};

// Builds a deterministic GOP: one keyframe followed by `count - 1` frames
// alternating P, B, B, P, B, B, ...
inline std::vector<PacketPtr> make_gop(std::size_t count,
                                       std::size_t payload_size = 32) {
  std::vector<PacketPtr> out;
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    PacketFlags flags = PacketFlagNone;
    if (i == 0) {
      flags = PacketFlagKeyframe;
    } else if (i % 3 == 0) {
      flags = PacketFlagNone;  // P frame
    } else {
      flags = PacketFlagBFrame;
    }
    std::vector<std::uint8_t> bytes(payload_size, static_cast<std::uint8_t>(i));
    out.push_back(EncodedPacket::create(0, static_cast<std::int64_t>(i) * 33,
                                        static_cast<std::int64_t>(i) * 33,
                                        flags, std::move(bytes)));
  }
  return out;
}

}  // namespace resaitrea::test

#endif  // RESAITREA_TESTS_TEST_SINKS_H
