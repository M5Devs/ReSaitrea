// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/websocket_transport.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "ixwebsocket/IXHttpServer.h"
#include "ixwebsocket/IXSocketTLSOptions.h"

namespace resaitrea {
namespace {

std::string path_of(const std::string& uri) {
  const auto pos = uri.find('?');
  return pos == std::string::npos ? uri : uri.substr(0, pos);
}

std::string query_param(const std::string& uri, const std::string& key) {
  const auto question = uri.find('?');
  if (question == std::string::npos) {
    return {};
  }
  std::string_view query(uri.data() + question + 1, uri.size() - question - 1);
  const std::string needle = key + "=";
  std::size_t pos = 0;
  while (pos < query.size()) {
    const auto end = query.find('&', pos);
    const std::string_view pair =
        query.substr(pos, end == std::string_view::npos ? std::string_view::npos
                                                        : end - pos);
    if (pair.substr(0, needle.size()) == needle) {
      return std::string(pair.substr(needle.size()));
    }
    if (end == std::string_view::npos) {
      break;
    }
    pos = end + 1;
  }
  return {};
}

}  // namespace

struct WebSocketSource::Impl {
  explicit Impl(WebSocketSourceConfig cfg) : config(std::move(cfg)) {}

  WebSocketSourceConfig config;
  std::unique_ptr<ix::HttpServer> server;
  mutable std::mutex mutex;
  std::unordered_map<std::string, wire::FrameReader> readers;
  PacketHandler handler;
  HealthProvider health;
  std::atomic<std::uint64_t> connections{0};
  std::atomic<std::uint64_t> rejected{0};
  std::atomic<std::uint64_t> packets{0};
  std::atomic<std::uint64_t> control_frames{0};
  std::atomic<std::uint64_t> malformed{0};
  std::atomic<std::uint64_t> bytes{0};
  std::atomic<std::uint64_t> http_requests{0};

  bool authorized(const ix::WebSocketOpenInfo& open) const {
    if (!config.token.empty()) {
      std::string token = query_param(open.uri, "token");
      if (token.empty()) {
        const auto it = open.headers.find("X-Resaitrea-Token");
        if (it != open.headers.end()) {
          token = it->second;
        }
      }
      if (token != config.token) {
        return false;
      }
    }
    if (!config.path.empty() && path_of(open.uri) != config.path) {
      return false;
    }
    return true;
  }

