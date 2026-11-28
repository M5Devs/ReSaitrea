// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/rclone_bridge.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#if defined(RESAITREA_HAS_FFMPEG)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
}
#endif

extern char** environ;

#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_hub.h"

namespace resaitrea {
namespace {

// A ring of rclone's stderr lines: enough to explain a failure, small enough to
// attach to a crash report verbatim.
class LineRing {
 public:
  explicit LineRing(std::size_t capacity) : capacity_(std::max<std::size_t>(1, capacity)) {}

  void push(std::string line) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lines_.size() == capacity_) {
      lines_.pop_front();
    }
    lines_.push_back(std::move(line));
  }

  [[nodiscard]] std::string dump() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    for (const auto& line : lines_) {
      out += line;
      out += '\n';
    }
    return out;
  }

 private:
  std::size_t capacity_;
  mutable std::mutex mutex_;
  std::deque<std::string> lines_;
};

std::string trim(std::string text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  return text;
}

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return text;
}

std::string encode_segment(const std::string& segment) {
  static const char* kHex = "0123456789ABCDEF";
  std::string out;
  out.reserve(segment.size());
  for (const unsigned char c : segment) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                       c == '.' || c == '~';
    if (plain) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

// Splits "http://127.0.0.1:8080/base" into host/port/base path.
struct Endpoint {
  std::string host;
  int port = 80;
  std::string base_path;
};

bool parse_endpoint(const std::string& url, Endpoint& out) {
  const std::string scheme_end = "://";
  const auto pos = url.find(scheme_end);
  if (pos == std::string::npos) {
    return false;
  }
  const std::string scheme = lowercase(url.substr(0, pos));
  if (scheme != "http") {
    // Task one only stages over loopback, where TLS is pointless.
    return false;
  }
  std::string rest = url.substr(pos + scheme_end.size());
  const auto slash = rest.find('/');
  std::string authority = rest;
  if (slash != std::string::npos) {
    authority = rest.substr(0, slash);
    out.base_path = rest.substr(slash);
  } else {
    out.base_path = "/";
  }
  const auto colon = authority.rfind(':');
  if (colon != std::string::npos) {
    out.host = authority.substr(0, colon);
    out.port = std::atoi(authority.c_str() + colon + 1);
  } else {
    out.host = authority;
    out.port = 80;
  }
  if (!out.base_path.empty() && out.base_path.back() == '/') {
    out.base_path.pop_back();
  }
  return !out.host.empty() && out.port > 0;
}

bool wait_readable(int fd, std::chrono::milliseconds timeout) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(fd, &set);
  timeval tv{};
  tv.tv_sec = static_cast<long>(timeout.count() / 1000);
  tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
  const int rc = ::select(fd + 1, &set, nullptr, nullptr, &tv);
  return rc > 0 && FD_ISSET(fd, &set);
}

// Runs a command and collects its stdout. No shell involved, so remote names
// and paths are passed as single arguments whatever they contain.
bool run_capture(const std::vector<std::string>& arguments, std::string& out,
                 std::string* error) {
  if (arguments.empty()) {
    if (error != nullptr) {
      *error = "empty command";
    }
    return false;
  }
  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
    if (error != nullptr) {
      *error = std::string("pipe: ") + std::strerror(errno);
    }
    return false;
  }

  std::vector<char*> argv;
  argv.reserve(arguments.size() + 1);
  for (const auto& argument : arguments) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  argv.push_back(nullptr);

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, err_pipe[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
  posix_spawn_file_actions_addclose(&actions, err_pipe[0]);

  pid_t pid = -1;
  const int rc = ::posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  if (rc != 0) {
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    if (error != nullptr) {
      *error = "cannot run " + arguments[0] + ": " + std::strerror(rc);
    }
    return false;
  }

  auto drain = [](int fd, std::string& sink) {
    char buffer[4096];
    ssize_t n = 0;
    while ((n = ::read(fd, buffer, sizeof(buffer))) > 0) {
      sink.append(buffer, static_cast<std::size_t>(n));
    }
    ::close(fd);
  };
  std::string stderr_text;
  std::thread err_thread([&] { drain(err_pipe[0], stderr_text); });
  drain(out_pipe[0], out);
  err_thread.join();

  int status = 0;
  ::waitpid(pid, &status, 0);
  const bool exited_cleanly = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if (!exited_cleanly) {
    if (error != nullptr) {
      *error = arguments[0] + " failed: " +
               (stderr_text.empty() ? "exit status " + std::to_string(status)
                                    : trim(stderr_text));
    }
    return false;
  }
  return true;
}

