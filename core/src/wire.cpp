// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/wire.h"

#include <cstring>

namespace resaitrea::wire {
namespace {

struct Header {
  std::uint32_t magic = 0;
  std::uint8_t version = 0;
  MessageType type = MessageType::Packet;
  MediaKind media_kind = MediaKind::Video;
  std::uint8_t reserved = 0;
  std::uint16_t flags = 0;
  std::uint16_t reserved2 = 0;
  std::int32_t stream_index = 0;
  std::int64_t pts = 0;
  std::int64_t dts = 0;
  std::uint32_t payload_size = 0;
};

void put_u16(std::uint8_t* out, std::uint16_t value) {
  out[0] = static_cast<std::uint8_t>(value & 0xFFu);
  out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void put_u32(std::uint8_t* out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
  }
}

void put_u64(std::uint8_t* out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
  }
}

std::uint16_t get_u16(const std::uint8_t* in) {
  return static_cast<std::uint16_t>(in[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[1]) << 8);
}

std::uint32_t get_u32(const std::uint8_t* in) {
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(in[i]) << (8 * i);
  }
  return value;
}

std::uint64_t get_u64(const std::uint8_t* in) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(in[i]) << (8 * i);
  }
  return value;
}

bool is_known_type(std::uint8_t raw) {
  switch (static_cast<MessageType>(raw)) {
    case MessageType::Packet:
    case MessageType::StreamStart:
    case MessageType::StreamEnd:
    case MessageType::KeepAlive:
      return true;
  }
  return false;
}

bool is_control(MessageType type) { return type != MessageType::Packet; }

// Parses and validates a header. Returns false when the frame must be rejected.
bool parse_header(const std::uint8_t* in, const Limits& limits, Header& out) {
  out.magic = get_u32(in);
  out.version = in[4];
  out.type = static_cast<MessageType>(in[5]);
  out.media_kind = static_cast<MediaKind>(in[6]);
  out.reserved = in[7];
  out.flags = get_u16(in + 8);
  out.reserved2 = get_u16(in + 10);
  out.stream_index = static_cast<std::int32_t>(get_u32(in + 12));
  out.pts = static_cast<std::int64_t>(get_u64(in + 16));
  out.dts = static_cast<std::int64_t>(get_u64(in + 24));
  out.payload_size = get_u32(in + 32);

  if (out.magic != kMagic || out.version != kVersion) {
    return false;
  }
  if (!is_known_type(in[5])) {
    return false;
  }
  if (out.reserved != 0 || out.reserved2 != 0) {
    return false;
  }
  if (static_cast<std::uint8_t>(out.media_kind) > 2u) {
    return false;
  }
  if (out.payload_size > limits.max_payload) {
    return false;
  }
  // Control messages are header-only; a payload would desynchronise the stream.
  if (is_control(out.type) && out.payload_size != 0) {
    return false;
  }
  return true;
}

std::vector<std::uint8_t> encode_header(const Header& header,
                                        std::size_t payload_size) {
  std::vector<std::uint8_t> out(kHeaderSize + payload_size);
  std::uint8_t* p = out.data();
  put_u32(p, header.magic);
  p[4] = header.version;
  p[5] = static_cast<std::uint8_t>(header.type);
  p[6] = static_cast<std::uint8_t>(header.media_kind);
  p[7] = 0;
  put_u16(p + 8, header.flags);
  put_u16(p + 10, 0);
  put_u32(p + 12, static_cast<std::uint32_t>(header.stream_index));
  put_u64(p + 16, static_cast<std::uint64_t>(header.pts));
  put_u64(p + 24, static_cast<std::uint64_t>(header.dts));
  put_u32(p + 32, static_cast<std::uint32_t>(payload_size));
  return out;
}

}  // namespace

std::shared_ptr<const EncodedPacket> Frame::to_packet() const {
  if (!is_packet()) {
    return nullptr;
  }
  return EncodedPacket::create(stream_index, pts, dts, flags, payload,
                               media_kind);
}

