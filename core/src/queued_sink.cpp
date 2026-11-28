// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/queued_sink.h"

#include <algorithm>
#include <utility>

namespace resaitrea {

QueuedSink::QueuedSink(std::string name, std::size_t max_queue)
    : name_(std::move(name)), max_queue_(max_queue == 0 ? 1 : max_queue) {}

QueuedSink::~QueuedSink() { stop_worker(); }

bool QueuedSink::on_packet(const PacketPtr& packet) {
  if (!packet) {
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!running_ || queue_.size() >= max_queue_) {
    ++refused_;
    return false;
  }
  queue_.push_back(packet);
  ++enqueued_;
  peak_depth_ = std::max(peak_depth_, queue_.size());
  work_cv_.notify_one();
  return true;
}

std::size_t QueuedSink::queue_depth() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return queue_.size();
}

std::string_view QueuedSink::name() const noexcept { return name_; }

QueuedSinkStats QueuedSink::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  QueuedSinkStats out;
  out.enqueued = enqueued_;
  out.sent = sent_;
  out.refused = refused_;
  out.failed = failed_;
  out.queue_depth = queue_.size();
  out.peak_queue_depth = peak_depth_;
  return out;
}

bool QueuedSink::flush(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(mutex_);
  return idle_cv_.wait_for(lock, timeout,
                           [this] { return queue_.empty() || !running_; });
}

bool QueuedSink::start(std::string* /*error*/) {
  start_worker();
  return true;
}

void QueuedSink::stop() { stop_worker(); }

void QueuedSink::start_worker() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (running_) {
    return;
  }
  stopping_ = false;
  running_ = true;
  worker_ = std::thread([this] { worker_loop(); });
}

void QueuedSink::stop_worker() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_) {
      return;
    }
    stopping_ = true;
    running_ = false;
  }
  work_cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
  on_worker_stopped();
  idle_cv_.notify_all();
}

bool QueuedSink::worker_running() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return running_;
}

void QueuedSink::worker_loop() {
  for (;;) {
    PacketPtr packet;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      work_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (queue_.empty()) {
        if (stopping_) {
          return;
        }
        continue;
      }
      packet = std::move(queue_.front());
      queue_.pop_front();
    }

    const bool ok = send_one(packet);

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (ok) {
        ++sent_;
      } else {
        ++failed_;
      }
      if (queue_.empty()) {
        idle_cv_.notify_all();
      }
    }
  }
}

}  // namespace resaitrea
