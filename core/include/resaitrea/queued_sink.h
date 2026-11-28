// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_QUEUED_SINK_H
#define RESAITREA_QUEUED_SINK_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "resaitrea/packet_sink.h"

namespace resaitrea {

struct QueuedSinkStats {
  std::uint64_t enqueued = 0;
  std::uint64_t sent = 0;
  std::uint64_t refused = 0;  // queue full, or the sink is not started
  std::uint64_t failed = 0;   // the transport rejected the packet
  std::size_t queue_depth = 0;
  std::size_t peak_queue_depth = 0;
};

// Base class for transports whose send path can block (network I/O, muxing).
//
// Publishing must stay cheap because PacketHub calls sinks from the encoder
// thread, so on_packet() only pushes onto a bounded queue and a worker thread
// performs the actual send. queue_depth() exposes that queue, which is exactly
// the backpressure signal AdaptiveScheduler uses to shed B-frames on secondary
// sinks. A full queue refuses the packet (counted, never blocked on).
class QueuedSink : public IPacketSink {
 public:
  QueuedSink(std::string name, std::size_t max_queue);
  ~QueuedSink() override;

  QueuedSink(const QueuedSink&) = delete;
  QueuedSink& operator=(const QueuedSink&) = delete;

  bool on_packet(const PacketPtr& packet) override;
  [[nodiscard]] std::size_t queue_depth() const noexcept override;
  [[nodiscard]] std::string_view name() const noexcept override;
  [[nodiscard]] QueuedSinkStats stats() const;

  // Waits until the queue is empty. Returns false on timeout.
  bool flush(std::chrono::milliseconds timeout = std::chrono::seconds(5));

  // Lifecycle for code that builds sinks generically (plugins, relay). The
  // defaults only start/stop the worker; transports override them to open and
  // close their connection around it.
  virtual bool start(std::string* error = nullptr);
  virtual void stop();

 protected:
  void start_worker();
  void stop_worker();

  [[nodiscard]] bool worker_running() const;

  // Sends one packet on the worker thread. Blocking is allowed. Returning false
  // marks the packet as failed but keeps the worker alive.
  virtual bool send_one(const PacketPtr& packet) = 0;

  // Called on the worker thread right after stop_worker() has joined, e.g. to
  // write a container trailer.
  virtual void on_worker_stopped() {}

 private:
  void worker_loop();

  const std::string name_;
  const std::size_t max_queue_;

  mutable std::mutex mutex_;
  std::condition_variable work_cv_;
  std::condition_variable idle_cv_;
  std::deque<PacketPtr> queue_;
  bool running_ = false;
  bool stopping_ = false;
  std::thread worker_;

  std::uint64_t enqueued_ = 0;
  std::uint64_t sent_ = 0;
  std::uint64_t refused_ = 0;
  std::uint64_t failed_ = 0;
  std::size_t peak_depth_ = 0;
};

}  // namespace resaitrea

#endif  // RESAITREA_QUEUED_SINK_H
