// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/packet_hub.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "test_sinks.h"

using resaitrea::AdaptiveScheduler;
using resaitrea::EncodedPacket;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::test::make_gop;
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

}  // namespace

/* ---------------------------- zero copy ------------------------------ */

TEST(PacketHub, EverySinkReceivesTheSamePacketInstance) {
  PacketHub hub;
  auto first = std::make_shared<MockSink>("first");
  auto second = std::make_shared<MockSink>("second");
  auto third = std::make_shared<MockSink>("third");

  ASSERT_TRUE(hub.add_sink(first));
  ASSERT_TRUE(hub.add_sink(second));
  ASSERT_TRUE(hub.add_sink(third));

  const auto packets = make_gop(6);
  for (const auto& packet : packets) {
    hub.publish(packet);
  }

  const auto first_packets = first->packets();
  const auto second_packets = second->packets();
  const auto third_packets = third->packets();

  ASSERT_EQ(first_packets.size(), packets.size());
  ASSERT_EQ(second_packets.size(), packets.size());
  ASSERT_EQ(third_packets.size(), packets.size());

  for (std::size_t i = 0; i < packets.size(); ++i) {
    // Pointer identity: no packet object was copied on the fan-out path.
    EXPECT_EQ(first_packets[i].get(), packets[i].get());
    EXPECT_EQ(second_packets[i].get(), packets[i].get());
    EXPECT_EQ(third_packets[i].get(), packets[i].get());

    // Nor was the payload duplicated.
    EXPECT_EQ(second_packets[i]->data(), packets[i]->data());
    EXPECT_EQ(third_packets[i]->data(), packets[i]->data());
  }

  // One reference for the test, three for the sinks.
  EXPECT_GE(packets.front().use_count(), 4);
}

TEST(PacketHub, DeliveryPreservesOrder) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("sink");
  ASSERT_TRUE(hub.add_sink(sink));

  const auto packets = make_gop(10);
  for (const auto& packet : packets) {
    hub.publish(packet);
  }

  const auto delivered = sink->packets();
  ASSERT_EQ(delivered.size(), packets.size());
  for (std::size_t i = 0; i < packets.size(); ++i) {
    EXPECT_EQ(delivered[i]->pts(), packets[i]->pts());
  }
}

/* --------------------------- sink lifecycle -------------------------- */

TEST(PacketHub, RejectsNullAndDuplicateSinks) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("sink");

  EXPECT_FALSE(hub.add_sink(nullptr));
  EXPECT_TRUE(hub.add_sink(sink));
  EXPECT_FALSE(hub.add_sink(sink));
  EXPECT_EQ(hub.sink_count(), 1u);
}

TEST(PacketHub, AllowsExactlyOnePrimarySink) {
  PacketHub hub;
  auto primary = std::make_shared<MockSink>("primary");
  auto secondary = std::make_shared<MockSink>("secondary");
  auto other = std::make_shared<MockSink>("other");

  EXPECT_TRUE(hub.add_sink(primary, PacketHub::SinkRole::Primary));
  EXPECT_FALSE(hub.add_sink(other, PacketHub::SinkRole::Primary));
  EXPECT_TRUE(hub.add_sink(secondary));
  EXPECT_TRUE(hub.has_primary());
  EXPECT_EQ(hub.role_of(primary.get()), PacketHub::SinkRole::Primary);

  // The primary role can be handed over explicitly.
  EXPECT_TRUE(hub.set_sink_role(primary.get(), PacketHub::SinkRole::Secondary));
  EXPECT_TRUE(hub.set_sink_role(secondary.get(), PacketHub::SinkRole::Primary));
  EXPECT_EQ(hub.role_of(secondary.get()), PacketHub::SinkRole::Primary);
}

