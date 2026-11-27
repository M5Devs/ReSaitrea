// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/encoded_packet.h"

#include <utility>

namespace resaitrea {
namespace {

class VectorPayload final : public Payload {
 public:
  explicit VectorPayload(std::vector<std::uint8_t> bytes)
      : bytes_(std::move(bytes)) {}

  [[nodiscard]] const std::uint8_t* data() const noexcept override {
    return bytes_.data();
  }
  [[nodiscard]] std::size_t size() const noexcept override {
    return bytes_.size();
  }

 private:
  const std::vector<std::uint8_t> bytes_;
};

class BorrowedPayload final : public Payload {
 public:
  BorrowedPayload(const std::uint8_t* data, std::size_t size,
                  std::function<void()> releaser)
      : data_(data), size_(size), releaser_(std::move(releaser)) {}

  ~BorrowedPayload() override {
    if (releaser_) {
      releaser_();
    }
  }

  [[nodiscard]] const std::uint8_t* data() const noexcept override {
    return data_;
  }
  [[nodiscard]] std::size_t size() const noexcept override { return size_; }

 private:
  const std::uint8_t* data_;
  const std::size_t size_;
  std::function<void()> releaser_;
};

}  // namespace

PayloadBuffer make_payload(std::vector<std::uint8_t> bytes) {
  return std::make_shared<const VectorPayload>(std::move(bytes));
}

PayloadBuffer make_borrowed_payload(const std::uint8_t* data, std::size_t size,
                                    std::function<void()> releaser) {
  return std::make_shared<const BorrowedPayload>(data, size,
                                                 std::move(releaser));
}

EncodedPacket::EncodedPacket(std::int32_t stream_index, std::int64_t pts,
                             std::int64_t dts, PacketFlags flags,
                             PayloadBuffer payload, MediaKind kind)
    : stream_index_(stream_index),
      pts_(pts),
      dts_(dts),
      flags_(flags),
      media_kind_(kind),
      payload_(std::move(payload)) {}

std::shared_ptr<const EncodedPacket> EncodedPacket::create(
    std::int32_t stream_index, std::int64_t pts, std::int64_t dts,
    PacketFlags flags, PayloadBuffer payload, MediaKind kind) {
  return std::make_shared<const EncodedPacket>(stream_index, pts, dts, flags,
                                               std::move(payload), kind);
}

std::shared_ptr<const EncodedPacket> EncodedPacket::create(
    std::int32_t stream_index, std::int64_t pts, std::int64_t dts,
    PacketFlags flags, std::vector<std::uint8_t> payload, MediaKind kind) {
  return create(stream_index, pts, dts, flags, make_payload(std::move(payload)),
                kind);
}

}  // namespace resaitrea
