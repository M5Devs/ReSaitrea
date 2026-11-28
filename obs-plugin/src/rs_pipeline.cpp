// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <utility>

#include "resaitrea/ffmpeg_mux_sink.h"
#include "resaitrea/packet_hub.h"
#include "resaitrea/redact.h"
#include "resaitrea/srt_transport.h"
#include "resaitrea/websocket_transport.h"

namespace rs {

namespace {

constexpr auto kDrainTimeout = std::chrono::milliseconds(3000);

std::shared_ptr<resaitrea::QueuedSink> make_websocket_sink(const TargetConfig& target) {
  resaitrea::WebSocketSinkConfig config;
  config.url = target.url;
  config.token = target.token;
  config.max_queue = target.max_queue;
  return std::make_shared<resaitrea::WebSocketSink>(std::move(config));
}

std::shared_ptr<resaitrea::QueuedSink> make_srt_sink(const TargetConfig& target) {
  resaitrea::SrtSinkConfig config;
  config.url = target.url;
  config.max_queue = target.max_queue;
  return std::make_shared<resaitrea::SrtSink>(std::move(config));
}

std::shared_ptr<resaitrea::QueuedSink> make_ffmpeg_sink(const TargetConfig& target) {
  resaitrea::FFmpegMuxConfig config;
  config.url = target.url;
  config.format = target.format;
  config.video_codec = target.video_codec;
  config.video_stream_index = target.video_stream_index;
  config.time_base_num = kPipelineTimebaseNum;
  config.time_base_den = kPipelineTimebaseDen;
  config.max_queue = std::max<std::size_t>(target.max_queue, 1);
  config.extradata = target.extradata;
  return std::make_shared<resaitrea::FFmpegMuxSink>(std::move(config));
}

}  // namespace

std::shared_ptr<resaitrea::QueuedSink> make_transport_sink(
    const TargetConfig& target, std::string* error) {
  switch (target.kind) {
    case TargetKind::WebSocket:
      return make_websocket_sink(target);
    case TargetKind::Srt:
      return make_srt_sink(target);
    case TargetKind::Ffmpeg:
      break;
  }
  if (target.url.empty()) {
    if (error != nullptr) {
      *error = "target url is empty";
    }
    return nullptr;
  }
  return make_ffmpeg_sink(target);
}

struct Pipeline::Impl {
  struct Entry {
    TargetConfig config;
    std::shared_ptr<resaitrea::QueuedSink> sink;
    bool primary = false;
  };

  mutable std::mutex mutex;
  std::shared_ptr<resaitrea::PacketHub> hub;
  std::vector<Entry> entries;
  PipelineConfig config;
  SinkFactory factory = make_transport_sink;
  bool running = false;
  std::string last_error;
  std::uint64_t published = 0;

  // Detaches the current generation so it can be torn down without the lock.
  std::vector<Entry> release_locked() {
    running = false;
    hub.reset();
    std::vector<Entry> released = std::move(entries);
    entries.clear();
    return released;
  }

  static void teardown(std::vector<Entry>& released) {
    for (Entry& entry : released) {
      if (!entry.sink) {
        continue;
      }
      entry.sink->flush(kDrainTimeout);
      entry.sink->stop();
      entry.sink.reset();
    }
    released.clear();
  }
};

Pipeline::Pipeline() : impl_(std::make_unique<Impl>()) {}

Pipeline::~Pipeline() {
  stop();
}

void Pipeline::set_sink_factory(SinkFactory factory) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->factory = factory ? std::move(factory) : SinkFactory(make_transport_sink);
}

