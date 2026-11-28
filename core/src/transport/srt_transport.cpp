// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/srt_transport.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <srt/srt.h>

namespace resaitrea {
namespace {

bool resolve_ipv4(const std::string& host, int port, sockaddr_storage& out,
                  socklen_t& out_len, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  hints.ai_flags = AI_PASSIVE;

  addrinfo* result = nullptr;
  const std::string service = std::to_string(port);
  const char* node = host.empty() ? nullptr : host.c_str();
  const int rc = ::getaddrinfo(node, service.c_str(), &hints, &result);
  if (rc != 0 || result == nullptr) {
    if (error != nullptr) {
      *error = "cannot resolve " + host + ": " + gai_strerror(rc);
    }
    return false;
  }
  std::memcpy(&out, result->ai_addr, result->ai_addrlen);
  out_len = static_cast<socklen_t>(result->ai_addrlen);
  ::freeaddrinfo(result);
  return true;
}

std::string srt_error() {
  const int code = srt_getlasterror(nullptr);
  return std::string(srt_getlasterror_str()) + " (" + std::to_string(code) + ")";
}

int latency_of(const SrtUrl& url) { return url.latency_ms > 0 ? url.latency_ms : 120; }

}  // namespace

bool parse_srt_url(std::string_view url, SrtUrl& out, std::string* error) {
  constexpr std::string_view kScheme = "srt://";
  if (url.substr(0, kScheme.size()) != kScheme) {
    if (error != nullptr) {
      *error = "srt url must start with srt://";
    }
    return false;
  }

  std::string_view rest = url.substr(kScheme.size());
  const auto query_pos = rest.find('?');
  std::string_view authority = rest.substr(0, query_pos);
  const std::string_view query =
      query_pos == std::string_view::npos ? std::string_view{}
                                          : rest.substr(query_pos + 1);

  const auto colon = authority.rfind(':');
  if (colon == std::string_view::npos || colon == 0 || colon + 1 >= authority.size()) {
    if (error != nullptr) {
      *error = "srt url must be srt://host:port";
    }
    return false;
  }
  out.host = std::string(authority.substr(0, colon));
  const std::string port_text(authority.substr(colon + 1));
  char* end = nullptr;
  const long port = std::strtol(port_text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || port < 0 || port > 65535) {
    if (error != nullptr) {
      *error = "invalid srt port: " + port_text;
    }
    return false;
  }
  out.port = static_cast<int>(port);

  std::size_t pos = 0;
  while (pos < query.size()) {
    const auto amp = query.find('&', pos);
    const std::string_view pair =
        query.substr(pos, amp == std::string_view::npos ? std::string_view::npos
                                                        : amp - pos);
    const auto eq = pair.find('=');
    const std::string key(pair.substr(0, eq));
    const std::string value =
        eq == std::string_view::npos ? std::string{} : std::string(pair.substr(eq + 1));

    if (key == "latency") {
      out.latency_ms = std::atoi(value.c_str());
    } else if (key == "mode") {
      out.mode = value;
    } else if (key == "timeout") {
      out.timeout_ms = std::atoi(value.c_str());
    } else if (!key.empty()) {
      out.extra.emplace_back(key, value);
    }

    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1;
  }

  if (out.mode != "caller" && out.mode != "listener") {
    if (error != nullptr) {
      *error = "unsupported srt mode: " + out.mode;
    }
    return false;
  }
  return true;
}

/* ------------------------------- SrtSink ------------------------------ */

struct SrtSink::Impl {
  explicit Impl(SrtSinkConfig cfg) : config(std::move(cfg)) {}

  SrtSinkConfig config;
  SRTSOCKET socket = SRT_INVALID_SOCK;
  std::atomic<bool> connected{false};
  mutable std::mutex mutex;
  std::string error;
};

SrtSink::SrtSink(SrtSinkConfig config)
    : QueuedSink("srt:" + config.url, config.max_queue),
      impl_(std::make_unique<Impl>(std::move(config))) {}

SrtSink::~SrtSink() { stop(); }

const std::string& SrtSink::url() const { return impl_->config.url; }

bool SrtSink::is_connected() const { return impl_->connected.load(); }

std::string SrtSink::last_error() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->error;
}

