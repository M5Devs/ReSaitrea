// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_registry.hpp"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

class CountingSink final : public resaitrea::QueuedSink {
 public:
  CountingSink() : QueuedSink("counting", 32) {}

 protected:
  bool send_one(const resaitrea::PacketPtr& /*packet*/) override { return true; }
};

std::shared_ptr<rs::Pipeline> make_pipeline(std::uint64_t published) {
  auto pipeline = std::make_shared<rs::Pipeline>();
  rs::PipelineConfig config;
  rs::TargetConfig target;
  target.url = "rtmp://registry.test";
  target.kind = rs::TargetKind::Ffmpeg;
  config.targets.push_back(target);
  pipeline->set_sink_factory([](const rs::TargetConfig&,
                                std::string*) -> std::shared_ptr<resaitrea::QueuedSink> {
    return std::make_shared<CountingSink>();
  });
  if (!pipeline->start(config)) {
    return nullptr;
  }
  for (std::uint64_t i = 0; i < published; ++i) {
    rs::FrameInfo frame;
    static const std::uint8_t payload[4] = {0, 0, 0, 1};
    frame.data = payload;
    frame.size = sizeof(payload);
    frame.keyframe = true;
    pipeline->publish(frame);
  }
  return pipeline;
}

}  // namespace

TEST(ObsRegistry, StartsEmpty) {
  auto& registry = rs::Registry::instance();
  registry.clear_active();
  EXPECT_EQ(registry.active(), nullptr);
  EXPECT_FALSE(registry.active_stats().running);
  EXPECT_EQ(registry.active_stats().published, 0u);
}

TEST(ObsRegistry, PublishesActivePipelineSnapshot) {
  auto& registry = rs::Registry::instance();
  auto pipeline = make_pipeline(3);
  ASSERT_TRUE(pipeline != nullptr);

  registry.set_active(pipeline);
  EXPECT_EQ(registry.active(), pipeline);
  const auto stats = registry.active_stats();
  EXPECT_TRUE(stats.running);
  EXPECT_EQ(stats.published, 3u);

  registry.clear_active();
  EXPECT_EQ(registry.active(), nullptr);
  EXPECT_FALSE(registry.active_stats().running);
}

TEST(ObsRegistry, ClearOnlyRemovesTheExpectedPipeline) {
  auto& registry = rs::Registry::instance();
  auto first = make_pipeline(1);
  auto second = make_pipeline(2);
  ASSERT_TRUE(first != nullptr);
  ASSERT_TRUE(second != nullptr);

  registry.set_active(second);
  registry.clear_active(first.get());
  EXPECT_EQ(registry.active(), second) << "a stale owner must not clear a newer pipeline";

  registry.clear_active(second.get());
  EXPECT_EQ(registry.active(), nullptr);
}
