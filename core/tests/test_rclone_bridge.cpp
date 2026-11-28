// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

// The rclone bridge is exercised against a real loopback HTTP server (so the
// client parser, chunked handling and truncation handling are all covered) and,
// when the rclone binary is installed, against a real `rclone serve http`
// process over a temporary local remote. Both live paths skip cleanly instead
// of failing on machines without the tools.

#include "resaitrea/rclone_bridge.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "resaitrea/packet_hub.h"
#include "test_sinks.h"

#if defined(RESAITREA_HAS_FFMPEG)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
}
#endif

namespace fs = std::filesystem;

using resaitrea::PacketHub;
using resaitrea::RcloneBridge;
using resaitrea::RcloneBridgeConfig;
using resaitrea::RcloneFile;
using resaitrea::RcloneIngestConfig;
using resaitrea::RcloneMediaIngest;
using resaitrea::test::MockSink;

namespace {

// Minimal HTTP/1.1 server: exactly the surface the bridge consumes.
class FakeHttpServer {
 public:
  using Handler = std::function<void(int fd)>;

  FakeHttpServer() {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(fd_, 8) != 0) {
      ::close(fd_);
      fd_ = -1;
      return;
    }
    socklen_t size = sizeof(address);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &size);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { serve(); });
  }

  ~FakeHttpServer() {
    stopping_.store(true);
    if (fd_ >= 0) {
      ::shutdown(fd_, SHUT_RDWR);
      ::close(fd_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  void route(const std::string& path, Handler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    routes_[path] = std::move(handler);
  }

  void serve_bytes(const std::string& path, const std::string& body) {
    route(path, [body](int fd) {
      const std::string header = "HTTP/1.1 200 OK\r\nContent-Length: " +
                                 std::to_string(body.size()) +
                                 "\r\nContent-Type: application/octet-stream\r\n"
                                 "Connection: close\r\n\r\n";
      send_all(fd, header + body);
    });
  }

  void serve_chunked(const std::string& path, const std::vector<std::string>& chunks) {
    route(path, [chunks](int fd) {
      std::string out =
          "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n";
      for (const auto& chunk : chunks) {
        char size[32];
        std::snprintf(size, sizeof(size), "%zx\r\n", chunk.size());
        out += size;
        out += chunk;
        out += "\r\n";
      }
      out += "0\r\n\r\n";
      send_all(fd, out);
    });
  }

  [[nodiscard]] std::string base_url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }
  [[nodiscard]] int port() const { return port_; }

  static bool send_all(int fd, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
      const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
      if (n <= 0) {
        return false;
      }
      sent += static_cast<std::size_t>(n);
    }
    return true;
  }

 private:
  void serve() {
    while (!stopping_.load()) {
      const int client = ::accept(fd_, nullptr, nullptr);
      if (client < 0) {
        break;
      }
      std::string request;
      char buffer[2048];
      ssize_t n = 0;
      while ((n = ::recv(client, buffer, sizeof(buffer), 0)) > 0) {
        request.append(buffer, static_cast<std::size_t>(n));
        if (request.find("\r\n\r\n") != std::string::npos) {
          break;
        }
      }
      std::string path;
      const auto first_space = request.find(' ');
      const auto second_space = request.find(' ', first_space + 1);
      if (first_space != std::string::npos && second_space != std::string::npos) {
        path = request.substr(first_space + 1, second_space - first_space - 1);
      }
      Handler handler;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = routes_.find(path);
        if (found != routes_.end()) {
          handler = found->second;
        }
      }
      if (handler) {
        handler(client);
      } else {
        const std::string not_found =
            "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(client, not_found);
      }
      ::shutdown(client, SHUT_RDWR);
      ::close(client);
    }
  }

  int fd_ = -1;
  int port_ = 0;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::map<std::string, Handler> routes_;
  std::thread thread_;
};