bool SrtSink::start(std::string* error) {
  if (impl_->connected.load()) {
    return true;
  }

  SrtUrl parsed;
  std::string parse_error;
  if (!parse_srt_url(impl_->config.url, parsed, &parse_error)) {
    if (error != nullptr) {
      *error = parse_error;
    }
    return false;
  }
  if (parsed.mode != "caller") {
    if (error != nullptr) {
      *error = "srt sink must use mode=caller";
    }
    return false;
  }

  sockaddr_storage address{};
  socklen_t address_len = 0;
  std::string resolve_error;
  if (!resolve_ipv4(parsed.host, parsed.port, address, address_len,
                    &resolve_error)) {
    if (error != nullptr) {
      *error = resolve_error;
    }
    return false;
  }

  srt_startup();
  const SRTSOCKET socket = srt_create_socket();
  if (socket == SRT_INVALID_SOCK) {
    if (error != nullptr) {
      *error = "srt_socket failed: " + srt_error();
    }
    srt_cleanup();
    return false;
  }

  SRT_TRANSTYPE transtype = SRTT_LIVE;
  srt_setsockflag(socket, SRTO_TRANSTYPE, &transtype, sizeof(transtype));
  int latency = latency_of(parsed);
  srt_setsockflag(socket, SRTO_LATENCY, &latency, sizeof(latency));
  int send_timeout = impl_->config.send_timeout_ms;
  srt_setsockflag(socket, SRTO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
  for (const auto& [key, value] : parsed.extra) {
    if (key == "streamid") {
      srt_setsockflag(socket, SRTO_STREAMID, value.c_str(),
                      static_cast<int>(value.size()));
    }
  }

  const int rc = srt_connect(socket, reinterpret_cast<sockaddr*>(&address),
                             address_len);
  if (rc == SRT_ERROR) {
    const std::string message = "srt_connect failed: " + srt_error();
    srt_close(socket);
    srt_cleanup();
    if (error != nullptr) {
      *error = message;
    }
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->error = message;
    }
    return false;
  }

  impl_->socket = socket;
  impl_->connected.store(true);
  start_worker();
  return true;
}

void SrtSink::stop() {
  stop_worker();
  if (impl_->socket != SRT_INVALID_SOCK) {
    srt_close(impl_->socket);
    impl_->socket = SRT_INVALID_SOCK;
    srt_cleanup();
  }
  impl_->connected.store(false);
}

bool SrtSink::send_one(const PacketPtr& packet) {
  if (!impl_->connected.load() || impl_->socket == SRT_INVALID_SOCK) {
    return false;
  }
  auto bytes = wire::encode_packet(*packet, impl_->config.limits);
  if (bytes.empty() && packet->size() != 0) {
    return false;
  }
  const int sent = srt_sendmsg(impl_->socket,
                               reinterpret_cast<const char*>(bytes.data()),
                               static_cast<int>(bytes.size()), -1, false);
  if (sent < 0) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->error = "srt_sendmsg failed: " + srt_error();
    return false;
  }
  return static_cast<std::size_t>(sent) == bytes.size();
}

/* ------------------------------ SrtSource ----------------------------- */

struct SrtSource::Impl {
  explicit Impl(SrtSourceConfig cfg) : config(std::move(cfg)) {}

  SrtSourceConfig config;
  SRTSOCKET listener = SRT_INVALID_SOCK;
  SRTSOCKET connection = SRT_INVALID_SOCK;
  std::thread thread;
  std::atomic<bool> running{false};
  mutable std::mutex mutex;
  PacketHandler handler;
  std::atomic<std::uint64_t> connections{0};
  std::atomic<std::uint64_t> packets{0};
  std::atomic<std::uint64_t> control_frames{0};
  std::atomic<std::uint64_t> malformed{0};
  std::atomic<std::uint64_t> bytes{0};
  int bound_port = 0;

  void read_loop(SRTSOCKET socket);
  void accept_loop();
};

void SrtSource::Impl::read_loop(SRTSOCKET socket) {
  int recv_timeout = 200;
  srt_setsockflag(socket, SRTO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout));

  wire::FrameReader reader{wire::Limits{config.max_payload}};
  std::vector<char> buffer(64 * 1024);
  wire::Frame frame;

  while (running.load()) {
    const int received = srt_recvmsg(socket, buffer.data(),
                                     static_cast<int>(buffer.size()));
    if (received <= 0) {
      if (received < 0) {
        const int code = srt_getlasterror(nullptr);
        if (code == SRT_EASYNCRCV || code == SRT_ETIMEOUT) {
          continue;
        }
      }
      break;
    }
    bytes.fetch_add(static_cast<std::uint64_t>(received));
    reader.append(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                  static_cast<std::size_t>(received));

    for (;;) {
      PacketHandler current;
      {
        std::lock_guard<std::mutex> lock(mutex);
        current = handler;
      }
      const wire::Status status = reader.next(frame);
      if (status == wire::Status::NeedMoreData) {
        break;
      }
      if (status == wire::Status::Malformed) {
        malformed.fetch_add(1);
        reader.reset();
        break;
      }
      if (frame.is_packet()) {
        packets.fetch_add(1);
        if (current) {
          current(frame.to_packet());
        }
      } else {
        control_frames.fetch_add(1);
      }
    }
  }
}