int connect_to(const std::string& host, int port, std::string* error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* results = nullptr;
  const std::string service = std::to_string(port);
  if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &results) != 0) {
    if (error != nullptr) {
      *error = "cannot resolve " + host;
    }
    return -1;
  }
  int fd = -1;
  for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
    fd = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
    if (fd < 0) {
      continue;
    }
    if (::connect(fd, entry->ai_addr, entry->ai_addrlen) == 0) {
      break;
    }
    ::close(fd);
    fd = -1;
  }
  ::freeaddrinfo(results);
  if (fd < 0 && error != nullptr) {
    *error = "cannot connect to " + host + ":" + service + ": " + std::strerror(errno);
  }
  return fd;
}

bool send_all(int fd, const std::string& data) {
  std::size_t sent = 0;
  while (sent < data.size()) {
    const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
    if (n <= 0) {
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

struct HttpResponse {
  int status = 0;
  bool chunked = false;
  std::optional<std::uint64_t> content_length;
  std::string headers;
  std::string body_prefix;  // bytes already read past the header block
};

bool read_more(int fd, std::string& buffer, std::chrono::milliseconds timeout) {
  if (!wait_readable(fd, timeout)) {
    return false;
  }
  char chunk[16384];
  const ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
  if (n <= 0) {
    return false;
  }
  buffer.append(chunk, static_cast<std::size_t>(n));
  return true;
}

}  // namespace

struct RcloneBridge::Impl {
  explicit Impl(RcloneBridgeConfig cfg)
      : config(std::move(cfg)), stderr_lines(config.stderr_tail_lines) {}

  RcloneBridgeConfig config;
  mutable std::mutex mutex;
  std::string base_url;
  std::string last_error;
  std::string remote;  // empty once attached
  pid_t child = -1;
  int stderr_fd = -1;
  std::thread stderr_reader;
  LineRing stderr_lines;
  std::atomic<bool> running{false};
  std::atomic<bool> reader_stop{false};
  std::atomic<std::uint64_t> requests{0};
  std::atomic<std::uint64_t> bytes{0};
  std::atomic<std::uint64_t> failures{0};
  std::atomic<std::uint64_t> spawned{0};

  void set_error(std::string message) {
    std::lock_guard<std::mutex> lock(mutex);
    last_error = std::move(message);
  }

  // One blocking HTTP GET. `on_chunk` sees the body as it arrives.
  bool http_get(const std::string& path, const ChunkHandler& on_chunk,
                std::chrono::milliseconds read_timeout = std::chrono::milliseconds(30000),
                bool count_stats = true) {
    std::string url;
    Endpoint endpoint;
    {
      std::lock_guard<std::mutex> lock(mutex);
      url = base_url;
    }
    const auto failed = [this, count_stats] {
      if (count_stats) {
        failures.fetch_add(1, std::memory_order_relaxed);
      }
    };
    if (url.empty() || !parse_endpoint(url, endpoint)) {
      set_error("rclone bridge is not running");
      failed();
      return false;
    }

    if (count_stats) {
      requests.fetch_add(1, std::memory_order_relaxed);
    }
    std::string error;
    const int fd = connect_to(endpoint.host, endpoint.port, &error);
    if (fd < 0) {
      set_error(error);
      failed();
      return false;
    }

    const std::string target = endpoint.base_path + path;
    const std::string request = "GET " + target + " HTTP/1.1\r\nHost: " +
                                endpoint.host + ":" + std::to_string(endpoint.port) +
                                "\r\nUser-Agent: resaitrea-relay\r\nAccept: */*\r\n"
                                "Connection: close\r\n\r\n";
    if (!send_all(fd, request)) {
      set_error("cannot send the rclone request");
      ::close(fd);
      failed();
      return false;
    }

    std::string buffer;
    const auto header_end = [&buffer] { return buffer.find("\r\n\r\n"); };
    while (header_end() == std::string::npos) {
      if (!read_more(fd, buffer, read_timeout)) {
        set_error("no answer from the rclone server");
        ::close(fd);
        failed();
        return false;
      }
      if (buffer.size() > (1u << 20)) {
        set_error("rclone sent an oversized response header");
        ::close(fd);
        failed();
        return false;
      }
    }

    HttpResponse response;
    const auto split = header_end();
    response.headers = buffer.substr(0, split);
    buffer.erase(0, split + 4);

    // Status line: "HTTP/1.1 200 OK".
    const auto first_space = response.headers.find(' ');
    if (first_space != std::string::npos) {
      response.status = std::atoi(response.headers.c_str() + first_space + 1);
    }

    const std::string lowered = lowercase(response.headers);
    if (lowered.find("\ntransfer-encoding:") != std::string::npos &&
        lowered.find("chunked") != std::string::npos) {
      response.chunked = true;
    }
    const auto length_at = lowered.find("\ncontent-length:");
    if (length_at != std::string::npos) {
      const auto value_at = length_at + std::strlen("\ncontent-length:");
      response.content_length = std::strtoull(lowered.c_str() + value_at, nullptr, 10);
    }

    if (response.status < 200 || response.status >= 300) {
      set_error("rclone answered HTTP " + std::to_string(response.status) + " for " +
                target);
      ::close(fd);
      failed();
      return false;
    }
    if (!on_chunk) {
      ::close(fd);
      return true;
    }

    bool ok = true;
    std::uint64_t received = 0;
    if (response.chunked) {
      // De-chunk: size line, data, CRLF, until a zero-size chunk.
      std::string body = std::move(buffer);
      while (ok) {
        const auto line_end = body.find("\r\n");
        if (line_end == std::string::npos) {
          if (!read_more(fd, body, read_timeout)) {
            ok = false;
            break;
          }
          continue;
        }
        const unsigned long size = std::strtoul(body.c_str(), nullptr, 16);
        if (body.size() < line_end + 2 + size + 2) {
          if (!read_more(fd, body, read_timeout)) {
            ok = false;
            break;
          }
          continue;
        }
        if (size == 0) {
          break;
        }
        const std::uint8_t* data =
            reinterpret_cast<const std::uint8_t*>(body.data() + line_end + 2);
        if (!on_chunk(data, size)) {
          ok = false;
          break;
        }
        received += size;
        body.erase(0, line_end + 2 + size + 2);
      }
    } else {
      const std::uint64_t expected = response.content_length.value_or(0);
      if (!buffer.empty()) {
        if (!on_chunk(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                       buffer.size())) {
          ok = false;
        }
        received += buffer.size();
        buffer.clear();
      }
      while (ok) {
        if (response.content_length && received >= expected) {
          break;
        }
        if (!read_more(fd, buffer, read_timeout)) {
          ok = false;
          break;
        }
        if (!on_chunk(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                      buffer.size())) {
          ok = false;
          break;
        }
        received += buffer.size();
        buffer.clear();
      }
      if (response.content_length && received != *response.content_length) {
        ok = false;
        set_error("truncated body: expected " + std::to_string(*response.content_length) +
                  " bytes, got " + std::to_string(received));
      }
    }

    ::close(fd);
    if (!ok) {
      failed();
      std::lock_guard<std::mutex> lock(mutex);
      if (last_error.empty()) {
        last_error = "rclone transfer aborted";
      }
      return false;
    }
    if (count_stats) {
      bytes.fetch_add(received, std::memory_order_relaxed);
    }
    // Clear a previous failure even for the readiness probe, otherwise the
    // "connection refused" seen before rclone listened sticks in health output.
    set_error({});
    return true;
  }

  // Reads the child's stderr until it closes or stop() asks to finish.
  void pump_stderr() {
    std::string pending;
    char buffer[4096];
    while (!reader_stop.load()) {
      const ssize_t n = ::read(stderr_fd, buffer, sizeof(buffer));
      if (n <= 0) {
        break;
      }
      pending.append(buffer, static_cast<std::size_t>(n));
      std::size_t newline = 0;
      while ((newline = pending.find('\n')) != std::string::npos) {
        stderr_lines.push(trim(pending.substr(0, newline)));
        pending.erase(0, newline + 1);
      }
    }
    if (!pending.empty()) {
      stderr_lines.push(trim(std::move(pending)));
    }
  }

  void kill_child() {
    if (child <= 0) {
      return;
    }
    ::kill(child, SIGTERM);
    int status = 0;
    for (int i = 0; i < 40; ++i) {  // up to ~2s
      const pid_t done = ::waitpid(child, &status, WNOHANG);
      if (done == child || (done < 0 && errno != EINTR)) {
        child = -1;
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::kill(child, SIGKILL);
    ::waitpid(child, &status, 0);
    child = -1;
  }
};

RcloneBridge::RcloneBridge(RcloneBridgeConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

RcloneBridge::~RcloneBridge() { stop(); }

bool RcloneBridge::start(std::string* error) {
  if (impl_->running.load()) {
    return true;
  }
  if (impl_->remote.empty()) {
    impl_->remote = impl_->config.remote;
  }
  if (impl_->remote.empty()) {
    if (error != nullptr) {
      *error = "rclone bridge needs a remote (or attach_to a running server)";
    }
    return false;
  }

  int port = impl_->config.port;
  if (port == 0) {
    // Ask the kernel for a free port, then hand it to rclone. A tiny race is
    // acceptable: the port is rebound within milliseconds and rclone fails
    // loudly (and start() reports it) if it loses.
    const int probe = ::socket(AF_INET, SOCK_STREAM, 0);
    if (probe < 0) {
      if (error != nullptr) {
        *error = "cannot open a probe socket";
      }
      return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    socklen_t address_size = sizeof(address);
    const bool bound =
        ::bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    const bool named =
        bound && ::getsockname(probe, reinterpret_cast<sockaddr*>(&address),
                               &address_size) == 0;
    if (named) {
      port = ntohs(address.sin_port);
    }
    ::close(probe);
    if (!named) {
      if (error != nullptr) {
        *error = "cannot allocate a loopback port";
      }
      return false;
    }
  }

  int stderr_pipe[2] = {-1, -1};
  if (::pipe(stderr_pipe) != 0) {
    if (error != nullptr) {
      *error = std::string("cannot create the rclone log pipe: ") + std::strerror(errno);
    }
    return false;
  }

  std::vector<std::string> arguments;
  arguments.push_back(impl_->config.binary.empty() ? "rclone" : impl_->config.binary);
  arguments.push_back("serve");
  arguments.push_back("http");
  arguments.push_back(impl_->remote);
  arguments.push_back("--addr");
  arguments.push_back(impl_->config.bind_host + ":" + std::to_string(port));
  for (const auto& extra : impl_->config.serve_arguments) {
    arguments.push_back(extra);
  }

  std::vector<char*> argv;
  argv.reserve(arguments.size() + 1);
  for (auto& argument : arguments) {
    argv.push_back(const_cast<char*>(argument.c_str()));
  }
  argv.push_back(nullptr);

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, stderr_pipe[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, stderr_pipe[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&actions, stderr_pipe[0]);

  pid_t pid = -1;
  const int rc = ::posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  ::close(stderr_pipe[1]);

  if (rc != 0) {
    ::close(stderr_pipe[0]);
    if (error != nullptr) {
      *error = "cannot run " + arguments[0] + ": " + std::strerror(rc) +
               " (is rclone installed?)";
    }
    return false;
  }

  impl_->child = pid;
  impl_->stderr_fd = stderr_pipe[0];
  impl_->reader_stop.store(false);
  impl_->stderr_reader = std::thread([this] { impl_->pump_stderr(); });
  impl_->spawned.fetch_add(1, std::memory_order_relaxed);

  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->base_url = "http://" + impl_->config.bind_host + ":" + std::to_string(port);
  }

  // Ready when the port answers an HTTP request: rclone logs to a pipe, so
  // its startup message is not something we can wait for.
  const auto deadline =
      std::chrono::steady_clock::now() + impl_->config.startup_timeout;
  auto probe_ok = [this] {
    return impl_->http_get("/", ChunkHandler{},
                           std::chrono::milliseconds(500), false);
  };
  while (std::chrono::steady_clock::now() < deadline) {
    int status = 0;
    if (::waitpid(impl_->child, &status, WNOHANG) == impl_->child) {
      // The process exited before it listened: report its log, not a timeout.
      impl_->child = -1;
      const std::string log = impl_->stderr_lines.dump();
      stop();
      if (error != nullptr) {
        *error = "rclone exited during startup:\n" + log;
      }
      return false;
    }
    if (probe_ok()) {
      impl_->running.store(true);
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  const std::string log = impl_->stderr_lines.dump();
  stop();
  if (error != nullptr) {
    *error = "rclone did not start listening within the timeout:\n" + log;
  }
  return false;
}

void RcloneBridge::stop() {
  impl_->reader_stop.store(true);
  impl_->kill_child();
  if (impl_->stderr_fd >= 0) {
    ::close(impl_->stderr_fd);
    impl_->stderr_fd = -1;
  }
  if (impl_->stderr_reader.joinable()) {
    impl_->stderr_reader.join();
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->running.store(false);
  impl_->base_url.clear();
}

bool RcloneBridge::attach_to(std::string base_url, std::string* error) {
  Endpoint endpoint;
  if (!parse_endpoint(base_url, endpoint)) {
    if (error != nullptr) {
      *error = "attach_to needs an http:// base url";
    }
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->base_url = std::move(base_url);
    impl_->last_error.clear();
  }
  // An attached server is only used for streaming: listing and restarts stay
  // with whoever owns the process.
  impl_->remote.clear();
  impl_->running.store(true);
  return true;
}

bool RcloneBridge::running() const { return impl_->running.load(); }

std::string RcloneBridge::base_url() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->base_url;
}

int RcloneBridge::port() const {
  Endpoint endpoint;
  if (!parse_endpoint(base_url(), endpoint)) {
    return 0;
  }
  return endpoint.port;
}

std::string RcloneBridge::last_error() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->last_error;
}

std::string RcloneBridge::stderr_tail() const { return impl_->stderr_lines.dump(); }

RcloneBridgeStats RcloneBridge::stats() const {
  RcloneBridgeStats out;
  out.requests = impl_->requests.load();
  out.bytes = impl_->bytes.load();
  out.failures = impl_->failures.load();
  out.spawned = impl_->spawned.load();
  return out;
}

std::string RcloneBridge::url_for(const std::string& relative_path) const {
  std::vector<std::string> segments;
  std::string segment;
  const auto flush = [&] {
    if (segment.empty() || segment == ".") {
      segment.clear();
      return;
    }
    if (segment == "..") {
      // Never escape the staging root, however the caller built the path.
      if (!segments.empty()) {
        segments.pop_back();
      }
    } else {
      segments.push_back(segment);
    }
    segment.clear();
  };
  for (const char c : relative_path) {
    if (c == '/' || c == '\\') {
      flush();
    } else {
      segment.push_back(c);
    }
  }
  flush();

  std::string path;
  for (const auto& part : segments) {
    path += "/";
    path += encode_segment(part);
  }
  if (path.empty()) {
    path = "/";
  }
  return base_url() + path;
}

bool RcloneBridge::fetch(const std::string& relative_path,
                         const ChunkHandler& on_chunk) {
  const std::string url = url_for(relative_path);
  Endpoint ignored;
  if (!parse_endpoint(url, ignored)) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->last_error = "rclone bridge is not running";
    return false;
  }
  // url_for already produced the absolute URL; strip the base again so
  // http_get() can prepend it exactly once.
  std::string base;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    base = impl_->base_url;
  }
  const std::string path = url.substr(base.size());
  return impl_->http_get(path, on_chunk);
}

bool RcloneBridge::looks_like_media(const std::string& path) {
  static const char* kExtensions[] = {
      ".mp4", ".mkv", ".mov",  ".m4v", ".ts",  ".m4s", ".m3u8", ".flv", ".webm",
      ".mpg", ".mpeg", ".avi", ".m4a", ".aac", ".mp3", ".wav",  ".ogg",
  };
  const std::string lowered = lowercase(path);
  for (const char* extension : kExtensions) {
    const std::size_t length = std::strlen(extension);
    if (lowered.size() >= length &&
        lowered.compare(lowered.size() - length, length, extension) == 0) {
      return true;
    }
  }
  return false;
}

bool RcloneBridge::list(const std::string& relative_path,
                        std::vector<RcloneFile>& out, std::string* error) {
  out.clear();
  std::string remote;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    remote = impl_->remote;
  }
  if (remote.empty()) {
    if (error != nullptr) {
      *error = "listing needs a remote: attach_to() only supports streaming";
    }
    return false;
  }

  const std::string binary =
      impl_->config.binary.empty() ? "rclone" : impl_->config.binary;
  const std::string root =
      relative_path.empty() || relative_path == "."
          ? remote
          : (remote.back() == ':' ? remote + relative_path
                                  : remote + "/" + relative_path);

  std::string json;
  std::string run_error;
  if (!run_capture({binary, "lsjson", "--files-only", "--no-mimetype", root},
                   json, &run_error)) {
    if (error != nullptr) {
      *error = run_error;
    }
    return false;
  }

  const auto parsed = nlohmann::json::parse(json, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_array()) {
    if (error != nullptr) {
      *error = "cannot parse rclone lsjson output";
    }
    return false;
  }
  for (const auto& entry : parsed) {
    RcloneFile file;
    file.path = entry.value("Path", std::string{});
    file.size = entry.value("Size", static_cast<std::uint64_t>(0));
    file.modified = entry.value("ModTime", std::string{});
    file.is_dir = entry.value("IsDir", false);
    file.is_media = !file.is_dir && looks_like_media(file.path);
    if (!file.path.empty()) {
      out.push_back(std::move(file));
    }
  }
  if (error != nullptr) {
    error->clear();
  }
  return true;
}

// --------------------------------------------------------------------------
// Media ingest
// --------------------------------------------------------------------------

struct RcloneMediaIngest::Impl {
  Impl(RcloneBridge& bridge_ref, RcloneIngestConfig cfg)
      : bridge(bridge_ref), config(std::move(cfg)) {}

  RcloneBridge& bridge;
  RcloneIngestConfig config;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> opened{0};
  std::atomic<std::uint64_t> packets{0};
  std::atomic<std::uint64_t> bytes{0};
  std::atomic<std::uint64_t> failed{0};
};

RcloneMediaIngest::RcloneMediaIngest(RcloneBridge& bridge, RcloneIngestConfig config)
    : impl_(std::make_unique<Impl>(bridge, std::move(config))) {}

RcloneMediaIngest::~RcloneMediaIngest() = default;

void RcloneMediaIngest::quit() { impl_->stop.store(true); }

RcloneIngestStats RcloneMediaIngest::stats() const {
  RcloneIngestStats out;
  out.opened = impl_->opened.load();
  out.packets = impl_->packets.load();
  out.bytes = impl_->bytes.load();
  out.failed = impl_->failed.load();
  return out;
}

bool RcloneMediaIngest::pump(PacketHub& hub, const std::function<bool()>& quit) {
#if !defined(RESAITREA_HAS_FFMPEG)
  (void)hub;
  (void)quit;
  return false;
#else
  const std::string url = impl_->bridge.url_for(impl_->config.path);
  const int wanted_iterations =
      impl_->config.iterations > 0 ? impl_->config.iterations : (impl_->config.loop ? -1 : 1);
  const auto stopped = [&] {
    return impl_->stop.load() || (quit && quit());
  };

  bool opened_once = false;
  for (int pass = 0; wanted_iterations < 0 || pass < wanted_iterations; ++pass) {
    if (stopped()) {
      break;
    }
    AVFormatContext* format = nullptr;
    if (avformat_open_input(&format, url.c_str(), nullptr, nullptr) != 0) {
      impl_->failed.fetch_add(1, std::memory_order_relaxed);
      if (!opened_once) {
        std::this_thread::sleep_for(impl_->config.retry_delay);
        continue;
      }
      break;
    }
    if (avformat_find_stream_info(format, nullptr) < 0) {
      avformat_close_input(&format);
      impl_->failed.fetch_add(1, std::memory_order_relaxed);
      break;
    }
    opened_once = true;
    impl_->opened.fetch_add(1, std::memory_order_relaxed);

    // Wall clock pacing bookkeeping: PTS is the authoritative timeline, so a
    // file plays at the speed it was recorded.
    const auto started_at = std::chrono::steady_clock::now();
    std::int64_t first_pts = -1;
    const double speed = 1.0;

    AVPacket* packet = av_packet_alloc();
    while (!stopped() && av_read_frame(format, packet) >= 0) {
      AVStream* stream = format->streams[packet->stream_index];
      const AVRational time_base = stream->time_base;
      const bool video = stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO;

      std::int64_t pts = packet->pts;
      if (pts == AV_NOPTS_VALUE) {
        pts = packet->dts;
      }
      std::int64_t dts = packet->dts == AV_NOPTS_VALUE ? pts : packet->dts;
      if (pts == AV_NOPTS_VALUE) {
        av_packet_unref(packet);
        continue;
      }
      const std::int64_t pts_ms =
          av_rescale_q(pts, time_base, AVRational{1, 1000});
      const std::int64_t dts_ms =
          av_rescale_q(dts, time_base, AVRational{1, 1000});

      if (impl_->config.duration_ms > 0 && first_pts >= 0 &&
          pts_ms - first_pts >= impl_->config.duration_ms) {
        av_packet_unref(packet);
        break;
      }

      PacketFlags flags = PacketFlagNone;
      if ((packet->flags & AV_PKT_FLAG_KEY) != 0) {
        flags = static_cast<PacketFlags>(flags | PacketFlagKeyframe);
      } else if (video && pts < dts) {
        flags = static_cast<PacketFlags>(flags | PacketFlagBFrame);
      }

      if (impl_->config.pace_realtime) {
        if (first_pts < 0) {
          first_pts = pts_ms;
        }
        const auto due = started_at + std::chrono::milliseconds(
                                           static_cast<std::int64_t>(
                                               (pts_ms - first_pts) / speed));
        const auto now = std::chrono::steady_clock::now();
        if (due > now) {
          std::this_thread::sleep_until(
              std::min(due, now + std::chrono::milliseconds(200)));
        }
      }

      std::vector<std::uint8_t> payload(
          packet->data, packet->data + static_cast<std::size_t>(packet->size));
      impl_->bytes.fetch_add(payload.size(), std::memory_order_relaxed);
      impl_->packets.fetch_add(1, std::memory_order_relaxed);
      hub.publish(EncodedPacket::create(
          packet->stream_index, pts_ms, dts_ms, flags, std::move(payload),
          video ? MediaKind::Video
                : (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
                       ? MediaKind::Audio
                       : MediaKind::Data)));
      av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);
  }
  return opened_once;
#endif
}

}  // namespace resaitrea