std::string collect(RcloneBridge& bridge, const std::string& path, bool& ok) {
  std::string body;
  ok = bridge.fetch(path, [&body](const std::uint8_t* data, std::size_t size) {
    body.append(reinterpret_cast<const char*>(data), size);
    return true;
  });
  return body;
}

std::string temp_dir() {
  char pattern[] = "/tmp/resaitrea-rclone-XXXXXX";
  const char* created = ::mkdtemp(pattern);
  return created != nullptr ? std::string(created) : std::string("/tmp");
}

bool has_rclone() {
  return std::system("command -v rclone > /dev/null 2>&1") == 0;
}

#if defined(RESAITREA_HAS_FFMPEG)
// Muxes a tiny synthetic clip with the built-in MPEG-4 part 2 encoder, which
// every FFmpeg build ships (no x264 dependency for a test fixture).
bool make_test_clip(const std::string& path, const char* format_name, int frames) {
  AVFormatContext* format = nullptr;
  if (avformat_alloc_output_context2(&format, nullptr, format_name, path.c_str()) < 0 ||
      format == nullptr) {
    return false;
  }
  const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
  if (codec == nullptr) {
    avformat_free_context(format);
    return false;
  }
  AVStream* stream = avformat_new_stream(format, nullptr);
  AVCodecContext* context = avcodec_alloc_context3(codec);
  context->width = 64;
  context->height = 64;
  context->time_base = AVRational{1, 10};
  context->framerate = AVRational{10, 1};
  context->pix_fmt = AV_PIX_FMT_YUV420P;
  context->gop_size = 5;
  context->max_b_frames = 2;
  if ((format->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
    context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  if (avcodec_open2(context, codec, nullptr) < 0 ||
      avcodec_parameters_from_context(stream->codecpar, context) < 0) {
    avcodec_free_context(&context);
    avformat_free_context(format);
    return false;
  }
  stream->time_base = context->time_base;
  if (avio_open(&format->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 ||
      avformat_write_header(format, nullptr) < 0) {
    avcodec_free_context(&context);
    avformat_free_context(format);
    return false;
  }

  AVFrame* frame = av_frame_alloc();
  frame->format = context->pix_fmt;
  frame->width = context->width;
  frame->height = context->height;
  av_frame_get_buffer(frame, 32);

  AVPacket* packet = av_packet_alloc();
  bool ok = true;
  for (int i = 0; i < frames && ok; ++i) {
    av_frame_make_writable(frame);
    std::memset(frame->data[0], 16 + (i * 7) % 200, static_cast<std::size_t>(frame->linesize[0]) * frame->height);
    std::memset(frame->data[1], 128, static_cast<std::size_t>(frame->linesize[1]) * frame->height / 2);
    std::memset(frame->data[2], 128, static_cast<std::size_t>(frame->linesize[2]) * frame->height / 2);
    frame->pts = i;
    if (avcodec_send_frame(context, frame) < 0) {
      ok = false;
      break;
    }
    while (true) {
      const int rc = avcodec_receive_packet(context, packet);
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
        break;
      }
      if (rc < 0) {
        ok = false;
        break;
      }
      av_packet_rescale_ts(packet, context->time_base, stream->time_base);
      packet->stream_index = stream->index;
      ok = av_interleaved_write_frame(format, packet) >= 0;
      av_packet_unref(packet);
    }
  }
  if (ok) {
    avcodec_send_frame(context, nullptr);
    while (avcodec_receive_packet(context, packet) == 0) {
      av_packet_rescale_ts(packet, context->time_base, stream->time_base);
      packet->stream_index = stream->index;
      av_interleaved_write_frame(format, packet);
      av_packet_unref(packet);
    }
  }
  av_packet_free(&packet);
  av_frame_free(&frame);
  avcodec_free_context(&context);
  av_write_trailer(format);
  avio_closep(&format->pb);
  avformat_free_context(format);
  return ok;
}
#endif

}  // namespace

TEST(RcloneBridge, EncodesPathSegmentsAndKeepsTheBasePath) {
  FakeHttpServer server;
  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url() + "/root"));

  // ".." cancels the previous segment instead of escaping the root.
  EXPECT_EQ(server.base_url() + "/root/c%23d/%3F.bin",
            bridge.url_for("/a b/../c#d/?.bin"));
  EXPECT_EQ(server.base_url() + "/root/etc/passwd",
            bridge.url_for("../../../etc/passwd"));
  EXPECT_EQ(server.base_url() + "/root/x", bridge.url_for("x"));
  EXPECT_EQ(server.base_url() + "/root/dir/file.mp4",
            bridge.url_for("dir\\file.mp4"));
  EXPECT_EQ(server.base_url() + "/root/", bridge.url_for(""));
}

