// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_pipeline.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using resaitrea::PacketPtr;

// QueuedSink test double: records what the hub handed over and can hold its
// worker back so the queue grows exactly like a slow network target.
class RecordingSink final : public resaitrea::QueuedSink {
 public:
  RecordingSink(std::string name, std::size_t max_queue, bool gated = false)
      : QueuedSink(std::move(name), max_queue), gated_(gated) {}

  bool on_packet(const PacketPtr& packet) override {
    const bool accepted = QueuedSink::on_packet(packet);
    std::lock_guard<std::mutex> lock(received_mutex_);
    if (accepted) {
      received_.push_back(packet);
    }
    return accepted;
  }

  void open_gate() {
    {
      std::lock_guard<std::mutex> lock(gate_mutex_);
      released_ = true;
    }
    gate_cv_.notify_all();
  }

  void stop() override {
    open_gate();
    QueuedSink::stop();
  }

  [[nodiscard]] std::vector<PacketPtr> received() const {
    std::lock_guard<std::mutex> lock(received_mutex_);
    return received_;
  }

  [[nodiscard]] bool stopped() const { return stopped_.load(); }

 protected:
  bool send_one(const PacketPtr& /*packet*/) override {
    std::unique_lock<std::mutex> lock(gate_mutex_);
    gate_cv_.wait(lock, [this] { return !gated_ || released_; });
    return true;
  }

  void on_worker_stopped() override { stopped_ = true; }

 private:
  bool gated_;
  bool released_ = false;
  std::mutex gate_mutex_;
  std::condition_variable gate_cv_;
  mutable std::mutex received_mutex_;
  std::vector<PacketPtr> received_;
  std::atomic<bool> stopped_{false};
};

struct Harness {
  std::vector<std::shared_ptr<RecordingSink>> sinks;
  std::vector<std::string> urls;
};

// Factory keyed by URL: "slow://" holds its worker, everything else is fast.
rs::Pipeline::SinkFactory make_factory(Harness& harness, std::size_t max_queue,
                                       bool gate_slow = true) {
  return [&harness, max_queue, gate_slow](const rs::TargetConfig& target,
                                          std::string* error) {
    if (target.url.rfind("invalid://", 0) == 0) {
      if (error != nullptr) {
        *error = "refused by factory";
      }
      return std::shared_ptr<resaitrea::QueuedSink>();
    }
    const bool gated = gate_slow && target.url.rfind("slow://", 0) == 0;
    auto sink = std::make_shared<RecordingSink>(target.url, max_queue, gated);
    harness.sinks.push_back(sink);
    harness.urls.push_back(target.url);
    return std::shared_ptr<resaitrea::QueuedSink>(sink);
  };
}

rs::FrameInfo frame(std::int64_t ts_ms, bool keyframe, bool b_frame) {
  static std::vector<std::uint8_t> payload(64, 0x42);
  rs::FrameInfo info;
  info.data = payload.data();
  info.size = payload.size();
  info.pts = ts_ms;
  info.dts = b_frame ? ts_ms + 20 : ts_ms;
  info.keyframe = keyframe;
  info.timebase_num = 1;
  info.timebase_den = 1000;
  return info;
}

rs::TargetConfig target(const std::string& url) {
  rs::TargetConfig config;
  config.url = url;
  config.kind = rs::TargetKind::Ffmpeg;
  config.format = "mpegts";
  return config;
}

}  // namespace

TEST(ObsPipeline, PublishesToEveryTargetAndSharesPointers) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 64));

  rs::PipelineConfig config;
  config.targets = {target("rtmp://primary"), target("rtmp://secondary")};
  config.primary_index = 0;

  std::string error;
  ASSERT_TRUE(pipeline.start(config, &error)) << error;
  EXPECT_TRUE(pipeline.running());
  ASSERT_EQ(harness.sinks.size(), 2u);

  for (int i = 0; i < 5; ++i) {
    EXPECT_EQ(pipeline.publish(frame(i * 40, i == 0, false)), 2u);
  }

  const auto primary = harness.sinks[0]->received();
  const auto secondary = harness.sinks[1]->received();
  ASSERT_EQ(primary.size(), 5u);
  ASSERT_EQ(secondary.size(), 5u);
  for (std::size_t i = 0; i < primary.size(); ++i) {
    // The very same EncodedPacket object reaches both sinks: zero-copy fan-out.
    EXPECT_EQ(primary[i].get(), secondary[i].get());
    EXPECT_EQ(primary[i]->data(), secondary[i]->data());
    EXPECT_EQ(primary[i]->size(), secondary[i]->size());
  }

  pipeline.stop();
  EXPECT_FALSE(pipeline.running());
}

