// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/websocket_transport.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ixwebsocket/IXHttpClient.h"
#include "ixwebsocket/IXWebSocket.h"
#include "resaitrea/packet_hub.h"
#include "test_sinks.h"

using resaitrea::EncodedPacket;
using resaitrea::PacketFlagBFrame;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::WebSocketSink;
using resaitrea::WebSocketSinkConfig;
using resaitrea::WebSocketSource;
using resaitrea::WebSocketSourceConfig;
using resaitrea::test::MockSink;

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

std::string ws_url(int port, const std::string& path) {
  return "ws://127.0.0.1:" + std::to_string(port) + path;
}

std::vector<PacketPtr> make_stream(std::size_t count, std::size_t payload_size) {
  std::vector<PacketPtr> packets;
  packets.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::vector<std::uint8_t> payload(payload_size);
    for (std::size_t j = 0; j < payload.size(); ++j) {
      payload[j] = static_cast<std::uint8_t>((i + j) & 0xFF);
    }
    resaitrea::PacketFlags flags = PacketFlagNone;
    if (i == 0) {
      flags = PacketFlagKeyframe;
    } else if (i % 2 == 0) {
      flags = PacketFlagBFrame;
    }
    packets.push_back(EncodedPacket::create(
        0, static_cast<std::int64_t>(i) * 33,
        static_cast<std::int64_t>(i) * 33, flags, std::move(payload)));
  }
  return packets;
}

}  // namespace

TEST(WebSocketTunnel, DeliversPacketsIntactFromSinkToSource) {
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.port = 0;
  source_config.path = "/stream";
  source_config.token = "s3cret";

  WebSocketSource source(source_config);

  std::mutex mutex;
  std::vector<PacketPtr> received;
  source.set_packet_handler([&](const PacketPtr& packet) {
    std::lock_guard<std::mutex> lock(mutex);
    received.push_back(packet);
  });

  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;
  ASSERT_GT(source.port(), 0);

  WebSocketSinkConfig sink_config;
  sink_config.url = ws_url(source.port(), "/stream");
  sink_config.token = "s3cret";
  auto sink = std::make_shared<WebSocketSink>(sink_config);
  ASSERT_TRUE(sink->start(&error)) << error;
  ASSERT_TRUE(sink->wait_connected(std::chrono::seconds(10)));

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  const auto packets = make_stream(24, 512);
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
    EXPECT_EQ(received[i]->dts(), packets[i]->dts());
    EXPECT_EQ(received[i]->stream_index(), packets[i]->stream_index());
    EXPECT_EQ(received[i]->flags(), packets[i]->flags());
    EXPECT_EQ(received[i]->size(), packets[i]->size());
    EXPECT_EQ(std::memcmp(received[i]->data(), packets[i]->data(),
                          packets[i]->size()),
              0);
  }

  EXPECT_EQ(source.stats().connections, 1u);
  EXPECT_EQ(source.stats().malformed, 0u);
  EXPECT_EQ(sink->stats().failed, 0u);

  sink->stop();
  source.stop();
}

// End-to-end shape of the relay: tunnel in, PacketHub fan-out, sink out.
TEST(WebSocketTunnel, RelayChainForwardsThroughASecondHub) {
  WebSocketSource source_config_holder(
      WebSocketSourceConfig{"127.0.0.1", 0, "/stream", "token", "/healthz",
                            resaitrea::wire::kDefaultMaxPayload});

  std::string error;
  ASSERT_TRUE(source_config_holder.start(&error)) << error;

  // Relay-side hub with a recording sink standing in for the real outputs.
  PacketHub relay_hub;
  auto recorder = std::make_shared<MockSink>("recorder");
  ASSERT_TRUE(relay_hub.add_sink(recorder, PacketHub::SinkRole::Primary));

  source_config_holder.set_packet_handler(
      [&relay_hub](const PacketPtr& packet) { relay_hub.publish(packet); });

  WebSocketSinkConfig sink_config;
  sink_config.url = ws_url(source_config_holder.port(), "/stream");
  sink_config.token = "token";
  auto sink = std::make_shared<WebSocketSink>(sink_config);
  ASSERT_TRUE(sink->start(&error)) << error;
  ASSERT_TRUE(sink->wait_connected(std::chrono::seconds(10)));

  PacketHub device_hub;
  ASSERT_TRUE(device_hub.add_sink(sink, PacketHub::SinkRole::Primary));

  const auto packets = make_stream(16, 300);
  for (const auto& packet : packets) {
    device_hub.publish(packet);
  }

  ASSERT_TRUE(wait_for([&] { return recorder->count() >= packets.size(); }));
  const auto delivered = recorder->packets();
  ASSERT_EQ(delivered.size(), packets.size());
  for (std::size_t i = 0; i < packets.size(); ++i) {
    EXPECT_EQ(delivered[i]->pts(), packets[i]->pts());
    EXPECT_EQ(std::memcmp(delivered[i]->data(), packets[i]->data(),
                          packets[i]->size()),
              0);
  }
  EXPECT_EQ(relay_hub.stats().published, packets.size());
  EXPECT_EQ(relay_hub.stats().forwarded, packets.size());

  sink->stop();
  source_config_holder.stop();
}