std::vector<std::uint8_t> encode_packet(const EncodedPacket& packet,
                                        Limits limits) {
  if (packet.size() > limits.max_payload) {
    return {};
  }
  Header header;
  header.magic = kMagic;
  header.version = kVersion;
  header.type = MessageType::Packet;
  header.media_kind = packet.media_kind();
  header.flags = static_cast<std::uint16_t>(packet.flags());
  header.stream_index = packet.stream_index();
  header.pts = packet.pts();
  header.dts = packet.dts();

  auto out = encode_header(header, packet.size());
  if (packet.size() > 0) {
    std::memcpy(out.data() + kHeaderSize, packet.data(), packet.size());
  }
  return out;
}

std::vector<std::uint8_t> encode_control(MessageType type, Limits limits) {
  (void)limits;
  if (!is_control(type)) {
    return {};
  }
  Header header;
  header.magic = kMagic;
  header.version = kVersion;
  header.type = type;
  return encode_header(header, 0);
}

Status decode(std::span<const std::uint8_t> data, Frame& out, Limits limits) {
  if (data.size() < kHeaderSize) {
    return Status::NeedMoreData;
  }

  Header header;
  if (!parse_header(data.data(), limits, header)) {
    return Status::Malformed;
  }
  if (data.size() < kHeaderSize + header.payload_size) {
    return Status::NeedMoreData;
  }

  out.type = header.type;
  out.flags = static_cast<PacketFlags>(header.flags);
  out.media_kind = header.media_kind;
  out.stream_index = header.stream_index;
  out.pts = header.pts;
  out.dts = header.dts;
  out.payload.reset();

  if (header.payload_size > 0) {
    const std::uint8_t* begin = data.data() + kHeaderSize;
    out.payload = make_payload(
        std::vector<std::uint8_t>(begin, begin + header.payload_size));
  } else if (header.type == MessageType::Packet) {
    // Distinguish "empty payload" from "no payload at all".
    out.payload = make_payload(std::vector<std::uint8_t>{});
  }
  return Status::Ok;
}

FrameReader::FrameReader(Limits limits) : limits_(limits) {}

void FrameReader::append(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr || size == 0) {
    return;
  }
  if (read_offset_ > 0) {
    compact();
  }
  buffer_.insert(buffer_.end(), data, data + size);
}

Status FrameReader::next(Frame& out) {
  if (failed_) {
    return Status::Malformed;
  }

  if (buffer_.size() - read_offset_ < kHeaderSize) {
    return Status::NeedMoreData;
  }
  const std::span<const std::uint8_t> available(buffer_.data() + read_offset_,
                                                buffer_.size() - read_offset_);

  Header header;
  if (!parse_header(available.data(), limits_, header)) {
    failed_ = true;
    return Status::Malformed;
  }

  const std::size_t frame_size = kHeaderSize + header.payload_size;
  if (available.size() < frame_size) {
    return Status::NeedMoreData;
  }

  const Status status = decode(available.first(frame_size), out, limits_);
  if (status != Status::Ok) {
    failed_ = true;
    return Status::Malformed;
  }

  read_offset_ += frame_size;
  ++frames_decoded_;
  compact();
  return Status::Ok;
}

void FrameReader::reset() {
  buffer_.clear();
  read_offset_ = 0;
  failed_ = false;
  frames_decoded_ = 0;
}

void FrameReader::compact() {
  if (read_offset_ == 0) {
    return;
  }
  if (read_offset_ >= buffer_.size()) {
    buffer_.clear();
    read_offset_ = 0;
    return;
  }
  // Only pay for the move when the consumed prefix is worth reclaiming.
  if (read_offset_ >= 4096 || read_offset_ * 2 >= buffer_.size()) {
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(read_offset_));
    read_offset_ = 0;
  }
}

}  // namespace resaitrea::wire