bool Pipeline::start(const PipelineConfig& config, std::string* error) {
  stop();

  if (config.targets.empty()) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->last_error = "no output target configured";
    if (error != nullptr) {
      *error = impl_->last_error;
    }
    return false;
  }

  SinkFactory factory;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    factory = impl_->factory;
  }

  auto hub = std::make_shared<resaitrea::PacketHub>(config.scheduler);
  std::vector<Impl::Entry> entries;

  // Rolls back both the partially built generation and anything already
  // committed, so a failed start leaves no thread or socket behind.
  // Errors reach OBS's log, the output's "last error" field and (on a crash)
  // the user's clipboard, so they are sanitised at the source: relay URLs carry
  // tokens in their query strings.
  const auto fail = [&](const std::string& raw_message) {
    const std::string message = resaitrea::redact_secrets(raw_message);
    std::vector<Impl::Entry> committed;
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->last_error = message;
      committed = impl_->release_locked();
    }
    Impl::teardown(committed);
    Impl::teardown(entries);
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };

  for (std::size_t i = 0; i < config.targets.size(); ++i) {
    const TargetConfig& target = config.targets[i];
    std::string sink_error;
    auto sink = factory(target, &sink_error);
    if (!sink) {
      return fail("target " + target.url + ": " +
                  (sink_error.empty() ? "unsupported transport" : sink_error));
    }
    if (!sink->start(&sink_error)) {
      sink->stop();
      return fail("target " + target.url + ": " + sink_error);
    }

    Impl::Entry entry;
    entry.config = target;
    entry.primary = i == config.primary_index;
    entry.sink = std::move(sink);
    entries.push_back(std::move(entry));
  }

  // The hub never fans out without a primary, so promote the first target if
  // the configured index was out of range.
  if (std::none_of(entries.begin(), entries.end(),
                   [](const Impl::Entry& entry) { return entry.primary; })) {
    entries.front().primary = true;
  }

  for (Impl::Entry& entry : entries) {
    hub->add_sink(entry.sink, entry.primary ? resaitrea::PacketHub::SinkRole::Primary
                                            : resaitrea::PacketHub::SinkRole::Secondary);
  }

  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->hub = std::move(hub);
    impl_->entries = std::move(entries);
    impl_->config = config;
    impl_->published = 0;
    impl_->running = true;
  }
  return true;
}

void Pipeline::stop() {
  std::vector<Impl::Entry> released;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->running && impl_->entries.empty() && !impl_->hub) {
      return;
    }
    released = impl_->release_locked();
  }
  Impl::teardown(released);
}

bool Pipeline::running() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->running;
}

std::size_t Pipeline::publish(const FrameInfo& frame) {
  std::shared_ptr<resaitrea::PacketHub> hub;
  std::int32_t video_stream_index = 0;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->running) {
      return 0;
    }
    hub = impl_->hub;
    ++impl_->published;
    if (!impl_->entries.empty()) {
      video_stream_index = impl_->entries.front().config.video_stream_index;
    }
  }
  if (!hub) {
    return 0;
  }

  FrameInfo mapped = frame;
  mapped.stream_index = stream_index_for(frame, video_stream_index);
  const auto packet = to_core_packet(mapped);
  if (!packet) {
    return 0;
  }
  return hub->publish(packet).forwarded;
}

PipelineStats Pipeline::stats() const {
  PipelineStats out;
  std::vector<Impl::Entry> entries;
  std::shared_ptr<resaitrea::PacketHub> hub;
  std::uint64_t published = 0;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    out.running = impl_->running;
    published = impl_->published;
    entries = impl_->entries;
    hub = impl_->hub;
  }
  out.published = published;

  resaitrea::PacketHub::Stats hub_stats;
  const bool have_hub = static_cast<bool>(hub);
  if (have_hub) {
    hub_stats = hub->stats();
    out.forwarded = hub_stats.forwarded;
    out.dropped = hub_stats.dropped;
    out.refused = hub_stats.refused;
  }

  out.targets.reserve(entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const Impl::Entry& entry = entries[i];
    TargetStats target;
    target.url = entry.config.url;
    target.kind = kind_name(entry.config.kind);
    target.primary = entry.primary;
    target.started = true;
    if (entry.sink) {
      const auto sink_stats = entry.sink->stats();
      target.sent = sink_stats.sent;
      target.failed = sink_stats.failed;
      target.peak_queue_depth = sink_stats.peak_queue_depth;
    }
    if (have_hub && i < hub_stats.sinks.size()) {
      target.delivered = hub_stats.sinks[i].delivered;
      target.dropped = hub_stats.sinks[i].dropped;
      target.refused = hub_stats.sinks[i].refused;
      target.congested = hub_stats.sinks[i].congested;
      target.queue_depth = hub_stats.sinks[i].queue_depth;
    }
    out.targets.push_back(std::move(target));
  }
  return out;
}

PipelineConfig Pipeline::config() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->config;
}

std::string Pipeline::last_error() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->last_error;
}

}  // namespace rs
