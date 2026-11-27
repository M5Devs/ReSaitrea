// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_ENCODED_PACKET_H
#define RESAITREA_ENCODED_PACKET_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace resaitrea {

enum class MediaKind : std::uint8_t {
  Video = 0,
  Audio = 1,
  Data = 2,
};

enum PacketFlags : std::uint32_t {
  PacketFlagNone = 0u,
  PacketFlagKeyframe = 1u << 0,
  PacketFlagBFrame = 1u << 1,
};

// Encoded bytes. Abstract so a payload can be owned (decoder output copied into
// a vector) or borrowed (an OBS/JNI buffer wrapped with a release hook) without
// the rest of the core caring which. Held by shared_ptr, so several packets can
// reference one buffer with no copy.
class Payload {
 public:
  virtual ~Payload() = default;
  [[nodiscard]] virtual const std::uint8_t* data() const noexcept = 0;
  [[nodiscard]] virtual std::size_t size() const noexcept = 0;

  [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept {
    return {data(), size()};
  }
};

using PayloadBuffer = std::shared_ptr<const Payload>;

// Copies `bytes` into an owned payload.
PayloadBuffer make_payload(std::vector<std::uint8_t> bytes);

// Wraps memory owned by the caller. `releaser` (optional) runs when the last
// reference to the payload is dropped.
PayloadBuffer make_borrowed_payload(const std::uint8_t* data, std::size_t size,
                                    std::function<void()> releaser = {});

// An immutable encoded frame. Instances are only ever handed around as
// std::shared_ptr<const EncodedPacket>, which is what makes PacketHub's fan-out
// zero-copy: every sink receives the very same object.
class EncodedPacket {
 public:
  EncodedPacket(std::int32_t stream_index, std::int64_t pts, std::int64_t dts,
                PacketFlags flags, PayloadBuffer payload,
                MediaKind kind = MediaKind::Video);

  static std::shared_ptr<const EncodedPacket> create(
      std::int32_t stream_index, std::int64_t pts, std::int64_t dts,
      PacketFlags flags, PayloadBuffer payload,
      MediaKind kind = MediaKind::Video);

  static std::shared_ptr<const EncodedPacket> create(
      std::int32_t stream_index, std::int64_t pts, std::int64_t dts,
      PacketFlags flags, std::vector<std::uint8_t> payload,
      MediaKind kind = MediaKind::Video);

  EncodedPacket(const EncodedPacket&) = delete;
  EncodedPacket& operator=(const EncodedPacket&) = delete;

  [[nodiscard]] std::int32_t stream_index() const noexcept {
    return stream_index_;
  }
  [[nodiscard]] std::int64_t pts() const noexcept { return pts_; }
  [[nodiscard]] std::int64_t dts() const noexcept { return dts_; }
  [[nodiscard]] PacketFlags flags() const noexcept { return flags_; }
  [[nodiscard]] MediaKind media_kind() const noexcept { return media_kind_; }

  [[nodiscard]] bool is_keyframe() const noexcept {
    return (flags_ & PacketFlagKeyframe) != 0u;
  }
  [[nodiscard]] bool is_b_frame() const noexcept {
    return (flags_ & PacketFlagBFrame) != 0u;
  }
  // Keyframes are never droppable: a decoder that misses one cannot recover.
  [[nodiscard]] bool is_droppable() const noexcept {
    return is_b_frame() && !is_keyframe();
  }

  [[nodiscard]] const std::uint8_t* data() const noexcept {
    return payload_ ? payload_->data() : nullptr;
  }
  [[nodiscard]] std::size_t size() const noexcept {
    return payload_ ? payload_->size() : 0;
  }
  [[nodiscard]] std::span<const std::uint8_t> payload() const noexcept {
    return {data(), size()};
  }
  [[nodiscard]] const PayloadBuffer& payload_buffer() const noexcept {
    return payload_;
  }
  // Number of live references to the payload buffer (diagnostic aid).
  [[nodiscard]] long payload_use_count() const noexcept {
    return payload_ ? payload_.use_count() : 0;
  }

 private:
  const std::int32_t stream_index_;
  const std::int64_t pts_;
  const std::int64_t dts_;
  const PacketFlags flags_;
  const MediaKind media_kind_;
  const PayloadBuffer payload_;
};

}  // namespace resaitrea

#endif  // RESAITREA_ENCODED_PACKET_H
