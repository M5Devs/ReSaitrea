// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

// Verifies that a build compiled with a TLS backend actually terminates and
// speaks wss://: the sink connects through a real handshake, and the source
// decodes the packets that arrive over it. Builds without TLS assert the
// opposite (the sink refuses wss:// with a clear message), so the suite never
// silently passes on a TLS-less build.

#include "resaitrea/websocket_transport.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "resaitrea/c_api.h"
#include "resaitrea/packet_hub.h"
#include "test_sinks.h"

using resaitrea::EncodedPacket;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::WebSocketSink;
using resaitrea::WebSocketSinkConfig;
using resaitrea::WebSocketSource;
using resaitrea::WebSocketSourceConfig;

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

std::string cert_path() {
  return std::string(RESAITREA_TEST_DATA_DIR) + "/tls/test-cert.pem";
}

std::string key_path() {
  return std::string(RESAITREA_TEST_DATA_DIR) + "/tls/test-key.pem";
}

std::vector<PacketPtr> make_packets(std::size_t count) {
  std::vector<PacketPtr> packets;
  packets.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::vector<std::uint8_t> payload(128 + i, 0);
    for (std::size_t j = 0; j < payload.size(); ++j) {
      payload[j] = static_cast<std::uint8_t>((i * 31 + j) & 0xFF);
    }
    packets.push_back(EncodedPacket::create(
        0, static_cast<std::int64_t>(i) * 40, static_cast<std::int64_t>(i) * 40,
        i == 0 ? PacketFlagKeyframe : PacketFlagNone, std::move(payload)));
  }
  return packets;
}

}  // namespace

TEST(WebSocketTls, CapabilityReportsTheCompiledBackend) {
#if defined(IXWEBSOCKET_USE_TLS)
  EXPECT_TRUE(resaitrea::websocket_tls_supported());
  EXPECT_EQ(1, rs_websocket_tls_supported());
#else
  EXPECT_FALSE(resaitrea::websocket_tls_supported());
  EXPECT_EQ(0, rs_websocket_tls_supported());
#endif
}

TEST(WebSocketTls, WssLoopbackCarriesPacketsThroughARealHandshake) {
#if !defined(IXWEBSOCKET_USE_TLS)
  GTEST_SKIP() << "this build has no TLS backend; see WebSocketTls.PlainBuildRefusesWss";
#else
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.port = 0;
  source_config.path = "/stream";
  source_config.token = "tls-token";
  source_config.tls_cert_file = cert_path();
  source_config.tls_key_file = key_path();

  WebSocketSource source(std::move(source_config));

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
  sink_config.url =
      "wss://localhost:" + std::to_string(source.port()) + "/stream";
  sink_config.token = "tls-token";
  sink_config.max_queue = 64;
  sink_config.tls_ca_file = cert_path();  // the self-signed cert is its own CA

  PacketHub hub;
  auto sink = std::make_shared<WebSocketSink>(sink_config);
  ASSERT_TRUE(sink->start(&error)) << error;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  // The sink only reports "connected" after the TLS handshake completes.
  ASSERT_TRUE(sink->wait_connected(std::chrono::seconds(10)))
      << "wss:// handshake failed: " << sink->last_error();
  EXPECT_TRUE(sink->is_connected());

  const auto packets = make_packets(5);
  for (const auto& packet : packets) {
    EXPECT_EQ(1u, hub.publish(packet).forwarded);
  }

  ASSERT_TRUE(wait_for([&] {
    std::lock_guard<std::mutex> lock(mutex);
    return received.size() >= packets.size();
  })) << "received " << received.size() << " packets";

  std::lock_guard<std::mutex> lock(mutex);
  ASSERT_EQ(packets.size(), received.size());
  for (std::size_t i = 0; i < packets.size(); ++i) {
    EXPECT_EQ(packets[i]->payload().size(), received[i]->payload().size());
    EXPECT_EQ(0, std::memcmp(packets[i]->data(), received[i]->data(),
                             packets[i]->size()));
    EXPECT_EQ(packets[i]->flags(), received[i]->flags());
    EXPECT_EQ(packets[i]->pts(), received[i]->pts());
  }

  sink->stop();
  source.stop();
#endif
}

TEST(WebSocketTls, UntrustedCertificateIsRejected) {
#if !defined(IXWEBSOCKET_USE_TLS)
  GTEST_SKIP() << "this build has no TLS backend";
#else
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.port = 0;
  source_config.path = "/stream";
  source_config.tls_cert_file = cert_path();
  source_config.tls_key_file = key_path();

  WebSocketSource source(std::move(source_config));
  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;

  WebSocketSinkConfig sink_config;
  sink_config.url =
      "wss://localhost:" + std::to_string(source.port()) + "/stream";
  sink_config.auto_reconnect = false;
  // No CA pinned and the certificate is self-signed, so the handshake must fail.
  WebSocketSink sink(sink_config);
  ASSERT_TRUE(sink.start(&error)) << error;
  EXPECT_FALSE(sink.wait_connected(std::chrono::milliseconds(1500)));
  EXPECT_FALSE(sink.is_connected());
  sink.stop();
  source.stop();
#endif
}

TEST(WebSocketTls, InsecureOptInConnectsWithoutTrustingTheCa) {
#if !defined(IXWEBSOCKET_USE_TLS)
  GTEST_SKIP() << "this build has no TLS backend";
#else
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.port = 0;
  source_config.path = "/stream";
  source_config.tls_cert_file = cert_path();
  source_config.tls_key_file = key_path();

  WebSocketSource source(std::move(source_config));
  std::string error;
  ASSERT_TRUE(source.start(&error)) << error;

  WebSocketSinkConfig sink_config;
  sink_config.url =
      "wss://localhost:" + std::to_string(source.port()) + "/stream";
  sink_config.tls_insecure_skip_verify = true;
  WebSocketSink sink(sink_config);
  ASSERT_TRUE(sink.start(&error)) << error;
  EXPECT_TRUE(sink.wait_connected(std::chrono::seconds(10))) << sink.last_error();
  sink.stop();
  source.stop();
#endif
}

TEST(WebSocketTls, PlainBuildRefusesWssWithAnActionableError) {
#if defined(IXWEBSOCKET_USE_TLS)
  GTEST_SKIP() << "this build has TLS, so wss:// is accepted";
#else
  WebSocketSinkConfig sink_config;
  sink_config.url = "wss://relay.example.com/stream";
  sink_config.auto_reconnect = false;
  WebSocketSink sink(sink_config);
  std::string error;
  EXPECT_FALSE(sink.start(&error));
  EXPECT_NE(std::string::npos, error.find("wss:// requires a TLS-enabled build"))
      << error;
  // A refused start must leave the sink startable again.
  EXPECT_FALSE(sink.start(&error));
#endif
}

TEST(WebSocketTls, TlsListenerIsRefusedByPlainBuilds) {
#if defined(IXWEBSOCKET_USE_TLS)
  GTEST_SKIP() << "this build can terminate TLS";
#else
  WebSocketSourceConfig source_config;
  source_config.host = "127.0.0.1";
  source_config.tls_cert_file = cert_path();
  source_config.tls_key_file = key_path();
  WebSocketSource source(std::move(source_config));
  std::string error;
  EXPECT_FALSE(source.start(&error));
  EXPECT_NE(std::string::npos, error.find("no TLS backend")) << error;
#endif
}
