// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/srt_transport.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "resaitrea/packet_hub.h"

using resaitrea::EncodedPacket;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::SrtSink;
using resaitrea::SrtSinkConfig;
using resaitrea::SrtSource;
using resaitrea::SrtSourceConfig;
using resaitrea::SrtUrl;

namespace {

bool wait_for(const std::function<bool()>& predicate,
              std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

std::vector<PacketPtr> make_stream(std::size_t count) {
  std::vector<PacketPtr> packets;
  for (std::size_t i = 0; i < count; ++i) {
    std::vector<std::uint8_t> payload(256, static_cast<std::uint8_t>(i));
    packets.push_back(EncodedPacket::create(
        0, static_cast<std::int64_t>(i) * 20,
        static_cast<std::int64_t>(i) * 20,
        i == 0 ? PacketFlagKeyframe : resaitrea::PacketFlagNone,
        std::move(payload)));
  }
  return packets;
}

}  // namespace

TEST(SrtTransport, ParsesUrls) {
  SrtUrl url;
  std::string error;
  ASSERT_TRUE(resaitrea::parse_srt_url(
      "srt://127.0.0.1:9000?latency=200&mode=listener&streamid=live", url,
      &error))
      << error;
  EXPECT_EQ(url.host, "127.0.0.1");
  EXPECT_EQ(url.port, 9000);
  EXPECT_EQ(url.latency_ms, 200);
  EXPECT_EQ(url.mode, "listener");
  ASSERT_EQ(url.extra.size(), 1u);
  EXPECT_EQ(url.extra.front().first, "streamid");

  SrtUrl defaults;
  ASSERT_TRUE(resaitrea::parse_srt_url("srt://example.com:1234", defaults, &error));
  EXPECT_EQ(defaults.mode, "caller");
  EXPECT_EQ(defaults.latency_ms, 120);

  SrtUrl bad;
  EXPECT_FALSE(resaitrea::parse_srt_url("rtmp://example.com:1935", bad, &error));
  EXPECT_FALSE(resaitrea::parse_srt_url("srt://example.com", bad, &error));
  EXPECT_FALSE(resaitrea::parse_srt_url("srt://example.com:0?mode=weird", bad,
                                        &error));
}

TEST(SrtTransport, RejectsWrongModes) {
  SrtSinkConfig sink_config;
  sink_config.url = "srt://127.0.0.1:9000?mode=listener";
  auto sink = std::make_shared<SrtSink>(sink_config);
  std::string error;
  EXPECT_FALSE(sink->start(&error));
  EXPECT_FALSE(error.empty());

  SrtSourceConfig source_config;
  source_config.url = "srt://127.0.0.1:9000?mode=caller";
  SrtSource source(source_config);
  EXPECT_FALSE(source.start(&error));
}

TEST(SrtTransport, SendsPacketsToALocalListener) {
  SrtSourceConfig source_config;
  source_config.url = "srt://127.0.0.1:0?mode=listener&latency=60";

  SrtSource source(source_config);
  std::mutex mutex;
  std::vector<PacketPtr> received;
  source.set_packet_handler([&](const PacketPtr& packet) {
    std::lock_guard<std::mutex> lock(mutex);
    received.push_back(packet);
  });

  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;
  ASSERT_GT(source.port(), 0);

  SrtSinkConfig sink_config;
  sink_config.url =
      "srt://127.0.0.1:" + std::to_string(source.port()) + "?latency=60";
  auto sink = std::make_shared<SrtSink>(sink_config);
  ASSERT_TRUE(sink->start(&error)) << error;
  ASSERT_TRUE(sink->is_connected());

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  const auto packets = make_stream(10);
  for (const auto& packet : packets) {
    hub.publish(packet);
  }

  ASSERT_TRUE(wait_for([&] {
    std::lock_guard<std::mutex> lock(mutex);
    return received.size() >= packets.size();
  }));

  std::lock_guard<std::mutex> lock(mutex);
  ASSERT_EQ(received.size(), packets.size());
  for (std::size_t i = 0; i < packets.size(); ++i) {
    EXPECT_EQ(received[i]->pts(), packets[i]->pts());
    EXPECT_EQ(std::memcmp(received[i]->data(), packets[i]->data(),
                          packets[i]->size()),
              0);
  }
  EXPECT_EQ(source.stats().malformed, 0u);
  EXPECT_GE(source.stats().connections, 1u);

  sink->stop();
  source.stop();
}