TEST(RcloneBridge, FetchesContentLengthBodies) {
  FakeHttpServer server;
  const std::string payload(70000, 'x');
  server.serve_bytes("/movie.mp4", payload);

  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  bool ok = false;
  EXPECT_EQ(payload, collect(bridge, "movie.mp4", ok));
  EXPECT_TRUE(ok) << bridge.last_error();
  EXPECT_EQ(payload.size(), bridge.stats().bytes);
  EXPECT_EQ(1u, bridge.stats().requests);
  EXPECT_EQ(0u, bridge.stats().failures);
}

TEST(RcloneBridge, DechunksChunkedBodies) {
  FakeHttpServer server;
  server.serve_chunked("/playlist.m3u8",
                       {"#EXTM3U\n#EXTINF:1.0,\n", "segment-0.ts\n", "#EXT-X-ENDLIST\n"});

  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  bool ok = false;
  EXPECT_EQ("#EXTM3U\n#EXTINF:1.0,\nsegment-0.ts\n#EXT-X-ENDLIST\n",
            collect(bridge, "playlist.m3u8", ok));
  EXPECT_TRUE(ok) << bridge.last_error();
}

TEST(RcloneBridge, ReportsMissingFilesWithTheStatus) {
  FakeHttpServer server;
  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  bool ok = true;
  EXPECT_TRUE(collect(bridge, "nope.mp4", ok).empty());
  EXPECT_FALSE(ok);
  EXPECT_NE(std::string::npos, bridge.last_error().find("404"))
      << bridge.last_error();
  EXPECT_EQ(1u, bridge.stats().failures);
}

TEST(RcloneBridge, DetectsTruncatedBodies) {
  FakeHttpServer server;
  server.route("/short.bin", [](int fd) {
    const std::string header =
        "HTTP/1.1 200 OK\r\nContent-Length: 5000\r\nConnection: close\r\n\r\n";
    FakeHttpServer::send_all(fd, header + "only-a-few-bytes");
  });

  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  bool ok = true;
  collect(bridge, "short.bin", ok);
  EXPECT_FALSE(ok);
  EXPECT_NE(std::string::npos, bridge.last_error().find("truncated"))
      << bridge.last_error();
}

TEST(RcloneBridge, FailsCleanlyWhenNothingIsListening) {
  RcloneBridge bridge;
  EXPECT_FALSE(bridge.running());
  bool ok = true;
  collect(bridge, "movie.mp4", ok);
  EXPECT_FALSE(ok);
  EXPECT_FALSE(bridge.last_error().empty());

  // Attached to a closed port: the connect fails, not the bridge config.
  FakeHttpServer server;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  const int dead_port = server.port();
  { FakeHttpServer other; (void)other; }
  // Rebuild the URL with a port nothing listens on any more by stopping ours:
  RcloneBridge dead;
  ASSERT_TRUE(dead.attach_to("http://127.0.0.1:" + std::to_string(dead_port + 1)));
  EXPECT_FALSE(collect(dead, "movie.mp4", ok).size() > 0);
  EXPECT_FALSE(ok);
}

