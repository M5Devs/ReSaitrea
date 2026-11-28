// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

// The C ABI is what the Android/JNI layer and the OBS plugin drive, so the
// tunnel path (hub + built-in WebSocketSink) is tested through the C header
// only: no C++ types leak into the test.

#include "resaitrea/c_api.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "resaitrea/websocket_transport.h"

namespace {

using resaitrea::PacketPtr;
using resaitrea::WebSocketSource;
using resaitrea::WebSocketSourceConfig;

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

// Owns the strings a rs_ws_sink_config points at: the C struct only borrows
// them, so they must outlive every call that reads it.
struct WsSinkConfig {
  explicit WsSinkConfig(std::string url_value, std::string token_value = {})
      : url(std::move(url_value)), token(std::move(token_value)) {
    value.struct_size = sizeof(rs_ws_sink_config);
    value.url = url.c_str();
    value.token = token.empty() ? nullptr : token.c_str();
  }

  std::string url;
  std::string token;
  rs_ws_sink_config value{};
};

}  // namespace

TEST(CApiTunnel, AttachesTheBuiltInWebSocketSink) {
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.port = 0;
  source_config.path = "/stream";
  source_config.token = "t0ken";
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

  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  const std::string url =
      "ws://127.0.0.1:" + std::to_string(source.port()) + "/stream";
  const WsSinkConfig config(url, "t0ken");
  rs_sink* sink = nullptr;
  const rs_status attach =
      rs_hub_add_websocket_sink(hub, &config.value, RS_SINK_PRIMARY, &sink);
  ASSERT_EQ(attach, RS_OK) << rs_hub_last_error(hub);
  ASSERT_NE(sink, nullptr);

  // Primary role is visible to the caller and the sink is counted.
  EXPECT_EQ(rs_hub_sink_count(hub), 1u);
  rs_sink_stats sink_stats{};
  sink_stats.struct_size = sizeof(rs_sink_stats);
  ASSERT_EQ(rs_hub_get_sink_stats(hub, sink, &sink_stats), RS_OK);
  EXPECT_EQ(sink_stats.role, RS_SINK_PRIMARY);

  // Wait for the socket to come up before publishing.
  rs_ws_stats ws{};
  ws.struct_size = sizeof(rs_ws_stats);
  ASSERT_TRUE(wait_for([&] {
    return rs_hub_get_ws_stats(hub, sink, &ws) == RS_OK && ws.connected == 1;
  })) << "websocket never connected; last error: " << rs_hub_last_error(hub);

  constexpr int kPackets = 16;
  for (int i = 0; i < kPackets; ++i) {
    std::vector<std::uint8_t> payload(64, static_cast<std::uint8_t>(i));
    rs_packet* packet = rs_packet_create(
        payload.data(), payload.size(), 0, i * 33, i * 33,
        i == 0 ? RS_PACKET_FLAG_KEYFRAME : RS_PACKET_FLAG_NONE, RS_MEDIA_VIDEO);
    ASSERT_NE(packet, nullptr);
    ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
    rs_packet_release(packet);
  }

  ASSERT_TRUE(wait_for([&] {
    std::lock_guard<std::mutex> lock(mutex);
    return received.size() >= static_cast<std::size_t>(kPackets);
  }));

  {
    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(received.size(), static_cast<std::size_t>(kPackets));
    for (int i = 0; i < kPackets; ++i) {
      EXPECT_EQ(received[static_cast<std::size_t>(i)]->pts(),
                static_cast<std::int64_t>(i) * 33);
      EXPECT_EQ(received[static_cast<std::size_t>(i)]->data()[0],
                static_cast<std::uint8_t>(i));
    }
  }

  EXPECT_EQ(rs_hub_get_ws_stats(hub, sink, &ws), RS_OK);
  EXPECT_GE(ws.sent, static_cast<std::uint64_t>(kPackets));
  EXPECT_EQ(ws.failed, 0u);

  // The sink handle belongs to the hub; detaching is what stops the transport.
  EXPECT_EQ(rs_hub_remove_sink(hub, sink), RS_OK);
  EXPECT_EQ(rs_hub_sink_count(hub), 0u);

  rs_hub_destroy(hub);
  source.stop();
}

TEST(CApiTunnel, RejectsInvalidConfigurations) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  rs_ws_sink_config config{};
  config.struct_size = sizeof(rs_ws_sink_config);
  config.url = "";
  EXPECT_EQ(rs_hub_add_websocket_sink(hub, &config, RS_SINK_PRIMARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_add_websocket_sink(hub, nullptr, RS_SINK_PRIMARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);

  // A ws:// URL is accepted structurally; a wss:// URL on a build without TLS
  // must be refused with a transport error instead of hanging.
  config.url = "wss://127.0.0.1:9/stream";
  rs_sink* sink = nullptr;
  const rs_status status =
      rs_hub_add_websocket_sink(hub, &config, RS_SINK_SECONDARY, &sink);
#if defined(IXWEBSOCKET_USE_TLS)
  EXPECT_TRUE(status == RS_OK || status == RS_ERR_TRANSPORT);
#else
  EXPECT_EQ(status, RS_ERR_TRANSPORT);
  EXPECT_NE(std::string(rs_hub_last_error(hub)).find("TLS"), std::string::npos);
#endif

  // A callback sink has no transport statistics.
  struct State {
    int delivered = 0;
  } state{};
  rs_sink_callbacks callbacks{};
  callbacks.struct_size = sizeof(rs_sink_callbacks);
  callbacks.deliver = [](void* user_data, const rs_packet*) {
    static_cast<State*>(user_data)->delivered++;
    return 0;
  };
  callbacks.user_data = &state;
  rs_sink* callback_sink = nullptr;
  ASSERT_EQ(rs_hub_add_sink(hub, &callbacks, RS_SINK_SECONDARY, &callback_sink),
            RS_OK);
  rs_ws_stats ws{};
  ws.struct_size = sizeof(rs_ws_stats);
  EXPECT_EQ(rs_hub_get_ws_stats(hub, callback_sink, &ws), RS_ERR_UNSUPPORTED);

  rs_hub_destroy(hub);
}
