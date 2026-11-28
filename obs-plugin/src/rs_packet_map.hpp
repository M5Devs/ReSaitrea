// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_PACKET_MAP_HPP
#define RESAITREA_OBS_RS_PACKET_MAP_HPP

#include <cstddef>
#include <cstdint>

#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_sink.h"

namespace rs {

// Packet timebase shared by the OBS plugin, the wire protocol and the relay.
// RSWire carries bare timestamps, so both ends agree on milliseconds.
inline constexpr int kPipelineTimebaseNum = 1;
inline constexpr int kPipelineTimebaseDen = 1000;

// One encoded frame as delivered by the host application (OBS). Deliberately
// free of any libobs types so the conversion is unit testable.
struct FrameInfo {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
  std::int64_t pts = 0;
  std::int64_t dts = 0;
  std::int32_t timebase_num = kPipelineTimebaseNum;
  std::int32_t timebase_den = kPipelineTimebaseDen;
  bool keyframe = false;
  std::int32_t stream_index = 0;
  resaitrea::MediaKind kind = resaitrea::MediaKind::Video;
};

// Rescales `value` from one timebase to another, rounding to nearest. Returns
// `value` unchanged when a timebase is unusable (host misconfiguration).
std::int64_t rescale_ts(std::int64_t value, std::int32_t from_num,
                        std::int32_t from_den, std::int32_t to_num,
                        std::int32_t to_den);

// A non-keyframe whose presentation time precedes its decode time in a stream
// that reorders frames (PTS < DTS) can only be a B-frame.
bool is_b_frame(const FrameInfo& frame);

// Copies the host buffer into an immutable core packet, converting timestamps
// to the pipeline timebase and deriving the B-frame flag.
resaitrea::PacketPtr to_core_packet(const FrameInfo& frame);

// Video goes to `video_stream_index`; audio track `n` goes to index+n+1.
std::int32_t stream_index_for(const FrameInfo& frame,
                              std::int32_t video_stream_index);

}  // namespace rs

#endif  // RESAITREA_OBS_RS_PACKET_MAP_HPP
