// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_PACKET_HUB_H
#define RESAITREA_PACKET_HUB_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "resaitrea/adaptive_scheduler.h"
#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_sink.h"

namespace resaitrea {

// Thread-safe fan-out hub: encode once, deliver the same shared packet to every
// attached sink. Nothing is copied on the delivery path - each sink receives the
// identical std::shared_ptr<const EncodedPacket>.
class PacketHub {
 public:
  enum class SinkRole {
    Secondary,  // subject to B-frame shedding under backpressure
    Primary,    // always receives everything
  };

  struct PublishResult {
    std::size_t forwarded = 0;
    std::size_t dropped = 0;
    std::size_t refused = 0;  // sink rejected the packet
  };

  struct SinkStats {
    std::string name;
    SinkRole role = SinkRole::Secondary;
    std::uint64_t delivered = 0;
    std::uint64_t dropped = 0;
    std::uint64_t refused = 0;
    std::size_t queue_depth = 0;
    bool congested = false;
  };

  struct Stats {
    std::uint64_t published = 0;
    std::uint64_t forwarded = 0;
    std::uint64_t dropped = 0;
    std::uint64_t refused = 0;
    std::vector<SinkStats> sinks;
  };

  explicit PacketHub(AdaptiveScheduler::Config config = {});
  ~PacketHub();

  PacketHub(const PacketHub&) = delete;
  PacketHub& operator=(const PacketHub&) = delete;

  // Attaches a sink. Returns false when the sink is null, already attached, or
  // when a second primary sink is requested. `role` may be changed later with
  // set_sink_role().
  bool add_sink(std::shared_ptr<IPacketSink> sink,
                SinkRole role = SinkRole::Secondary);
  bool remove_sink(IPacketSink* sink);
  bool set_sink_role(IPacketSink* sink, SinkRole role);

  [[nodiscard]] std::size_t sink_count() const;
  [[nodiscard]] bool has_primary() const;
  [[nodiscard]] SinkRole role_of(const IPacketSink* sink) const;

  // Fan-out. Takes ownership of the shared pointer; the caller keeps its own
  // reference if it needs one. Safe to call from several threads at once.
  PublishResult publish(PacketPtr packet);

  [[nodiscard]] Stats stats() const;

  // Fills `out` with the statistics of one attached sink. Returns false when the
  // sink is not attached.
  bool sink_stats(const IPacketSink* sink, SinkStats& out) const;
  [[nodiscard]] AdaptiveScheduler& scheduler() noexcept { return scheduler_; }
  [[nodiscard]] const AdaptiveScheduler& scheduler() const noexcept {
    return scheduler_;
  }

 private:
  struct Entry {
    std::shared_ptr<IPacketSink> sink;
    SinkRole role;
    std::atomic<std::uint64_t> delivered{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> refused{0};
  };

  // Copies the sink list so user callbacks run outside the lock (a sink may
  // call back into the hub, e.g. to detach itself, without deadlocking).
  [[nodiscard]] std::vector<std::shared_ptr<Entry>> snapshot() const;

  mutable std::mutex mutex_;
  std::vector<std::shared_ptr<Entry>> entries_;
  AdaptiveScheduler scheduler_;
  std::atomic<std::uint64_t> published_{0};
  std::atomic<std::uint64_t> forwarded_{0};
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> refused_{0};
};

}  // namespace resaitrea

#endif  // RESAITREA_PACKET_HUB_H