TEST(PacketHub, RemovedSinkStopsReceivingPackets) {
  PacketHub hub;
  auto kept = std::make_shared<MockSink>("kept");
  auto removed = std::make_shared<MockSink>("removed");
  ASSERT_TRUE(hub.add_sink(kept));
  ASSERT_TRUE(hub.add_sink(removed));

  hub.publish(EncodedPacket::create(0, 0, 0, resaitrea::PacketFlagKeyframe,
                                    std::vector<std::uint8_t>{1}));
  ASSERT_EQ(removed->count(), 1u);

  EXPECT_TRUE(hub.remove_sink(removed.get()));
  EXPECT_FALSE(hub.remove_sink(removed.get()));
  EXPECT_EQ(hub.sink_count(), 1u);

  hub.publish(EncodedPacket::create(0, 1, 1, resaitrea::PacketFlagNone,
                                    std::vector<std::uint8_t>{2}));
  EXPECT_EQ(removed->count(), 1u);
  EXPECT_EQ(kept->count(), 2u);
}

TEST(PacketHub, PublishesNothingForNullPacket) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("sink");
  ASSERT_TRUE(hub.add_sink(sink));

  const auto result = hub.publish(nullptr);
  EXPECT_EQ(result.forwarded, 0u);
  EXPECT_EQ(hub.stats().published, 0u);
}

TEST(PacketHub, CountsRefusalsWithoutStoppingOtherSinks) {
  PacketHub hub;
  auto refusing = std::make_shared<MockSink>("refusing", 0, /*accept=*/false);
  auto accepting = std::make_shared<MockSink>("accepting");
  ASSERT_TRUE(hub.add_sink(refusing));
  ASSERT_TRUE(hub.add_sink(accepting));

  const auto result = hub.publish(EncodedPacket::create(
      0, 0, 0, resaitrea::PacketFlagKeyframe, std::vector<std::uint8_t>{1}));

  EXPECT_EQ(result.refused, 1u);
  EXPECT_EQ(result.forwarded, 1u);
  EXPECT_EQ(accepting->count(), 1u);
  EXPECT_EQ(hub.stats().refused, 1u);
}

/* ------------------------- backpressure policy ----------------------- */

// The core promise of the milestone: when a secondary sink cannot keep up, the
// primary sink still receives 100% of the packets and the secondary keeps every
// keyframe while shedding B-frames.
TEST(PacketHub, PrimaryGetsEverythingWhileSecondaryShedsBFrames) {
  // high = 1 means the slow sink is congested from the second packet onwards,
  // which is the first B-frame of the GOP.
  PacketHub hub(configWith(/*high=*/1, /*critical=*/1000, /*low=*/0));
  auto primary = std::make_shared<MockSink>("primary");             // fast
  auto secondary = std::make_shared<MockSink>("secondary", 1);      // slow

  ASSERT_TRUE(hub.add_sink(primary, PacketHub::SinkRole::Primary));
  ASSERT_TRUE(hub.add_sink(secondary, PacketHub::SinkRole::Secondary));

  const auto packets = make_gop(30);
  std::size_t published_keyframes = 0;
  std::size_t published_b_frames = 0;
  for (const auto& packet : packets) {
    if (packet->is_keyframe()) {
      ++published_keyframes;
    }
    if (packet->is_b_frame()) {
      ++published_b_frames;
    }
    hub.publish(packet);
  }

  // Primary sink: 100% of the packets, in order, same instances.
  EXPECT_EQ(primary->count(), packets.size());
  EXPECT_EQ(primary->count_keyframes(), published_keyframes);
  EXPECT_EQ(primary->count_b_frames(), published_b_frames);
  const auto primary_packets = primary->packets();
  for (std::size_t i = 0; i < packets.size(); ++i) {
    EXPECT_EQ(primary_packets[i].get(), packets[i].get());
  }

  // Secondary sink: congested after the keyframe, so no B-frame was delivered,
  // but every keyframe still arrived.
  EXPECT_EQ(secondary->count_b_frames(), 0u);
  EXPECT_EQ(secondary->count_keyframes(), published_keyframes);
  EXPECT_EQ(secondary->count(), packets.size() - published_b_frames);

  const auto stats = hub.stats();
  ASSERT_EQ(stats.sinks.size(), 2u);
  EXPECT_EQ(stats.published, packets.size());
  EXPECT_EQ(stats.dropped, published_b_frames);

  // Per-sink accounting.
  PacketHub::SinkStats primary_stats;
  ASSERT_TRUE(hub.sink_stats(primary.get(), primary_stats));
  EXPECT_EQ(primary_stats.delivered, packets.size());
  EXPECT_EQ(primary_stats.dropped, 0u);
  EXPECT_EQ(primary_stats.role, PacketHub::SinkRole::Primary);

  PacketHub::SinkStats secondary_stats;
  ASSERT_TRUE(hub.sink_stats(secondary.get(), secondary_stats));
  EXPECT_EQ(secondary_stats.delivered, packets.size() - published_b_frames);
  EXPECT_EQ(secondary_stats.dropped, published_b_frames);
  EXPECT_TRUE(secondary_stats.congested);
}