  void handle_binary(const std::string& id, const std::string& data,
                     ix::WebSocket& socket) {
    bytes.fetch_add(data.size(), std::memory_order_relaxed);

    wire::Frame frame;
    {
      std::lock_guard<std::mutex> lock(mutex);
      auto it = readers.find(id);
      if (it == readers.end()) {
        return;
      }
      it->second.append(reinterpret_cast<const std::uint8_t*>(data.data()),
                        data.size());
    }

    for (;;) {
      wire::Status status = wire::Status::NeedMoreData;
      PacketHandler current;
      {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = readers.find(id);
        if (it == readers.end()) {
          return;
        }
        status = it->second.next(frame);
        current = handler;
      }

      if (status == wire::Status::NeedMoreData) {
        return;
      }
      if (status == wire::Status::Malformed) {
        malformed.fetch_add(1, std::memory_order_relaxed);
        {
          std::lock_guard<std::mutex> lock(mutex);
          auto it = readers.find(id);
          if (it != readers.end()) {
            it->second.reset();
          }
        }
        socket.close();
        return;
      }

      if (frame.is_packet()) {
        packets.fetch_add(1, std::memory_order_relaxed);
        if (current) {
          current(frame.to_packet());
        }
      } else {
        control_frames.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
};

WebSocketSource::WebSocketSource(WebSocketSourceConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

WebSocketSource::~WebSocketSource() { stop(); }

void WebSocketSource::set_packet_handler(PacketHandler handler) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->handler = std::move(handler);
}

void WebSocketSource::set_health_provider(HealthProvider provider) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->health = std::move(provider);
}

bool WebSocketSource::start(std::string* error) {
  if (impl_->server) {
    return true;
  }

  const bool wants_tls = !impl_->config.tls_cert_file.empty() &&
                         !impl_->config.tls_key_file.empty();
#if !defined(IXWEBSOCKET_USE_TLS)
  if (wants_tls) {
    if (error != nullptr) {
      *error = "TLS listener requested but this build has no TLS backend";
    }
    return false;
  }
#else
  if (wants_tls) {
    ix::SocketTLSOptions tls;
    tls.tls = true;
    tls.certFile = impl_->config.tls_cert_file;
    tls.keyFile = impl_->config.tls_key_file;
    // IXWebSocket's server mode verifies client certificates by default and
    // rejects handshakes without one ("peer did not return a certificate").
    // A plain wss:// listener (the Render/cloud relay) has no client auth, so
    // peer verification is switched off unless a CA is supplied for mTLS.
    tls.caFile = impl_->config.tls_ca_file.empty() ? "NONE"
                                                   : impl_->config.tls_ca_file;
    if (!tls.isValid()) {
      if (error != nullptr) {
        *error = "invalid TLS configuration: " + tls.getErrorMsg();
      }
      return false;
    }
    impl_->server = std::make_unique<ix::HttpServer>(impl_->config.port,
                                                    impl_->config.host);
    impl_->server->setTLSOptions(tls);
  }
#endif
  if (!impl_->server) {
    impl_->server = std::make_unique<ix::HttpServer>(impl_->config.port,
                                                    impl_->config.host);
  }
  impl_->server->setMaxMessageSize(impl_->config.max_payload + wire::kHeaderSize);

  impl_->server->setOnConnectionCallback(
      [this](ix::HttpRequestPtr request,
             std::shared_ptr<ix::ConnectionState>) -> ix::HttpResponsePtr {
        impl_->http_requests.fetch_add(1, std::memory_order_relaxed);
        const std::string path = path_of(request->uri);

        ix::WebSocketHttpHeaders headers;
        headers["Cache-Control"] = "no-store";

        if (path == impl_->config.health_path || path == "/") {
          HealthProvider provider;
          {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            provider = impl_->health;
          }
          std::string body;
          if (provider) {
            body = provider();
          }
          if (body.empty()) {
            body = R"({"status":"ok"})";
          }
          headers["Content-Type"] = "application/json";
          return std::make_shared<ix::HttpResponse>(
              200, "OK", ix::HttpErrorCode::Ok, headers, body);
        }

        headers["Content-Type"] = "text/plain";
        return std::make_shared<ix::HttpResponse>(
            404, "Not Found", ix::HttpErrorCode::Ok, headers, "not found\n");
      });

  impl_->server->setOnClientMessageCallback(
      [this](const std::shared_ptr<ix::ConnectionState>& state,
             ix::WebSocket& socket, const ix::WebSocketMessagePtr& message) {
        const std::string id = state->getId();
        switch (message->type) {
          case ix::WebSocketMessageType::Open: {
            if (!impl_->authorized(message->openInfo)) {
              impl_->rejected.fetch_add(1, std::memory_order_relaxed);
              socket.close();
              return;
            }
            {
              std::lock_guard<std::mutex> lock(impl_->mutex);
              impl_->readers.erase(id);
              impl_->readers.emplace(id, wire::FrameReader{});
            }
            impl_->connections.fetch_add(1, std::memory_order_relaxed);
            return;
          }
          case ix::WebSocketMessageType::Message: {
            if (!message->binary) {
              // Text frames are not part of the tunnel protocol.
              impl_->malformed.fetch_add(1, std::memory_order_relaxed);
              socket.close();
              return;
            }
            impl_->handle_binary(id, message->str, socket);
            return;
          }
          case ix::WebSocketMessageType::Close: {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->readers.erase(id);
            return;
          }
          default:
            return;
        }
      });

  const auto listen_result = impl_->server->listen();
  if (!listen_result.first) {
    if (error != nullptr) {
      *error = listen_result.second.empty() ? "listen failed" : listen_result.second;
    }
    impl_->server.reset();
    return false;
  }
  impl_->server->start();
  return true;
}

void WebSocketSource::stop() {
  if (impl_->server) {
    impl_->server->stop();
    impl_->server.reset();
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->readers.clear();
}

int WebSocketSource::port() const {
  return impl_->server ? impl_->server->getPort() : impl_->config.port;
}

WebSocketSourceStats WebSocketSource::stats() const {
  WebSocketSourceStats out;
  out.connections = impl_->connections.load();
  out.rejected = impl_->rejected.load();
  out.packets = impl_->packets.load();
  out.control_frames = impl_->control_frames.load();
  out.malformed = impl_->malformed.load();
  out.bytes = impl_->bytes.load();
  out.http_requests = impl_->http_requests.load();
  return out;
}

}  // namespace resaitrea
