// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_packet_map.hpp"

#include <vector>

#include <gtest/gtest.h>

namespace {

std::vector<std::uint8_t> bytes(std::initializer_list<std::uint8_t> values) {
  return std::vector<std::uint8_t>(values);
}

rs::FrameInfo video_frame(std::int64_t pts, std::int64_t dts, bool keyframe) {
  static std::vector<std::uint8_t> payload = bytes({0, 0, 0, 1, 0x65});
  rs::FrameInfo frame;
  frame.data = payload.data();
  frame.size = payload.size();
  frame.pts = pts;
  frame.dts = dts;
  frame.keyframe = keyframe;
  return frame;
}

}  // namespace

TEST(PacketMap, RescalesTimebases) {
  // 1/90000 -> 1/1000
  EXPECT_EQ(rs::rescale_ts(90000, 1, 90000, 1, 1000), 1000);
  EXPECT_EQ(rs::rescale_ts(0, 1, 90000, 1, 1000), 0);
  // 3003 ticks of 1/90000 = 33.36 ms -> rounds to 33
  EXPECT_EQ(rs::rescale_ts(3003, 1, 90000, 1, 1000), 33);
  // 1/60 -> ms: frame 59 = 983.3 ms
  EXPECT_EQ(rs::rescale_ts(59, 1, 60, 1, 1000), 983);
  // identity
  EXPECT_EQ(rs::rescale_ts(1234, 1, 1000, 1, 1000), 1234);
  // negative timestamps round symmetrically
  EXPECT_EQ(rs::rescale_ts(-3003, 1, 90000, 1, 1000), -33);
}

TEST(PacketMap, KeepsValueOnBrokenTimebase) {
  EXPECT_EQ(rs::rescale_ts(42, 1, 0, 1, 1000), 42);
  EXPECT_EQ(rs::rescale_ts(42, 0, 1, 1, 1000), 42);
}

TEST(PacketMap, DetectsBFramesFromReordering) {
  // B-frames are presented before they are decoded.
  EXPECT_TRUE(rs::is_b_frame(video_frame(10, 40, false)));
  EXPECT_FALSE(rs::is_b_frame(video_frame(40, 40, false)));
  EXPECT_FALSE(rs::is_b_frame(video_frame(50, 40, false)));
  // Never on keyframes, never on audio.
  EXPECT_FALSE(rs::is_b_frame(video_frame(10, 40, true)));
  rs::FrameInfo audio = video_frame(10, 40, false);
  audio.kind = resaitrea::MediaKind::Audio;
  EXPECT_FALSE(rs::is_b_frame(audio));
}

TEST(PacketMap, ConvertsToCorePacket) {
  rs::FrameInfo frame = video_frame(1800, 3600, false);  // 1/90000
  frame.timebase_num = 1;
  frame.timebase_den = 90000;
  frame.stream_index = 3;

  const resaitrea::PacketPtr packet = rs::to_core_packet(frame);
  ASSERT_TRUE(packet != nullptr);
  EXPECT_EQ(packet->stream_index(), 3);
  EXPECT_EQ(packet->pts(), 20);  // 1800/90000 = 20 ms
  EXPECT_EQ(packet->dts(), 40);  // 3600/90000 = 40 ms
  EXPECT_FALSE(packet->is_keyframe());
  EXPECT_TRUE(packet->is_b_frame());
  EXPECT_TRUE(packet->is_droppable());
  ASSERT_EQ(packet->size(), frame.size);
  EXPECT_EQ(packet->data()[4], 0x65);
  EXPECT_EQ(packet->media_kind(), resaitrea::MediaKind::Video);
}

TEST(PacketMap, KeyframeIsNeverDroppable) {
  rs::FrameInfo frame = video_frame(0, 0, true);
  const resaitrea::PacketPtr packet = rs::to_core_packet(frame);
  ASSERT_TRUE(packet != nullptr);
  EXPECT_TRUE(packet->is_keyframe());
  EXPECT_FALSE(packet->is_b_frame());
  EXPECT_FALSE(packet->is_droppable());
}

TEST(PacketMap, AudioKeepsKindAndTrack) {
  rs::FrameInfo frame = video_frame(0, 0, false);
  frame.kind = resaitrea::MediaKind::Audio;
  frame.stream_index = 1;

  const resaitrea::PacketPtr packet = rs::to_core_packet(frame);
  ASSERT_TRUE(packet != nullptr);
  EXPECT_EQ(packet->media_kind(), resaitrea::MediaKind::Audio);
  EXPECT_FALSE(packet->is_b_frame());
  EXPECT_FALSE(packet->is_droppable());
}

TEST(PacketMap, HandlesEmptyPayload) {
  rs::FrameInfo frame;
  const resaitrea::PacketPtr packet = rs::to_core_packet(frame);
  ASSERT_TRUE(packet != nullptr);
  EXPECT_EQ(packet->size(), 0u);
  EXPECT_EQ(packet->data(), nullptr);
}

TEST(PacketMap, MapsStreamIndices) {
  rs::FrameInfo video = video_frame(0, 0, true);
  EXPECT_EQ(rs::stream_index_for(video, 0), 0);
  EXPECT_EQ(rs::stream_index_for(video, 2), 2);

  rs::FrameInfo audio = video;
  audio.kind = resaitrea::MediaKind::Audio;
  audio.stream_index = 0;
  EXPECT_EQ(rs::stream_index_for(audio, 0), 1);
  audio.stream_index = 2;
  EXPECT_EQ(rs::stream_index_for(audio, 0), 3);
}