void SrtSource::Impl::accept_loop() {
  while (running.load()) {
    sockaddr_storage peer{};
    int peer_len = sizeof(peer);
    const SRTSOCKET socket = srt_accept(listener,
                                        reinterpret_cast<sockaddr*>(&peer),
                                        &peer_len);
    if (socket == SRT_INVALID_SOCK) {
      const int code = srt_getlasterror(nullptr);
      if (code == SRT_EASYNCRCV || code == SRT_ETIMEOUT) {
        continue;
      }
      break;
    }

    connections.fetch_add(1);
    {
      std::lock_guard<std::mutex> lock(mutex);
      connection = socket;
    }
    read_loop(socket);
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (connection == socket) {
        connection = SRT_INVALID_SOCK;
      }
    }
    srt_close(socket);
  }
}

SrtSource::SrtSource(SrtSourceConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

SrtSource::~SrtSource() { stop(); }

void SrtSource::set_packet_handler(PacketHandler handler) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->handler = std::move(handler);
}

int SrtSource::port() const { return impl_->bound_port; }

bool SrtSource::start(std::string* error) {
  if (impl_->running.load()) {
    return true;
  }

  SrtUrl parsed;
  std::string parse_error;
  if (!parse_srt_url(impl_->config.url, parsed, &parse_error)) {
    if (error != nullptr) {
      *error = parse_error;
    }
    return false;
  }
  if (parsed.mode != "listener") {
    if (error != nullptr) {
      *error = "srt source must use mode=listener";
    }
    return false;
  }

  sockaddr_storage address{};
  socklen_t address_len = 0;
  std::string resolve_error;
  if (!resolve_ipv4(parsed.host, parsed.port, address, address_len,
                    &resolve_error)) {
    if (error != nullptr) {
      *error = resolve_error;
    }
    return false;
  }

  srt_startup();
  const SRTSOCKET listener = srt_create_socket();
  if (listener == SRT_INVALID_SOCK) {
    if (error != nullptr) {
      *error = "srt_socket failed: " + srt_error();
    }
    srt_cleanup();
    return false;
  }

  SRT_TRANSTYPE transtype = SRTT_LIVE;
  srt_setsockflag(listener, SRTO_TRANSTYPE, &transtype, sizeof(transtype));
  int latency = latency_of(parsed);
  srt_setsockflag(listener, SRTO_LATENCY, &latency, sizeof(latency));
  int recv_timeout = 200;
  srt_setsockflag(listener, SRTO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout));

  if (srt_bind(listener, reinterpret_cast<sockaddr*>(&address), address_len) ==
      SRT_ERROR) {
    const std::string message = "srt_bind failed: " + srt_error();
    srt_close(listener);
    srt_cleanup();
    if (error != nullptr) {
      *error = message;
    }
    return false;
  }
  if (srt_listen(listener, 1) == SRT_ERROR) {
    const std::string message = "srt_listen failed: " + srt_error();
    srt_close(listener);
    srt_cleanup();
    if (error != nullptr) {
      *error = message;
    }
    return false;
  }

  sockaddr_storage bound{};
  int bound_len = sizeof(bound);
  if (srt_getsockname(listener, reinterpret_cast<sockaddr*>(&bound), &bound_len) ==
      0) {
    const auto* in = reinterpret_cast<const sockaddr_in*>(&bound);
    impl_->bound_port = ntohs(in->sin_port);
  } else {
    impl_->bound_port = parsed.port;
  }

  impl_->listener = listener;
  impl_->running.store(true);
  impl_->thread = std::thread([this] { impl_->accept_loop(); });
  return true;
}

void SrtSource::stop() {
  if (!impl_->running.exchange(false)) {
    return;
  }
  // The accept/read loops poll with a short receive timeout, so joining is
  // bounded; closing their sockets from this thread would race with srt calls.
  if (impl_->thread.joinable()) {
    impl_->thread.join();
  }
  if (impl_->listener != SRT_INVALID_SOCK) {
    srt_close(impl_->listener);
    impl_->listener = SRT_INVALID_SOCK;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->connection = SRT_INVALID_SOCK;
  }
  srt_cleanup();
}

SrtSourceStats SrtSource::stats() const {
  SrtSourceStats out;
  out.connections = impl_->connections.load();
  out.packets = impl_->packets.load();
  out.control_frames = impl_->control_frames.load();
  out.malformed = impl_->malformed.load();
  out.bytes = impl_->bytes.load();
  return out;
}

}  // namespace resaitrea