TEST(PacketHub, SecondaryRecoversAfterTheQueueDrains) {
  PacketHub hub(configWith(/*high=*/2, /*critical=*/1000, /*low=*/0));
  auto secondary = std::make_shared<MockSink>("secondary", /*depth=*/1);
  ASSERT_TRUE(hub.add_sink(secondary));

  // Build congestion: keyframes are always delivered, so they are used here to
  // keep pushing the queue without being dropped themselves.
  for (int i = 0; i < 4; ++i) {
    hub.publish(EncodedPacket::create(0, i, i, resaitrea::PacketFlagKeyframe,
                                      std::vector<std::uint8_t>{1}));
  }
  ASSERT_TRUE(hub.stats().sinks.front().congested);

  const auto b_frame = EncodedPacket::create(0, 100, 100,
                                             resaitrea::PacketFlagBFrame,
                                             std::vector<std::uint8_t>{2});
  hub.publish(b_frame);
  EXPECT_EQ(secondary->count_b_frames(), 0u);

  // Consumer catches up.
  secondary->drain();

  hub.publish(b_frame);
  EXPECT_EQ(secondary->count_b_frames(), 1u);
  EXPECT_FALSE(hub.stats().sinks.front().congested);
}

TEST(PacketHub, CriticalBackpressureKeepsOnlyKeyframesOnSecondary) {
  PacketHub hub(configWith(/*high=*/1, /*critical=*/3, /*low=*/0));
  auto secondary = std::make_shared<MockSink>("secondary", /*depth=*/1);
  ASSERT_TRUE(hub.add_sink(secondary));

  const auto packets = make_gop(20);
  for (const auto& packet : packets) {
    hub.publish(packet);
  }

  const auto delivered = secondary->packets();
  ASSERT_FALSE(delivered.empty());

  // Everything delivered after congestion began is a keyframe; this GOP has a
  // single keyframe at index 0, and the sink was not yet congested for it.
  EXPECT_EQ(secondary->count_keyframes(), 1u);
  EXPECT_EQ(secondary->count_b_frames(), 0u);
  EXPECT_LT(secondary->count(), packets.size());
}

TEST(PacketHub, FastSecondarySinkReceivesEveryPacket) {
  PacketHub hub(configWith(2, 4, 0));
  auto primary = std::make_shared<MockSink>("primary");
  auto secondary = std::make_shared<MockSink>("secondary");  // never backs up

  ASSERT_TRUE(hub.add_sink(primary, PacketHub::SinkRole::Primary));
  ASSERT_TRUE(hub.add_sink(secondary));

  const auto packets = make_gop(25);
  for (const auto& packet : packets) {
    hub.publish(packet);
  }

  EXPECT_EQ(primary->count(), packets.size());
  EXPECT_EQ(secondary->count(), packets.size());
  EXPECT_EQ(hub.stats().dropped, 0u);
}

TEST(PacketHub, SinkStatsAreEmptyForDetachedSink) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("sink");
  ASSERT_TRUE(hub.add_sink(sink));

  PacketHub::SinkStats stats;
  EXPECT_TRUE(hub.sink_stats(sink.get(), stats));
  ASSERT_TRUE(hub.remove_sink(sink.get()));
  EXPECT_FALSE(hub.sink_stats(sink.get(), stats));
  EXPECT_FALSE(hub.sink_stats(nullptr, stats));
}

TEST(PacketHub, StatsReportSinkMetadata) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("encoder-local");
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  const auto stats = hub.stats();
  ASSERT_EQ(stats.sinks.size(), 1u);
  EXPECT_EQ(stats.sinks.front().name, "encoder-local");
  EXPECT_EQ(stats.sinks.front().role, PacketHub::SinkRole::Primary);
  EXPECT_EQ(stats.sinks.front().queue_depth, 0u);
}
