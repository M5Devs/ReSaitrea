// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/encoded_packet.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>

using resaitrea::EncodedPacket;
using resaitrea::MediaKind;
using resaitrea::PacketFlagBFrame;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::make_borrowed_payload;
using resaitrea::make_payload;

TEST(EncodedPacket, ExposesTimestampsAndStreamIndex) {
  const auto packet = EncodedPacket::create(
      3, 90000, 87000, PacketFlagKeyframe,
      std::vector<std::uint8_t>{0x00, 0x00, 0x00, 0x01, 0x67});

  EXPECT_EQ(packet->stream_index(), 3);
  EXPECT_EQ(packet->pts(), 90000);
  EXPECT_EQ(packet->dts(), 87000);
  EXPECT_EQ(packet->media_kind(), MediaKind::Video);
  EXPECT_EQ(packet->size(), 5u);
  EXPECT_EQ(packet->payload().size(), 5u);
}

TEST(EncodedPacket, ReportsFrameFlags) {
  const auto key = EncodedPacket::create(0, 0, 0, PacketFlagKeyframe,
                                         std::vector<std::uint8_t>{1});
  const auto b = EncodedPacket::create(0, 0, 0, PacketFlagBFrame,
                                       std::vector<std::uint8_t>{1});
  const auto p = EncodedPacket::create(0, 0, 0, PacketFlagNone,
                                       std::vector<std::uint8_t>{1});

  EXPECT_TRUE(key->is_keyframe());
  EXPECT_FALSE(key->is_b_frame());
  EXPECT_FALSE(key->is_droppable());

  EXPECT_TRUE(b->is_b_frame());
  EXPECT_FALSE(b->is_keyframe());
  EXPECT_TRUE(b->is_droppable());

  EXPECT_FALSE(p->is_keyframe());
  EXPECT_FALSE(p->is_b_frame());
  EXPECT_FALSE(p->is_droppable());
}

// A keyframe flagged as B-frame must never be treated as droppable.
TEST(EncodedPacket, KeyframeIsNeverDroppableEvenWhenFlaggedAsBFrame) {
  const auto packet = EncodedPacket::create(
      0, 0, 0, static_cast<resaitrea::PacketFlags>(PacketFlagKeyframe |
                                                   PacketFlagBFrame),
      std::vector<std::uint8_t>{1});

  EXPECT_TRUE(packet->is_keyframe());
  EXPECT_TRUE(packet->is_b_frame());
  EXPECT_FALSE(packet->is_droppable());
}

TEST(EncodedPacket, OwnedPayloadCopiesTheBytes) {
  std::vector<std::uint8_t> source{1, 2, 3, 4};
  const auto packet =
      EncodedPacket::create(0, 0, 0, PacketFlagNone, source);

  EXPECT_EQ(packet->data()[0], 1);
  // Mutating the source must not affect the packet: the payload was copied.
  source[0] = 99;
  EXPECT_EQ(packet->data()[0], 1);
}

TEST(EncodedPacket, BorrowedPayloadDoesNotCopyAndReleasesOnce) {
  std::vector<std::uint8_t> buffer{10, 20, 30, 40};
  int releases = 0;

  {
    const auto payload =
        make_borrowed_payload(buffer.data(), buffer.size(), [&releases] {
          ++releases;
        });
    const auto packet =
        EncodedPacket::create(0, 0, 0, PacketFlagNone, payload);

    // Same memory, no copy.
    EXPECT_EQ(packet->data(), buffer.data());
    EXPECT_EQ(packet->size(), buffer.size());
    EXPECT_EQ(releases, 0);
  }

  EXPECT_EQ(releases, 1);
}

TEST(EncodedPacket, PayloadBufferCanBeSharedBetweenPackets) {
  auto payload = make_payload(std::vector<std::uint8_t>{7, 7, 7});
  const auto first = EncodedPacket::create(0, 0, 0, PacketFlagNone, payload);
  const auto second = EncodedPacket::create(1, 10, 10, PacketFlagNone, payload);

  EXPECT_EQ(first->data(), second->data());
  EXPECT_EQ(first->payload_buffer().get(), second->payload_buffer().get());
  EXPECT_GT(first->payload_use_count(), 1);
}

TEST(EncodedPacket, SharedPointerSharingKeepsThePacketAlive) {
  auto packet = EncodedPacket::create(0, 0, 0, PacketFlagNone,
                                      std::vector<std::uint8_t>{5});
  std::weak_ptr<const EncodedPacket> observer = packet;
  auto copy = packet;

  packet.reset();
  EXPECT_FALSE(observer.expired());

  copy.reset();
  EXPECT_TRUE(observer.expired());
}

TEST(EncodedPacket, SupportsAudioAndDataStreams) {
  const auto audio =
      EncodedPacket::create(1, 0, 0, PacketFlagNone,
                            std::vector<std::uint8_t>{0xAA}, MediaKind::Audio);
  const auto data =
      EncodedPacket::create(2, 0, 0, PacketFlagNone,
                            std::vector<std::uint8_t>{0xBB}, MediaKind::Data);

  EXPECT_EQ(audio->media_kind(), MediaKind::Audio);
  EXPECT_EQ(data->media_kind(), MediaKind::Data);
  EXPECT_FALSE(audio->is_keyframe());
}

TEST(EncodedPacket, EmptyPayloadIsAllowed) {
  const auto packet = EncodedPacket::create(0, 0, 0, PacketFlagNone,
                                            std::vector<std::uint8_t>{});
  EXPECT_EQ(packet->size(), 0u);
  EXPECT_EQ(packet->payload().data(), nullptr);
}
