// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/packet_hub.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <set>
#include <thread>
#include <vector>

#include "test_sinks.h"

using resaitrea::AdaptiveScheduler;
using resaitrea::EncodedPacket;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::test::MockSink;

namespace {

PacketPtr make_packet(int stream, std::int64_t index) {
  return EncodedPacket::create(
      stream, index * 33, index * 33,
      index == 0 ? resaitrea::PacketFlagKeyframe : resaitrea::PacketFlagNone,
      std::vector<std::uint8_t>(64, static_cast<std::uint8_t>(index)));
}

}  // namespace

TEST(PacketHubThreading, ConcurrentPublishersDeliverEveryPacketOnce) {
  PacketHub hub;
  auto first = std::make_shared<MockSink>("first");
  auto second = std::make_shared<MockSink>("second");
  auto third = std::make_shared<MockSink>("third");
  ASSERT_TRUE(hub.add_sink(first));
  ASSERT_TRUE(hub.add_sink(second));
  ASSERT_TRUE(hub.add_sink(third));

  constexpr int kThreads = 4;
  constexpr int kPerThread = 250;
  constexpr int kTotal = kThreads * kPerThread;

  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&hub, t] {
      for (int i = 0; i < kPerThread; ++i) {
        hub.publish(make_packet(t, i));
      }
    });
  }
  for (auto& worker : workers) {
    worker.join();
  }

  for (const auto& sink : {first, second, third}) {
    EXPECT_EQ(sink->count(), static_cast<std::size_t>(kTotal));
    std::set<const EncodedPacket*> unique;
    for (const auto& packet : sink->packets()) {
      unique.insert(packet.get());
    }
    // Every packet was delivered exactly once: no duplicates, no loss.
    EXPECT_EQ(unique.size(), static_cast<std::size_t>(kTotal));
  }

  const auto stats = hub.stats();
  EXPECT_EQ(stats.published, static_cast<std::uint64_t>(kTotal));
  EXPECT_EQ(stats.forwarded, static_cast<std::uint64_t>(kTotal) * 3u);
  EXPECT_EQ(stats.dropped, 0u);
}

TEST(PacketHubThreading, ConcurrentAttachAndDetachIsSafe) {
  PacketHub hub;
  auto stable = std::make_shared<MockSink>("stable");
  ASSERT_TRUE(hub.add_sink(stable, PacketHub::SinkRole::Primary));

  std::atomic<bool> stop{false};
  std::atomic<int> publishes{0};

  std::thread publisher([&hub, &stop, &publishes] {
    std::int64_t index = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      hub.publish(make_packet(0, index++));
      publishes.fetch_add(1, std::memory_order_relaxed);
    }
  });

  for (int i = 0; i < 50; ++i) {
    auto transient = std::make_shared<MockSink>("transient");
    ASSERT_TRUE(hub.add_sink(transient));
    std::this_thread::yield();
    EXPECT_TRUE(hub.remove_sink(transient.get()));
  }

  stop.store(true, std::memory_order_relaxed);
  publisher.join();

  EXPECT_EQ(hub.sink_count(), 1u);
  EXPECT_EQ(stable->count(),
            static_cast<std::size_t>(publishes.load(std::memory_order_relaxed)));
}

TEST(PacketHubThreading, RemovalDuringPublishingNeverDuplicatesDelivery) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("racy");
  ASSERT_TRUE(hub.add_sink(sink));

  constexpr int kThreads = 3;
  constexpr int kPerThread = 300;
  constexpr int kTotal = kThreads * kPerThread;

  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&hub, t] {
      for (int i = 0; i < kPerThread; ++i) {
        hub.publish(make_packet(t, i));
      }
    });
  }

  std::this_thread::yield();
  hub.remove_sink(sink.get());

  for (auto& worker : workers) {
    worker.join();
  }

  std::set<const EncodedPacket*> unique;
  for (const auto& packet : sink->packets()) {
    unique.insert(packet.get());
  }
  EXPECT_EQ(unique.size(), sink->count());
  EXPECT_LE(sink->count(), static_cast<std::size_t>(kTotal));
}

TEST(PacketHubThreading, StatsStayConsistentUnderConcurrency) {
  PacketHub hub;
  auto sink = std::make_shared<MockSink>("sink");
  ASSERT_TRUE(hub.add_sink(sink));

  constexpr int kThreads = 4;
  constexpr int kPerThread = 100;

  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&hub, t] {
      for (int i = 0; i < kPerThread; ++i) {
        hub.publish(make_packet(t, i));
      }
    });
  }
  for (auto& worker : workers) {
    worker.join();
  }

  const auto stats = hub.stats();
  ASSERT_EQ(stats.sinks.size(), 1u);
  EXPECT_EQ(stats.published, stats.sinks.front().delivered);
  EXPECT_EQ(stats.forwarded, stats.sinks.front().delivered);
  EXPECT_EQ(stats.published, static_cast<std::uint64_t>(kThreads * kPerThread));
}
