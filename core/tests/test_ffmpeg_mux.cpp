// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/ffmpeg_mux_sink.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_hub.h"

using resaitrea::EncodedPacket;
using resaitrea::FFmpegMuxConfig;
using resaitrea::FFmpegMuxSink;
using resaitrea::PacketFlagBFrame;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::PacketHub;

namespace {

std::filesystem::path make_temp_dir() {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("resaitrea-mux-" + std::to_string(::getpid()) + "-" +
                    std::to_string(std::rand()));
  std::filesystem::create_directories(dir);
  return dir;
}

// Annex-B shaped payload: the mpegts muxer rejects H.264 without a start code.
std::vector<std::uint8_t> payload_for(int index, std::size_t size = 512) {
  std::vector<std::uint8_t> payload(size, 0);
  payload[0] = 0x00;
  payload[1] = 0x00;
  payload[2] = 0x00;
  payload[3] = 0x01;
  payload[4] = (index % 4 == 0) ? 0x65 : 0x41;  // IDR vs non-IDR slice
  for (std::size_t i = 5; i < size; ++i) {
    payload[i] = static_cast<std::uint8_t>((index * 31 + static_cast<int>(i)) & 0xFF);
  }
  return payload;
}

int count_packets_in_file(const std::filesystem::path& path) {
  AVFormatContext* input = nullptr;
  if (avformat_open_input(&input, path.c_str(), nullptr, nullptr) != 0) {
    return -1;
  }
  AVPacket* packet = av_packet_alloc();
  int count = 0;
  while (packet != nullptr && av_read_frame(input, packet) >= 0) {
    ++count;
    av_packet_unref(packet);
  }
  av_packet_free(&packet);
  avformat_close_input(&input);
  return count;
}

}  // namespace

TEST(FFmpegMuxSink, RecordsMpegTsFileAndReadsBackTheSamePacketCount) {
  const auto dir = make_temp_dir();
  const auto path = dir / "stream.ts";

  FFmpegMuxConfig config;
  config.url = path.string();
  config.format = "mpegts";
  config.max_queue = 64;

  auto sink = std::make_shared<FFmpegMuxSink>(config);
  std::string error;
  ASSERT_TRUE(sink->start(&error)) << error;
  ASSERT_TRUE(sink->is_open());

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  constexpr int kPackets = 40;
  for (int i = 0; i < kPackets; ++i) {
    hub.publish(EncodedPacket::create(
        0, static_cast<std::int64_t>(i) * 40,
        static_cast<std::int64_t>(i) * 40,
        i == 0 ? PacketFlagKeyframe : PacketFlagNone, payload_for(i)));
  }

  ASSERT_TRUE(sink->flush(std::chrono::seconds(10)));
  sink->stop();
  EXPECT_FALSE(sink->is_open());
  EXPECT_EQ(sink->stats().failed, 0u);
  EXPECT_EQ(sink->stats().sent, static_cast<std::uint64_t>(kPackets));
  EXPECT_GT(std::filesystem::file_size(path), 0u);

  const int read_back = count_packets_in_file(path);
  EXPECT_GE(read_back, kPackets);

  std::filesystem::remove_all(dir);
}

TEST(FFmpegMuxSink, InfersTheMuxerFromTheFileExtension) {
  const auto dir = make_temp_dir();
  const auto path = dir / "recording.ts";

  FFmpegMuxConfig config;
  config.url = path.string();  // no explicit format

  auto sink = std::make_shared<FFmpegMuxSink>(config);
  std::string error;
  ASSERT_TRUE(sink->start(&error)) << error;

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));
  for (int i = 0; i < 5; ++i) {
    hub.publish(EncodedPacket::create(0, i, i, PacketFlagKeyframe,
                                      payload_for(i, 128)));
  }
  ASSERT_TRUE(sink->flush(std::chrono::seconds(10)));
  sink->stop();

  EXPECT_GT(std::filesystem::file_size(path), 0u);
  std::filesystem::remove_all(dir);
}

TEST(FFmpegMuxSink, RejectsUnknownCodecAndMissingUrl) {
  FFmpegMuxConfig no_url;
  auto sink = std::make_shared<FFmpegMuxSink>(no_url);
  std::string error;
  EXPECT_FALSE(sink->start(&error));
  EXPECT_FALSE(error.empty());

  FFmpegMuxConfig bad_codec;
  bad_codec.url = (make_temp_dir() / "x.ts").string();
  bad_codec.video_codec = "not-a-codec";
  auto bad_sink = std::make_shared<FFmpegMuxSink>(bad_codec);
  std::string bad_error;
  EXPECT_FALSE(bad_sink->start(&bad_error));
  EXPECT_NE(bad_error.find("codec"), std::string::npos);
}

TEST(FFmpegMuxSink, IgnoresPacketsFromOtherStreams) {
  const auto dir = make_temp_dir();
  const auto path = dir / "mixed.ts";

  FFmpegMuxConfig config;
  config.url = path.string();
  config.format = "mpegts";
  config.video_stream_index = 0;

  auto sink = std::make_shared<FFmpegMuxSink>(config);
  std::string error;
  ASSERT_TRUE(sink->start(&error)) << error;

  PacketHub hub;
  ASSERT_TRUE(hub.add_sink(sink, PacketHub::SinkRole::Primary));

  // Stream 1 is audio in this configuration and must not be written as video.
  hub.publish(EncodedPacket::create(1, 0, 0, PacketFlagNone, payload_for(1, 64),
                                    resaitrea::MediaKind::Audio));
  hub.publish(EncodedPacket::create(0, 40, 40, PacketFlagKeyframe,
                                    payload_for(2, 256)));
  hub.publish(EncodedPacket::create(1, 80, 80, PacketFlagNone, payload_for(3, 64),
                                    resaitrea::MediaKind::Audio));

  ASSERT_TRUE(sink->flush(std::chrono::seconds(10)));
  sink->stop();

  EXPECT_EQ(sink->stats().sent, 3u);
  const int read_back = count_packets_in_file(path);
  EXPECT_GE(read_back, 1);
  EXPECT_LE(read_back, 2);

  std::filesystem::remove_all(dir);
}
