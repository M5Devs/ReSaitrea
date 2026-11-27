// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_PACKET_SINK_H
#define RESAITREA_PACKET_SINK_H

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "resaitrea/encoded_packet.h"

namespace resaitrea {

using PacketPtr = std::shared_ptr<const EncodedPacket>;

// A destination for encoded packets: a local muxer, an RTMP/SRT/WSS output, ...
//
// PacketHub calls on_packet() from whichever thread published the packet, so
// implementations must be thread-safe. The packet is shared with every other
// sink; sinks must not mutate it (it is const).
class IPacketSink {
 public:
  virtual ~IPacketSink() = default;

  // Returns true when the packet was accepted. Returning false counts as a
  // refusal and is reported in the hub statistics; the hub keeps fanning out to
  // the remaining sinks either way.
  virtual bool on_packet(const PacketPtr& packet) = 0;

  // Current send-queue depth. This is the backpressure signal the
  // AdaptiveScheduler reads to decide whether to shed B-frames. Sinks that
  // cannot report depth may leave the default (always zero = never congested).
  [[nodiscard]] virtual std::size_t queue_depth() const noexcept { return 0; }

  // Human readable label, used in statistics and logs.
  [[nodiscard]] virtual std::string_view name() const noexcept {
    return "sink";
  }
};

}  // namespace resaitrea

#endif  // RESAITREA_PACKET_SINK_H
