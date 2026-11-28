// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/wire.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

using resaitrea::EncodedPacket;
using resaitrea::MediaKind;
using resaitrea::PacketFlagBFrame;
using resaitrea::PacketFlagKeyframe;
using resaitrea::PacketFlagNone;
using resaitrea::wire::Frame;
using resaitrea::wire::FrameReader;
using resaitrea::wire::Limits;
using resaitrea::wire::MessageType;
using resaitrea::wire::Status;

namespace {

std::shared_ptr<const EncodedPacket> sample_packet(
    std::size_t payload_size = 16) {
  std::vector<std::uint8_t> payload(payload_size);
  for (std::size_t i = 0; i < payload_size; ++i) {
    payload[i] = static_cast<std::uint8_t>(i * 7 + 1);
  }
  return EncodedPacket::create(3, 90000, 87000, PacketFlagKeyframe, payload,
                               MediaKind::Video);
}

}  // namespace

TEST(Wire, PacketRoundTripsThroughEncodeDecode) {
  const auto packet = sample_packet(64);
  const auto encoded = resaitrea::wire::encode_packet(*packet);
  ASSERT_EQ(encoded.size(), resaitrea::wire::kHeaderSize + packet->size());

  Frame frame;
  ASSERT_EQ(resaitrea::wire::decode(encoded, frame), Status::Ok);
  EXPECT_EQ(frame.type, MessageType::Packet);
  EXPECT_EQ(frame.stream_index, 3);
  EXPECT_EQ(frame.pts, 90000);
  EXPECT_EQ(frame.dts, 87000);
  EXPECT_EQ(frame.flags, PacketFlagKeyframe);
  EXPECT_EQ(frame.media_kind, MediaKind::Video);
  ASSERT_NE(frame.payload, nullptr);
  ASSERT_EQ(frame.payload->size(), packet->size());
  EXPECT_EQ(std::memcmp(frame.payload->data(), packet->data(), packet->size()),
            0);

  const auto rebuilt = frame.to_packet();
  ASSERT_NE(rebuilt, nullptr);
  EXPECT_EQ(rebuilt->stream_index(), packet->stream_index());
  EXPECT_EQ(rebuilt->pts(), packet->pts());
  EXPECT_EQ(rebuilt->dts(), packet->dts());
  EXPECT_TRUE(rebuilt->is_keyframe());
}

TEST(Wire, RoundTripsEveryFlagCombinationAndMediaKind) {
  const std::vector<resaitrea::PacketFlags> flags{
      PacketFlagNone, PacketFlagKeyframe, PacketFlagBFrame,
      static_cast<resaitrea::PacketFlags>(PacketFlagKeyframe | PacketFlagBFrame)};
  const std::vector<MediaKind> kinds{MediaKind::Video, MediaKind::Audio,
                                     MediaKind::Data};

  for (const auto flag : flags) {
    for (const auto kind : kinds) {
      const auto packet = EncodedPacket::create(
          -2, -1, -5, flag, std::vector<std::uint8_t>{1, 2, 3}, kind);
      Frame frame;
      ASSERT_EQ(resaitrea::wire::decode(resaitrea::wire::encode_packet(*packet),
                                        frame),
                Status::Ok);
      EXPECT_EQ(frame.flags, flag);
      EXPECT_EQ(frame.media_kind, kind);
      EXPECT_EQ(frame.stream_index, -2);
      EXPECT_EQ(frame.pts, -1);
      EXPECT_EQ(frame.dts, -5);
    }
  }
}

TEST(Wire, EmptyPayloadPacketIsValid) {
  const auto packet = EncodedPacket::create(0, 0, 0, PacketFlagNone,
                                            std::vector<std::uint8_t>{});
  const auto encoded = resaitrea::wire::encode_packet(*packet);
  ASSERT_EQ(encoded.size(), resaitrea::wire::kHeaderSize);

  Frame frame;
  ASSERT_EQ(resaitrea::wire::decode(encoded, frame), Status::Ok);
  EXPECT_TRUE(frame.is_packet());
  ASSERT_NE(frame.payload, nullptr);
  EXPECT_EQ(frame.payload->size(), 0u);
}

