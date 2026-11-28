// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_WIRE_H
#define RESAITREA_WIRE_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "resaitrea/encoded_packet.h"

namespace resaitrea::wire {

// RSWire, the ReSaitrea tunnel protocol (version 1).
//
// Every message is a fixed 36-byte header followed by `payload_size` bytes:
//
//   0  uint32 magic          'RSW1' (0x31575352 little-endian)
//   4  uint8  version        1
//   5  uint8  type           MessageType
//   6  uint8  media_kind     MediaKind
//   7  uint8  reserved       must be 0
//   8  uint16 flags          PacketFlags
//  10  uint16 reserved2      must be 0
//  12  int32  stream_index
//  16  int64  pts
//  24  int64  dts
//  32  uint32 payload_size   <= Limits::max_payload
//
// All integers are little-endian. The same framing is used over WebSocket
// binary messages, SRT and any other byte stream, so a peer can decode with one
// FrameReader regardless of the transport.
constexpr std::uint32_t kMagic = 0x31575352u;  // "RSW1"
constexpr std::uint8_t kVersion = 1;
constexpr std::size_t kHeaderSize = 36;
constexpr std::size_t kDefaultMaxPayload = 8u * 1024u * 1024u;  // 8 MiB

enum class MessageType : std::uint8_t {
  Packet = 1,       // one EncodedPacket
  StreamStart = 2,  // control, no payload
  StreamEnd = 3,    // control, no payload
  KeepAlive = 4,    // control, no payload
};

struct Limits {
  std::size_t max_payload = kDefaultMaxPayload;
};

// A decoded message. `payload` is only set for MessageType::Packet.
struct Frame {
  MessageType type = MessageType::Packet;
  PacketFlags flags = PacketFlagNone;
  MediaKind media_kind = MediaKind::Video;
  std::int32_t stream_index = 0;
  std::int64_t pts = 0;
  std::int64_t dts = 0;
  PayloadBuffer payload;

  [[nodiscard]] bool is_packet() const noexcept {
    return type == MessageType::Packet;
  }
  // Builds the immutable packet; null when the frame is not a packet.
  [[nodiscard]] std::shared_ptr<const EncodedPacket> to_packet() const;
};

// Serialises one packet. Returns an empty vector when the payload exceeds
// `limits.max_payload` (never emit a frame a peer must reject).
std::vector<std::uint8_t> encode_packet(const EncodedPacket& packet,
                                        Limits limits = {});

// Serialises a control message (no payload). Returns an empty vector when
// `type` is not a control type.
std::vector<std::uint8_t> encode_control(MessageType type, Limits limits = {});

enum class Status {
  Ok,            // one complete frame was decoded
  NeedMoreData,  // the buffer does not hold a whole frame yet
  Malformed,     // the stream is corrupt; the peer must be disconnected
};

// Decodes the first frame of `data`. Trailing bytes are ignored, so this is
// also usable for one-message-per-frame transports.
Status decode(std::span<const std::uint8_t> data, Frame& out,
              Limits limits = {});

// Incremental decoder for byte streams. Feed arbitrary chunks (a WebSocket
// message, an SRT read, half a header, ...) and pull complete frames. Once a
// malformed header is seen the reader latches into the failed state: `next()`
// keeps returning Malformed until reset(), which is what a transport should do
// before dropping the connection.
class FrameReader {
 public:
  explicit FrameReader(Limits limits = {});

  void append(const std::uint8_t* data, std::size_t size);
  void append(std::span<const std::uint8_t> data) {
    append(data.data(), data.size());
  }

  Status next(Frame& out);

  [[nodiscard]] bool failed() const noexcept { return failed_; }
  [[nodiscard]] std::size_t buffered() const noexcept {
    return buffer_.size() - read_offset_;
  }
  [[nodiscard]] std::uint64_t frames_decoded() const noexcept {
    return frames_decoded_;
  }
  void reset();

 private:
  void compact();

  const Limits limits_;
  std::vector<std::uint8_t> buffer_;
  std::size_t read_offset_ = 0;
  bool failed_ = false;
  std::uint64_t frames_decoded_ = 0;
};

}  // namespace resaitrea::wire

#endif  // RESAITREA_WIRE_H