TEST(ObsPipeline, ShedsBFramesOnSlowSecondaryButNeverOnPrimary) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 512));

  rs::PipelineConfig config;
  config.targets = {target("rtmp://primary"), target("slow://secondary")};
  config.primary_index = 0;
  config.scheduler.high_watermark = 4;
  config.scheduler.low_watermark = 1;
  config.scheduler.critical_watermark = 100000;
  config.scheduler.drop_b_frames = true;
  config.scheduler.drop_non_key_when_critical = false;

  std::string error;
  ASSERT_TRUE(pipeline.start(config, &error)) << error;

  // Warm up: the gated worker takes one packet then blocks, so every
  // further packet piles up in the secondary queue and crosses the watermark.
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(pipeline.publish(frame(i * 40, i == 0, false)), 2u);
  }

  struct Plan {
    std::int64_t ts;
    bool keyframe;
    bool b_frame;
  };
  std::vector<Plan> plan;
  for (int i = 0; i < 48; ++i) {
    const bool keyframe = i % 12 == 0;
    const bool b_frame = !keyframe && (i % 2 == 0);
    plan.push_back({1000 + i * 40, keyframe, b_frame});
  }

  for (const Plan& item : plan) {
    const std::size_t forwarded =
        pipeline.publish(frame(item.ts, item.keyframe, item.b_frame));
    // Only droppable B-frames leave the secondary behind; keyframes and
    // P-frames keep flowing everywhere.
    EXPECT_EQ(forwarded, item.b_frame && !item.keyframe ? 1u : 2u);
  }

  const auto primary_packets = harness.sinks[0]->received();
  const auto secondary_packets = harness.sinks[1]->received();

  // Primary: 6 warm-up packets + the whole plan, in order and untouched.
  EXPECT_EQ(primary_packets.size(), 6u + plan.size());

  std::size_t keyframes = 0;
  std::size_t b_frames = 0;
  for (const Plan& item : plan) {
    keyframes += item.keyframe ? 1 : 0;
    b_frames += item.b_frame ? 1 : 0;
  }
  EXPECT_EQ(keyframes, 4u);
  ASSERT_GT(b_frames, 0u);

  std::size_t primary_keyframes = 0;
  for (const auto& packet : primary_packets) {
    primary_keyframes += packet->is_keyframe() ? 1 : 0;
  }

  // Secondary: every keyframe survives, no B-frame from the congested phase.
  std::size_t secondary_keyframes = 0;
  std::size_t secondary_bframes_after_warmup = 0;
  const std::int64_t warmup_end = 6 * 40;
  for (const auto& packet : secondary_packets) {
    if (packet->is_keyframe()) {
      ++secondary_keyframes;
    } else if (packet->is_b_frame() && packet->pts() > warmup_end) {
      ++secondary_bframes_after_warmup;
    }
  }
  EXPECT_EQ(primary_keyframes, keyframes + 1);  // plan + warm-up
  EXPECT_EQ(secondary_keyframes, primary_keyframes);
  EXPECT_EQ(secondary_bframes_after_warmup, 0u);

  const rs::PipelineStats stats = pipeline.stats();
  ASSERT_EQ(stats.targets.size(), 2u);
  EXPECT_TRUE(stats.targets[0].primary);
  EXPECT_FALSE(stats.targets[1].primary);
  EXPECT_EQ(stats.targets[0].delivered, stats.published);
  EXPECT_EQ(stats.targets[0].dropped, 0u);
  EXPECT_EQ(stats.targets[1].dropped, b_frames);
  EXPECT_TRUE(stats.targets[1].congested);

  // Release the gate so stop() drains instead of waiting out its flush timeout.
  harness.sinks[1]->open_gate();
  pipeline.stop();
}