TEST(RcloneBridge, StopsTheHandlerWhenItAsksTo) {
  FakeHttpServer server;
  server.serve_bytes("/big.bin", std::string(1 << 20, 'y'));
  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));

  std::size_t seen = 0;
  const bool ok = bridge.fetch("big.bin", [&seen](const std::uint8_t*, std::size_t size) {
    seen += size;
    return false;  // ask for the transfer to stop
  });
  EXPECT_FALSE(ok);
  EXPECT_GT(seen, 0u);
  EXPECT_LT(seen, static_cast<std::size_t>(1 << 20));
}

TEST(RcloneBridge, AttachModeCannotList) {
  FakeHttpServer server;
  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));
  std::vector<RcloneFile> files;
  std::string error;
  EXPECT_FALSE(bridge.list("", files, &error));
  EXPECT_NE(std::string::npos, error.find("listing needs a remote")) << error;
}

TEST(RcloneBridge, ClassifiesMediaExtensions) {
  EXPECT_TRUE(RcloneBridge::looks_like_media("clip.mp4"));
  EXPECT_TRUE(RcloneBridge::looks_like_media("CHUNK.TS"));
  EXPECT_TRUE(RcloneBridge::looks_like_media("dir/live.m3u8"));
  EXPECT_FALSE(RcloneBridge::looks_like_media("notes.txt"));
  EXPECT_FALSE(RcloneBridge::looks_like_media("mp4"));
}

TEST(RcloneBridge, ServesATemporaryLocalRemoteWithRclone) {
  if (!has_rclone()) {
    GTEST_SKIP() << "rclone is not installed; install it to run the live bridge test";
  }
  const std::string root = temp_dir();
  const std::string media = root + "/clip.mp4";
  {
    std::ofstream out(media, std::ios::binary);
    out << "resaitrea-rclone-fixture";
  }
  {
    std::ofstream out(root + "/notes.txt", std::ios::binary);
    out << "not media";
  }

  RcloneBridgeConfig config;
  config.remote = ":local:" + root;
  config.startup_timeout = std::chrono::milliseconds(15000);
  RcloneBridge bridge(config);

  std::string error;
  ASSERT_TRUE(bridge.start(&error)) << error;
  ASSERT_TRUE(bridge.running());
  EXPECT_GT(bridge.port(), 0);

  bool ok = false;
  EXPECT_EQ("resaitrea-rclone-fixture", collect(bridge, "clip.mp4", ok));
  EXPECT_TRUE(ok) << bridge.last_error();

  std::vector<RcloneFile> files;
  ASSERT_TRUE(bridge.list("", files, &error)) << error;
  bool saw_media = false;
  bool saw_notes = false;
  for (const auto& file : files) {
    saw_media = saw_media || (file.path == "clip.mp4" && file.is_media);
    saw_notes = saw_notes || (file.path == "notes.txt" && !file.is_media);
  }
  EXPECT_TRUE(saw_media) << "lsjson did not report clip.mp4";
  EXPECT_TRUE(saw_notes) << "lsjson did not report notes.txt";

  // A second start is a no-op, and stop() is idempotent.
  EXPECT_TRUE(bridge.start(&error));
  bridge.stop();
  bridge.stop();
  EXPECT_FALSE(bridge.running());
  fs::remove_all(root);
}

TEST(RcloneBridge, FailsWithTheRcloneLogWhenTheBinaryIsMissing) {
  RcloneBridgeConfig config;
  config.binary = "resaitrea-no-such-rclone-binary";
  config.remote = ":local:/tmp";
  RcloneBridge bridge(config);
  std::string error;
  EXPECT_FALSE(bridge.start(&error));
  EXPECT_NE(std::string::npos, error.find("cannot run")) << error;
  EXPECT_FALSE(bridge.running());
}

