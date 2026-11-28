// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_packet_map.hpp"

#include <vector>

namespace rs {

namespace {

__int128 round_div(__int128 numerator, __int128 denominator) {
  const __int128 half = denominator / 2;
  if (numerator >= 0) {
    return (numerator + half) / denominator;
  }
  return -((-numerator + half) / denominator);
}

}  // namespace

std::int64_t rescale_ts(std::int64_t value, std::int32_t from_num,
                        std::int32_t from_den, std::int32_t to_num,
                        std::int32_t to_den) {
  if (from_num <= 0 || from_den <= 0 || to_num <= 0 || to_den <= 0) {
    return value;
  }
  const __int128 numerator =
      static_cast<__int128>(value) * from_num * to_den;
  const __int128 denominator =
      static_cast<__int128>(from_den) * to_num;
  return static_cast<std::int64_t>(round_div(numerator, denominator));
}

bool is_b_frame(const FrameInfo& frame) {
  if (frame.keyframe || frame.kind != resaitrea::MediaKind::Video) {
    return false;
  }
  // Compare in the source timebase: rescaling first can turn PTS<DTS into a tie.
  return frame.pts < frame.dts;
}

std::int32_t stream_index_for(const FrameInfo& frame,
                              std::int32_t video_stream_index) {
  if (frame.kind == resaitrea::MediaKind::Video) {
    return video_stream_index;
  }
  return video_stream_index + 1 + frame.stream_index;
}

resaitrea::PacketPtr to_core_packet(const FrameInfo& frame) {
  const std::int64_t pts = rescale_ts(frame.pts, frame.timebase_num,
                                      frame.timebase_den, kPipelineTimebaseNum,
                                      kPipelineTimebaseDen);
  const std::int64_t dts = rescale_ts(frame.dts, frame.timebase_num,
                                      frame.timebase_den, kPipelineTimebaseNum,
                                      kPipelineTimebaseDen);

  std::uint32_t flags = resaitrea::PacketFlagNone;
  if (frame.keyframe) {
    flags |= resaitrea::PacketFlagKeyframe;
  }
  if (is_b_frame(frame)) {
    flags |= resaitrea::PacketFlagBFrame;
  }

  std::vector<std::uint8_t> bytes;
  if (frame.data != nullptr && frame.size > 0) {
    bytes.assign(frame.data, frame.data + frame.size);
  }
  return resaitrea::EncodedPacket::create(
      frame.stream_index, pts, dts, static_cast<resaitrea::PacketFlags>(flags),
      std::move(bytes), frame.kind);
}

}  // namespace rs
