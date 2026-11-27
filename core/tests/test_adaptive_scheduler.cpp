// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/adaptive_scheduler.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "test_sinks.h"

using resaitrea::AdaptiveScheduler;
using resaitrea::EncodedPacket;
using resaitrea::PacketFlagBFrame;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::test::MockSink;

namespace {

AdaptiveScheduler::Config configWith(std::size_t high, std::size_t critical,
                                     std::size_t low) {
  AdaptiveScheduler::Config config;
  config.high_watermark = high;
  config.critical_watermark = critical;
  config.low_watermark = low;
  return config;
}

std::shared_ptr<const EncodedPacket> keyframe() {
  return EncodedPacket::create(0, 0, 0, PacketFlagKeyframe,
                               std::vector<std::uint8_t>{1});
}

std::shared_ptr<const EncodedPacket> pFrame() {
  return EncodedPacket::create(0, 1, 1, PacketFlagNone,
                               std::vector<std::uint8_t>{2});
}

std::shared_ptr<const EncodedPacket> bFrame() {
  return EncodedPacket::create(0, 2, 2, PacketFlagBFrame,
                               std::vector<std::uint8_t>{3});
}

}  // namespace

TEST(AdaptiveScheduler, ForwardsEverythingWhenNotCongested) {
  AdaptiveScheduler scheduler(configWith(4, 16, 1));
  MockSink sink("idle");

  EXPECT_EQ(scheduler.evaluate(sink, *keyframe(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_FALSE(scheduler.is_congested(&sink));
}

TEST(AdaptiveScheduler, CongestionAtHighWatermarkDropsBFramesOnly) {
  AdaptiveScheduler scheduler(configWith(2, 100, 0));
  MockSink sink("slow");

  // A sink becomes congested once its queue reaches the high watermark; the
  // packet that trips the threshold is still forwarded.
  sink.set_depth_for_test(2);
  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_TRUE(scheduler.is_congested(&sink));

  // Congested: B-frames go, P frames and keyframes stay.
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::DropBFrames);
  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_EQ(scheduler.evaluate(sink, *keyframe(), false),
            AdaptiveScheduler::Action::Forward);
}

TEST(AdaptiveScheduler, CriticalCongestionDropsAllNonKeyFrames) {
  AdaptiveScheduler scheduler(configWith(2, 3, 0));
  MockSink sink("critical");

  sink.set_depth_for_test(3);
  // At the critical watermark even the P frame that trips congestion is shed.
  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::DropAllNonKey);
  ASSERT_TRUE(scheduler.is_congested(&sink));

  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::DropAllNonKey);
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::DropAllNonKey);
  // Keyframes are protected even at critical depth.
  EXPECT_EQ(scheduler.evaluate(sink, *keyframe(), false),
            AdaptiveScheduler::Action::Forward);
}

TEST(AdaptiveScheduler, HysteresisKeepsCongestionUntilLowWatermark) {
  AdaptiveScheduler scheduler(configWith(4, 100, 2));
  MockSink sink("bursty");

  sink.set_depth_for_test(4);
  ASSERT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::DropBFrames);

  // Above the low watermark: still congested.
  sink.set_depth_for_test(3);
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::DropBFrames);

  // At the low watermark: recovered.
  sink.set_depth_for_test(2);
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::Forward);
  EXPECT_FALSE(scheduler.is_congested(&sink));
}

TEST(AdaptiveScheduler, PrimarySinkIsNeverShed) {
  AdaptiveScheduler scheduler(configWith(1, 2, 0));
  MockSink sink("primary", /*depth_per_packet=*/100);

  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), true),
              AdaptiveScheduler::Action::Forward);
  }
  // The primary sink's congestion state is never even tracked.
  EXPECT_FALSE(scheduler.is_congested(&sink));
}

TEST(AdaptiveScheduler, DropPoliciesCanBeDisabled) {
  AdaptiveScheduler::Config config = configWith(1, 2, 0);
  config.drop_b_frames = false;
  config.drop_non_key_when_critical = false;
  AdaptiveScheduler scheduler(config);
  MockSink sink("slow", /*depth_per_packet=*/1);

  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
              AdaptiveScheduler::Action::Forward);
  }
}

TEST(AdaptiveScheduler, ForgetClearsPerSinkState) {
  AdaptiveScheduler scheduler(configWith(1, 100, 0));
  MockSink sink("slow");

  sink.set_depth_for_test(1);
  EXPECT_EQ(scheduler.evaluate(sink, *pFrame(), false),
            AdaptiveScheduler::Action::Forward);
  ASSERT_TRUE(scheduler.is_congested(&sink));

  scheduler.forget(&sink);
  EXPECT_FALSE(scheduler.is_congested(&sink));

  sink.drain();
  EXPECT_EQ(scheduler.evaluate(sink, *bFrame(), false),
            AdaptiveScheduler::Action::Forward);
}

TEST(AdaptiveScheduler, TracksSinksIndependently) {
  AdaptiveScheduler scheduler(configWith(2, 100, 0));
  MockSink slow("slow");
  MockSink fast("fast");

  slow.set_depth_for_test(2);
  scheduler.evaluate(slow, *pFrame(), false);
  scheduler.evaluate(fast, *pFrame(), false);

  EXPECT_TRUE(scheduler.is_congested(&slow));
  EXPECT_FALSE(scheduler.is_congested(&fast));
  EXPECT_EQ(scheduler.evaluate(slow, *bFrame(), false),
            AdaptiveScheduler::Action::DropBFrames);
  EXPECT_EQ(scheduler.evaluate(fast, *bFrame(), false),
            AdaptiveScheduler::Action::Forward);
}

TEST(AdaptiveScheduler, ClampsInvertedWatermarks) {
  AdaptiveScheduler scheduler(configWith(4, 1, 9));

  EXPECT_LE(scheduler.config().low_watermark,
            scheduler.config().high_watermark);
  EXPECT_GE(scheduler.config().critical_watermark,
            scheduler.config().high_watermark);
}