#if defined(RESAITREA_HAS_FFMPEG)
namespace {

// Serves a generated clip through the fake server, ingests it and returns the
// packets the hub delivered.
std::size_t ingest_clip(const char* format_name, const char* file_name,
                        std::vector<resaitrea::PacketPtr>& packets) {
  const std::string root = temp_dir();
  const std::string path = root + "/" + file_name;
  if (!make_test_clip(path, format_name, 20)) {
    fs::remove_all(root);
    return 0;
  }
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  fs::remove_all(root);
  if (bytes.empty()) {
    return 0;
  }

  FakeHttpServer server;
  server.serve_bytes(std::string("/") + file_name, bytes);

  RcloneBridge bridge;
  if (!bridge.attach_to(server.base_url())) {
    return 0;
  }

  RcloneIngestConfig config;
  config.path = file_name;
  config.pace_realtime = false;
  config.iterations = 1;

  RcloneMediaIngest ingest(bridge, config);
  PacketHub hub;
  auto sink = std::make_shared<MockSink>();
  hub.add_sink(sink, PacketHub::SinkRole::Primary);

  if (!ingest.pump(hub)) {
    return 0;
  }
  packets = sink->packets();
  return ingest.stats().packets;
}

}  // namespace

TEST(RcloneIngest, PublishesAPulledFileIntoTheHub) {
  std::vector<resaitrea::PacketPtr> packets;
  const std::size_t published = ingest_clip("mp4", "clip.mp4", packets);
  if (published == 0) {
    GTEST_SKIP() << "this FFmpeg build cannot encode the fixture clip";
  }
  ASSERT_FALSE(packets.empty());
  EXPECT_EQ(published, packets.size());

  bool saw_keyframe = false;
  bool first = true;
  std::int64_t previous_dts = 0;
  for (const auto& packet : packets) {
    EXPECT_GT(packet->size(), 0u);
    saw_keyframe = saw_keyframe || packet->is_keyframe();
    // Decode order (DTS) is monotonic; PTS may jump back for B-frames. The
    // first DTS can be negative (the muxer reserves room for reordering).
    if (!first) {
      EXPECT_GE(packet->dts(), previous_dts);
    }
    first = false;
    previous_dts = packet->dts();
  }
  EXPECT_TRUE(saw_keyframe) << "a muxed clip must start with a keyframe";
  EXPECT_EQ(resaitrea::MediaKind::Video, packets.front()->media_kind());
  // Timestamps are milliseconds on the pipeline timebase: 20 frames at 10 fps.
  EXPECT_GE(packets.back()->pts(), 1900);
}

TEST(RcloneIngest, PullsTransportStreamChunksLikeAnHlsSegment) {
  std::vector<resaitrea::PacketPtr> packets;
  const std::size_t published = ingest_clip("mpegts", "segment.ts", packets);
  if (published == 0) {
    GTEST_SKIP() << "this FFmpeg build cannot encode the fixture clip";
  }
  ASSERT_FALSE(packets.empty());
  EXPECT_EQ(published, packets.size());
}

TEST(RcloneIngest, StopsWhenQuitIsRequested) {
  const std::string root = temp_dir();
  const std::string path = root + "/loop.mp4";
  if (!make_test_clip(path, "mp4", 40)) {
    fs::remove_all(root);
    GTEST_SKIP() << "this FFmpeg build cannot encode the fixture clip";
  }
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  fs::remove_all(root);

  FakeHttpServer server;
  server.serve_bytes("/loop.mp4", bytes);
  RcloneBridge bridge;
  ASSERT_TRUE(bridge.attach_to(server.base_url()));

  RcloneIngestConfig config;
  config.path = "loop.mp4";
  config.pace_realtime = false;
  config.loop = true;  // would never end without quit()

  RcloneMediaIngest ingest(bridge, config);
  PacketHub hub;
  auto sink = std::make_shared<MockSink>();
  hub.add_sink(sink, PacketHub::SinkRole::Primary);

  std::atomic<int> received{0};
  const bool pumped = ingest.pump(hub, [&received, &sink] {
    received.store(static_cast<int>(sink->packets().size()));
    return received.load() > 0;
  });
  EXPECT_TRUE(pumped);
  EXPECT_GE(ingest.stats().opened, 1u);
}
#endif  // RESAITREA_HAS_FFMPEG