TEST(WebSocketTunnel, ServesHealthEndpointOnTheSamePort) {
  WebSocketSourceConfig config;
  config.host = "127.0.0.1";
  config.port = 0;
  config.path = "/stream";

  WebSocketSource source(config);
  source.set_health_provider([] { return std::string(R"({"status":"ok"})"); });

  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;

  ix::HttpClient client;
  auto args = std::make_shared<ix::HttpRequestArgs>();
  args->connectTimeout = 5;
  args->transferTimeout = 5;
  const auto response = client.get(
      "http://127.0.0.1:" + std::to_string(source.port()) + "/healthz", args);

  ASSERT_NE(response, nullptr);
  EXPECT_EQ(response->statusCode, 200);
  EXPECT_NE(response->body.find("ok"), std::string::npos);

  source.stop();
}

TEST(WebSocketTunnel, RejectsPublishersWithTheWrongToken) {
  WebSocketSourceConfig config;
  config.host = "127.0.0.1";
  config.port = 0;
  config.path = "/stream";
  config.token = "expected";

  WebSocketSource source(config);
  std::mutex mutex;
  std::size_t received = 0;
  source.set_packet_handler([&](const PacketPtr&) {
    std::lock_guard<std::mutex> lock(mutex);
    ++received;
  });

  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;

  WebSocketSinkConfig sink_config;
  sink_config.url = ws_url(source.port(), "/stream");
  sink_config.token = "wrong";
  sink_config.auto_reconnect = false;
  auto sink = std::make_shared<WebSocketSink>(sink_config);
  ASSERT_TRUE(sink->start(&error)) << error;

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));
  for (const auto& packet : make_stream(4, 64)) {
    hub.publish(packet);
  }

  EXPECT_TRUE(wait_for([&] { return source.stats().rejected >= 1; },
                       std::chrono::seconds(5)));
  {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(received, 0u);
  }
  EXPECT_EQ(source.stats().connections, 0u);

  sink->stop();
  source.stop();
}

TEST(WebSocketTunnel, DropsTheConnectionOnMalformedData) {
  WebSocketSourceConfig config;
  config.host = "127.0.0.1";
  config.port = 0;
  config.path = "/stream";
  config.token = "token";

  WebSocketSource source(config);
  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;

  ix::WebSocket client;
  std::atomic<bool> open{false};
  std::atomic<bool> closed{false};
  client.setUrl(ws_url(source.port(), "/stream") + "?token=token");
  client.disableAutomaticReconnection();
  client.setOnMessageCallback([&](const ix::WebSocketMessagePtr& message) {
    if (message->type == ix::WebSocketMessageType::Open) {
      open.store(true);
    } else if (message->type == ix::WebSocketMessageType::Close) {
      closed.store(true);
    }
  });
  client.start();

  ASSERT_TRUE(wait_for([&] { return open.load(); }));
  // A full header of 0xFF: wrong magic, so the source must reject and close.
  client.sendBinary(std::string(64, '\xFF'));

  EXPECT_TRUE(wait_for([&] { return source.stats().malformed >= 1; }));
  EXPECT_TRUE(wait_for([&] { return closed.load(); }));

  client.stop();
  source.stop();
}

TEST(WebSocketTunnel, SinkRefusesPacketsWhenNotConnected) {
  WebSocketSinkConfig config;
  config.url = ws_url(1, "/stream");  // nothing listens on port 1
  config.auto_reconnect = false;
  auto sink = std::make_shared<WebSocketSink>(config);

  std::string error;
  ASSERT_TRUE(sink->start(&error)) << error;
  EXPECT_FALSE(sink->is_connected());

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));
  hub.publish(EncodedPacket::create(0, 0, 0, PacketFlagKeyframe,
                                    std::vector<std::uint8_t>{1}));

  EXPECT_TRUE(wait_for([&] { return sink->stats().failed >= 1; },
                       std::chrono::seconds(5)));
  sink->stop();
}
