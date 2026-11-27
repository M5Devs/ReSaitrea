// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/packet_hub.h"

#include <algorithm>
#include <utility>

namespace resaitrea {

PacketHub::PacketHub(AdaptiveScheduler::Config config)
    : scheduler_(config) {}

PacketHub::~PacketHub() = default;

bool PacketHub::add_sink(std::shared_ptr<IPacketSink> sink, SinkRole role) {
  if (!sink) {
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& entry : entries_) {
    if (entry->sink.get() == sink.get()) {
      return false;
    }
    if (role == SinkRole::Primary && entry->role == SinkRole::Primary) {
      return false;
    }
  }

  auto entry = std::make_shared<Entry>();
  entry->sink = std::move(sink);
  entry->role = role;
  entries_.push_back(std::move(entry));
  return true;
}

bool PacketHub::remove_sink(IPacketSink* sink) {
  if (sink == nullptr) {
    return false;
  }

  std::shared_ptr<Entry> removed;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = std::find_if(
        entries_.begin(), entries_.end(),
        [sink](const std::shared_ptr<Entry>& entry) {
          return entry->sink.get() == sink;
        });
    if (it == entries_.end()) {
      return false;
    }
    removed = std::move(*it);
    entries_.erase(it);
  }

  scheduler_.forget(sink);
  return true;
}

bool PacketHub::set_sink_role(IPacketSink* sink, SinkRole role) {
  if (sink == nullptr) {
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  Entry* target = nullptr;
  for (const auto& entry : entries_) {
    if (entry->sink.get() == sink) {
      target = entry.get();
      continue;
    }
    if (role == SinkRole::Primary && entry->role == SinkRole::Primary) {
      return false;  // exactly one primary sink
    }
  }
  if (target == nullptr) {
    return false;
  }
  target->role = role;
  return true;
}

std::size_t PacketHub::sink_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

bool PacketHub::has_primary() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::any_of(entries_.begin(), entries_.end(),
                     [](const std::shared_ptr<Entry>& entry) {
                       return entry->role == SinkRole::Primary;
                     });
}

PacketHub::SinkRole PacketHub::role_of(const IPacketSink* sink) const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& entry : entries_) {
    if (entry->sink.get() == sink) {
      return entry->role;
    }
  }
  return SinkRole::Secondary;
}

std::vector<std::shared_ptr<PacketHub::Entry>> PacketHub::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_;
}

PacketHub::PublishResult PacketHub::publish(PacketPtr packet) {
  PublishResult result;
  if (!packet) {
    return result;
  }

  const auto entries = snapshot();
  published_.fetch_add(1, std::memory_order_relaxed);

  for (const auto& entry : entries) {
    const bool is_primary = entry->role == SinkRole::Primary;
    const AdaptiveScheduler::Action action =
        scheduler_.evaluate(*entry->sink, *packet, is_primary);

    if (action != AdaptiveScheduler::Action::Forward) {
      entry->dropped.fetch_add(1, std::memory_order_relaxed);
      dropped_.fetch_add(1, std::memory_order_relaxed);
      ++result.dropped;
      continue;
    }

    // The shared pointer is copied, not the payload: every sink observes the
    // same EncodedPacket instance.
    if (entry->sink->on_packet(packet)) {
      entry->delivered.fetch_add(1, std::memory_order_relaxed);
      forwarded_.fetch_add(1, std::memory_order_relaxed);
      ++result.forwarded;
    } else {
      entry->refused.fetch_add(1, std::memory_order_relaxed);
      refused_.fetch_add(1, std::memory_order_relaxed);
      ++result.refused;
    }
  }

  return result;
}

bool PacketHub::sink_stats(const IPacketSink* sink, SinkStats& out) const {
  if (sink == nullptr) {
    return false;
  }
  for (const auto& entry : snapshot()) {
    if (entry->sink.get() != sink) {
      continue;
    }
    out.name = std::string(entry->sink->name());
    out.role = entry->role;
    out.delivered = entry->delivered.load(std::memory_order_relaxed);
    out.dropped = entry->dropped.load(std::memory_order_relaxed);
    out.refused = entry->refused.load(std::memory_order_relaxed);
    out.queue_depth = entry->sink->queue_depth();
    out.congested = scheduler_.is_congested(entry->sink.get());
    return true;
  }
  return false;
}

PacketHub::Stats PacketHub::stats() const {
  Stats snapshot_stats;
  snapshot_stats.published = published_.load(std::memory_order_relaxed);
  snapshot_stats.forwarded = forwarded_.load(std::memory_order_relaxed);
  snapshot_stats.dropped = dropped_.load(std::memory_order_relaxed);
  snapshot_stats.refused = refused_.load(std::memory_order_relaxed);

  for (const auto& entry : snapshot()) {
    SinkStats sink_stats;
    sink_stats.name = std::string(entry->sink->name());
    sink_stats.role = entry->role;
    sink_stats.delivered = entry->delivered.load(std::memory_order_relaxed);
    sink_stats.dropped = entry->dropped.load(std::memory_order_relaxed);
    sink_stats.refused = entry->refused.load(std::memory_order_relaxed);
    sink_stats.queue_depth = entry->sink->queue_depth();
    sink_stats.congested = scheduler_.is_congested(entry->sink.get());
    snapshot_stats.sinks.push_back(std::move(sink_stats));
  }

  return snapshot_stats;
}

}  // namespace resaitrea