TEST(Wire, ControlFramesRoundTripAndCarryNoPayload) {
  for (const auto type : {MessageType::StreamStart, MessageType::StreamEnd,
                          MessageType::KeepAlive}) {
    const auto encoded = resaitrea::wire::encode_control(type);
    ASSERT_EQ(encoded.size(), resaitrea::wire::kHeaderSize);

    Frame frame;
    ASSERT_EQ(resaitrea::wire::decode(encoded, frame), Status::Ok);
    EXPECT_EQ(frame.type, type);
    EXPECT_FALSE(frame.is_packet());
    EXPECT_EQ(frame.to_packet(), nullptr);
  }
  // A packet type is not a control message.
  EXPECT_TRUE(resaitrea::wire::encode_control(MessageType::Packet).empty());
}

TEST(Wire, RejectsOversizedPayloadOnEncode) {
  const auto packet = sample_packet(64);
  Limits limits;
  limits.max_payload = 8;
  EXPECT_TRUE(resaitrea::wire::encode_packet(*packet, limits).empty());
}

TEST(Wire, ReaderHandlesArbitraryChunking) {
  const auto first = sample_packet(40);
  const auto second = EncodedPacket::create(1, 10, 10, PacketFlagBFrame,
                                            std::vector<std::uint8_t>{9, 9});

  std::vector<std::uint8_t> stream = resaitrea::wire::encode_packet(*first);
  const auto second_bytes = resaitrea::wire::encode_packet(*second);
  stream.insert(stream.end(), second_bytes.begin(), second_bytes.end());
  const auto control = resaitrea::wire::encode_control(MessageType::KeepAlive);
  stream.insert(stream.end(), control.begin(), control.end());

  FrameReader reader;
  std::vector<Frame> frames;
  Frame frame;

  // Feed the whole stream one byte at a time: the reader must never lose
  // synchronisation across header or payload boundaries.
  for (std::size_t i = 0; i < stream.size(); ++i) {
    reader.append(&stream[i], 1);
    while (reader.next(frame) == Status::Ok) {
      frames.push_back(frame);
    }
    ASSERT_FALSE(reader.failed());
  }

  ASSERT_EQ(frames.size(), 3u);
  EXPECT_EQ(frames[0].pts, first->pts());
  EXPECT_EQ(frames[0].payload->size(), first->size());
  EXPECT_EQ(frames[1].flags, PacketFlagBFrame);
  EXPECT_EQ(frames[2].type, MessageType::KeepAlive);
  EXPECT_EQ(reader.frames_decoded(), 3u);
  EXPECT_EQ(reader.buffered(), 0u);
}

TEST(Wire, ReaderReturnsNeedMoreDataForPartialFrame) {
  const auto packet = sample_packet(32);
  const auto encoded = resaitrea::wire::encode_packet(*packet);

  FrameReader reader;
  Frame frame;

  reader.append(encoded.data(), 10);  // partial header
  EXPECT_EQ(reader.next(frame), Status::NeedMoreData);

  reader.append(encoded.data() + 10, resaitrea::wire::kHeaderSize - 10);
  EXPECT_EQ(reader.next(frame), Status::NeedMoreData);  // header, no payload

  reader.append(encoded.data() + resaitrea::wire::kHeaderSize,
                encoded.size() - resaitrea::wire::kHeaderSize);
  EXPECT_EQ(reader.next(frame), Status::Ok);
  EXPECT_EQ(frame.payload->size(), packet->size());
}

