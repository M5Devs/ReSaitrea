// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/websocket_transport.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

#include "ixwebsocket/IXSocketTLSOptions.h"
#include "ixwebsocket/IXWebSocket.h"

namespace resaitrea {
namespace {

std::string with_token(const std::string& url, const std::string& token) {
  if (token.empty()) {
    return url;
  }
  const std::string separator = url.find('?') == std::string::npos ? "?" : "&";
  return url + separator + "token=" + token;
}

ix::SocketTLSOptions tls_options_of(const WebSocketSinkConfig& config) {
  ix::SocketTLSOptions options;
#if defined(IXWEBSOCKET_USE_TLS)
  options.tls = config.url.rfind("wss://", 0) == 0;
  if (!config.tls_ca_file.empty()) {
    options.caFile = config.tls_ca_file;
  }
  if (!config.tls_client_cert_file.empty()) {
    options.certFile = config.tls_client_cert_file;
  }
  if (!config.tls_client_key_file.empty()) {
    options.keyFile = config.tls_client_key_file;
  }
  if (config.tls_insecure_skip_verify) {
    // Only reachable through an explicit opt-in; never set by the app UI.
    // "NONE" is IXWebSocket's "do not verify the peer" CA setting; the
    // hostname flag on its own still rejects an untrusted chain.
    options.caFile = "NONE";
    options.disable_hostname_validation = true;
  }
#else
  (void)config;
#endif
  return options;
}

}  // namespace

bool websocket_tls_supported() noexcept {
#if defined(IXWEBSOCKET_USE_TLS)
  return true;
#else
  return false;
#endif
}

struct WebSocketSink::Impl {
  explicit Impl(WebSocketSinkConfig cfg) : config(std::move(cfg)) {}

  WebSocketSinkConfig config;
  ix::WebSocket socket;
  std::atomic<bool> connected{false};
  std::atomic<bool> started{false};
  mutable std::mutex mutex;
  std::condition_variable connected_cv;
  std::string last_error;
};

WebSocketSink::WebSocketSink(WebSocketSinkConfig config)
    : QueuedSink("websocket:" + config.url, config.max_queue),
      impl_(std::make_unique<Impl>(std::move(config))) {}

WebSocketSink::~WebSocketSink() { stop(); }

bool WebSocketSink::start(std::string* error) {
  if (impl_->started.exchange(true)) {
    return true;
  }

  // A failed start must leave the sink startable again.
  const auto fail = [this, error](std::string message) {
    impl_->started.store(false);
    if (error != nullptr) {
      *error = std::move(message);
    }
    return false;
  };

  if (impl_->config.url.empty()) {
    return fail("websocket sink requires a url");
  }
#if !defined(IXWEBSOCKET_USE_TLS)
  // The URL is otherwise accepted and only fails deep inside the handshake.
  if (impl_->config.url.rfind("wss://", 0) == 0) {
    return fail(
        "wss:// requires a TLS-enabled build; this build has IXWebSocket "
        "without a TLS backend, so use ws:// or rebuild with "
        "-DRESAITREA_WEBSOCKET_TLS=ON");
  }
#else
  if (impl_->config.url.rfind("wss://", 0) == 0) {
    const auto options = tls_options_of(impl_->config);
    if (!options.isValid()) {
      return fail("invalid TLS options: check the CA/certificate paths (" +
                  options.caFile + ")");
    }
    impl_->socket.setTLSOptions(options);
  }
#endif

  impl_->socket.setUrl(with_token(impl_->config.url, impl_->config.token));
  if (impl_->config.auto_reconnect) {
    impl_->socket.enableAutomaticReconnection();
  } else {
    impl_->socket.disableAutomaticReconnection();
  }
  impl_->socket.setMinWaitBetweenReconnectionRetries(
      static_cast<std::uint32_t>(impl_->config.reconnect_min_wait_ms));
  impl_->socket.setPingInterval(impl_->config.ping_interval_seconds);
  if (!impl_->config.per_message_deflate) {
    impl_->socket.disablePerMessageDeflate();
  }

  impl_->socket.setOnMessageCallback(
      [this](const ix::WebSocketMessagePtr& message) {
        switch (message->type) {
          case ix::WebSocketMessageType::Open: {
            {
              std::lock_guard<std::mutex> lock(impl_->mutex);
              impl_->last_error.clear();
            }
            impl_->connected.store(true);
            impl_->connected_cv.notify_all();
            break;
          }
          case ix::WebSocketMessageType::Close:
          case ix::WebSocketMessageType::Error: {
            {
              std::lock_guard<std::mutex> lock(impl_->mutex);
              if (!message->errorInfo.reason.empty()) {
                impl_->last_error = message->errorInfo.reason;
              }
            }
            impl_->connected.store(false);
            impl_->connected_cv.notify_all();
            break;
          }
          default:
            break;
        }
      });

  impl_->socket.start();
  start_worker();
  return true;
}

void WebSocketSink::stop() {
  stop_worker();
  if (impl_->started.exchange(false)) {
    impl_->connected.store(false);
    impl_->socket.stop();
  }
}

bool WebSocketSink::wait_connected(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(impl_->mutex);
  return impl_->connected_cv.wait_for(
      lock, timeout, [this] { return impl_->connected.load(); });
}

bool WebSocketSink::is_connected() const { return impl_->connected.load(); }

const std::string& WebSocketSink::url() const { return impl_->config.url; }

std::string WebSocketSink::last_error() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->last_error;
}

bool WebSocketSink::send_one(const PacketPtr& packet) {
  if (!impl_->connected.load()) {
    return false;
  }
  auto bytes = wire::encode_packet(*packet, impl_->config.limits);
  if (bytes.empty() && packet->size() != 0) {
    return false;  // payload exceeded the negotiated limit
  }
  const std::string payload(reinterpret_cast<const char*>(bytes.data()),
                            bytes.size());
  return impl_->socket.sendBinary(payload).success;
}

}  // namespace resaitrea