TEST(ObsPipeline, KeepsEverythingWhenSheddingIsDisabled) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 512));

  rs::PipelineConfig config;
  config.targets = {target("rtmp://primary"), target("slow://secondary")};
  config.scheduler.high_watermark = 1;
  config.scheduler.critical_watermark = 100000;
  config.scheduler.drop_b_frames = false;

  std::string error;
  ASSERT_TRUE(pipeline.start(config, &error)) << error;
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(pipeline.publish(frame(i * 40, i == 0, i % 3 == 0)), 2u);
  }
  EXPECT_EQ(harness.sinks[0]->received().size(), 20u);
  EXPECT_EQ(harness.sinks[1]->received().size(), 20u);
  EXPECT_EQ(pipeline.stats().targets[1].dropped, 0u);
  harness.sinks[1]->open_gate();
  pipeline.stop();
}

TEST(ObsPipeline, ReportsStartFailures) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 8));

  rs::PipelineConfig empty;
  std::string error;
  EXPECT_FALSE(pipeline.start(empty, &error));
  EXPECT_EQ(error, "no output target configured");
  EXPECT_FALSE(pipeline.running());

  rs::PipelineConfig config;
  config.targets = {target("rtmp://ok"), target("invalid://nope")};
  error.clear();
  EXPECT_FALSE(pipeline.start(config, &error));
  EXPECT_NE(error.find("refused by factory"), std::string::npos) << error;
  EXPECT_FALSE(pipeline.running());
  ASSERT_EQ(harness.sinks.size(), 1u);
  EXPECT_TRUE(harness.sinks[0]->stopped()) << "the already-started sink is torn down";
}

TEST(ObsPipeline, HonoursPrimaryIndexAndPromotesFirstTarget) {
  {
    Harness harness;
    rs::Pipeline pipeline;
    pipeline.set_sink_factory(make_factory(harness, 8));
    rs::PipelineConfig config;
    config.targets = {target("rtmp://a"), target("rtmp://b")};
    config.primary_index = 1;
    ASSERT_TRUE(pipeline.start(config));
    const auto stats = pipeline.stats();
    ASSERT_EQ(stats.targets.size(), 2u);
    EXPECT_FALSE(stats.targets[0].primary);
    EXPECT_TRUE(stats.targets[1].primary);
    pipeline.stop();
  }
  {
    Harness harness;
    rs::Pipeline pipeline;
    pipeline.set_sink_factory(make_factory(harness, 8));
    rs::PipelineConfig config;
    config.targets = {target("rtmp://a"), target("rtmp://b")};
    config.primary_index = 7;  // out of range on purpose
    ASSERT_TRUE(pipeline.start(config));
    EXPECT_TRUE(pipeline.stats().targets[0].primary);
    pipeline.stop();
  }
}

TEST(ObsPipeline, IgnoresPublishWhileStopped) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 8));

  EXPECT_EQ(pipeline.publish(frame(0, true, false)), 0u);
  EXPECT_FALSE(pipeline.stats().running);

  rs::PipelineConfig config;
  config.targets = {target("rtmp://a")};
  ASSERT_TRUE(pipeline.start(config));
  EXPECT_EQ(pipeline.publish(frame(0, true, false)), 1u);

  pipeline.stop();
  EXPECT_EQ(pipeline.publish(frame(40, false, false)), 0u);
  EXPECT_FALSE(pipeline.stats().running);
  EXPECT_EQ(pipeline.stats().published, 1u);
}

TEST(ObsPipeline, DrainsQueuedPacketsOnStop) {
  Harness harness;
  rs::Pipeline pipeline;
  pipeline.set_sink_factory(make_factory(harness, 256));

  rs::PipelineConfig config;
  config.targets = {target("rtmp://a")};
  ASSERT_TRUE(pipeline.start(config));
  for (int i = 0; i < 32; ++i) {
    pipeline.publish(frame(i * 40, i == 0, false));
  }
  pipeline.stop();

  ASSERT_EQ(harness.sinks.size(), 1u);
  const auto sink_stats = harness.sinks[0]->stats();
  EXPECT_EQ(sink_stats.enqueued, 32u);
  EXPECT_EQ(sink_stats.sent, 32u) << "stop() drains the queue before joining";
  EXPECT_EQ(sink_stats.queue_depth, 0u);
  EXPECT_TRUE(harness.sinks[0]->stopped());
  EXPECT_FALSE(pipeline.stats().running);
}