TEST(Wire, ReaderDetectsMalformedHeaders) {
  const auto good = resaitrea::wire::encode_packet(*sample_packet(8));

  const auto mutate = [&](std::size_t offset, std::uint8_t value) {
    auto copy = good;
    copy[offset] = value;
    return copy;
  };

  struct Case {
    std::vector<std::uint8_t> bytes;
    const char* what;
  };
  const std::vector<Case> cases{
      {mutate(0, 0x00), "bad magic"},
      {mutate(4, 9), "unsupported version"},
      {mutate(5, 0), "unknown message type"},
      {mutate(5, 200), "out of range message type"},
      {mutate(6, 7), "unknown media kind"},
      {mutate(7, 1), "non-zero reserved byte"},
      {mutate(10, 1), "non-zero reserved word"},
  };

  for (const auto& test_case : cases) {
    FrameReader reader;
    Frame frame;
    reader.append(test_case.bytes.data(), test_case.bytes.size());
    EXPECT_EQ(reader.next(frame), Status::Malformed) << test_case.what;
    EXPECT_TRUE(reader.failed()) << test_case.what;
    // The failure is latched: no further frames can be trusted.
    EXPECT_EQ(reader.next(frame), Status::Malformed) << test_case.what;
  }
}

TEST(Wire, ReaderRejectsPayloadBeyondLimit) {
  auto encoded = resaitrea::wire::encode_packet(*sample_packet(64));
  // Claim a payload larger than the receiver accepts.
  encoded[32] = 0xFF;
  encoded[33] = 0xFF;

  Limits limits;
  limits.max_payload = 1024;
  FrameReader reader(limits);
  Frame frame;
  reader.append(encoded.data(), encoded.size());
  EXPECT_EQ(reader.next(frame), Status::Malformed);
  EXPECT_TRUE(reader.failed());
}

TEST(Wire, ReaderRejectsControlFrameWithPayload) {
  auto encoded = resaitrea::wire::encode_control(MessageType::KeepAlive);
  // Declare a 4-byte payload on a control message.
  encoded[32] = 4;
  encoded.insert(encoded.end(), {1, 2, 3, 4});

  FrameReader reader;
  Frame frame;
  reader.append(encoded.data(), encoded.size());
  EXPECT_EQ(reader.next(frame), Status::Malformed);
}

TEST(Wire, ReaderResetRecoversFromFailure) {
  FrameReader reader;
  Frame frame;
  const std::vector<std::uint8_t> garbage(8, 0xAB);
  reader.append(garbage.data(), garbage.size());
  EXPECT_EQ(reader.next(frame), Status::NeedMoreData);  // not even a header

  std::vector<std::uint8_t> bad_header(resaitrea::wire::kHeaderSize, 0x00);
  reader.append(bad_header.data(), bad_header.size());
  EXPECT_EQ(reader.next(frame), Status::Malformed);

  reader.reset();
  EXPECT_FALSE(reader.failed());
  EXPECT_EQ(reader.buffered(), 0u);

  const auto good = resaitrea::wire::encode_packet(*sample_packet(8));
  reader.append(good.data(), good.size());
  EXPECT_EQ(reader.next(frame), Status::Ok);
}

TEST(Wire, ReaderDecodesManyFramesFromOneChunk) {
  std::vector<std::uint8_t> stream;
  for (int i = 0; i < 100; ++i) {
    const auto packet = EncodedPacket::create(
        i % 3, i, i - 1, i == 0 ? PacketFlagKeyframe : PacketFlagBFrame,
        std::vector<std::uint8_t>(static_cast<std::size_t>(i), 0x5A));
    const auto encoded = resaitrea::wire::encode_packet(*packet);
    stream.insert(stream.end(), encoded.begin(), encoded.end());
  }

  FrameReader reader;
  Frame frame;
  reader.append(stream.data(), stream.size());

  int decoded = 0;
  while (reader.next(frame) == Status::Ok) {
    EXPECT_EQ(frame.pts, decoded);
    EXPECT_EQ(frame.payload->size(), static_cast<std::size_t>(decoded));
    ++decoded;
  }
  EXPECT_EQ(decoded, 100);
  EXPECT_EQ(reader.buffered(), 0u);
}
