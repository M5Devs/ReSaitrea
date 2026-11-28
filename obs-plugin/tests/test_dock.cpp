// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_dock.hpp"

#include <string>
#include <vector>

#include <QApplication>
#include <QPushButton>
#include <QTableWidget>
#include <gtest/gtest.h>

namespace {

// The dock is a plain QWidget, so it runs on the offscreen platform plugin.
QApplication& app() {
  static int argc = 1;
  static char name[] = "resaitrea-obs-tests";
  static char* argv[] = {name, nullptr};
  static QApplication application(argc, argv);
  return application;
}

rs::PipelineConfig sample_config() {
  rs::PipelineConfig config;
  rs::TargetConfig relay;
  relay.url = "wss://relay.example.com/stream";
  relay.kind = rs::TargetKind::WebSocket;
  relay.token = "token-123";
  config.targets.push_back(relay);

  rs::TargetConfig local;
  local.url = "rtmp://a.example/live/key";
  local.kind = rs::TargetKind::Ffmpeg;
  config.targets.push_back(local);
  config.primary_index = 0;
  return config;
}

rs::PipelineStats running_stats() {
  rs::PipelineStats stats;
  stats.running = true;
  stats.published = 120;
  stats.forwarded = 240;
  stats.dropped = 7;

  rs::TargetStats relay;
  relay.url = "wss://relay.example.com/stream";
  relay.primary = true;
  relay.sent = 120;
  relay.delivered = 120;
  relay.queue_depth = 0;
  stats.targets.push_back(relay);

  rs::TargetStats local;
  local.url = "rtmp://a.example/live/key";
  local.primary = false;
  local.sent = 113;
  local.delivered = 120;
  local.dropped = 7;
  local.queue_depth = 3;
  local.congested = true;
  stats.targets.push_back(local);
  return stats;
}

}  // namespace

TEST(ObsDock, LoadsConfigIntoWidgets) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());

  EXPECT_EQ(dock.target_row_count(), 1);
  EXPECT_EQ(dock.target_cell(0, 0).toStdString(), "rtmp://a.example/live/key");
  // The relay is the primary target, so local rows start as secondary.
  EXPECT_EQ(dock.target_cell(0, 1).toStdString(), "Secondary");
}

TEST(ObsDock, FirstLocalTargetIsPrimaryWithoutRelay) {
  app();
  rs::Dock dock;
  rs::PipelineConfig config;
  rs::TargetConfig first;
  first.url = "rtmp://a.example/live/key";
  first.kind = rs::TargetKind::Ffmpeg;
  rs::TargetConfig second = first;
  second.url = "rtmp://b.example/live/key";
  config.targets = {first, second};
  dock.set_config(config);

  EXPECT_EQ(dock.target_row_count(), 2);
  EXPECT_EQ(dock.target_cell(0, 1).toStdString(), "Primary");
  EXPECT_EQ(dock.target_cell(1, 1).toStdString(), "Secondary");
}

TEST(ObsDock, RoundTripsCurrentConfig) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());

  const rs::PipelineConfig config = dock.current_config();
  ASSERT_EQ(config.targets.size(), 2u);
  EXPECT_EQ(config.targets[0].url, "wss://relay.example.com/stream");
  EXPECT_EQ(config.targets[0].kind, rs::TargetKind::WebSocket);
  EXPECT_EQ(config.targets[0].token, "token-123");
  EXPECT_EQ(config.targets[1].url, "rtmp://a.example/live/key");
  EXPECT_EQ(config.targets[1].kind, rs::TargetKind::Ffmpeg);
  EXPECT_EQ(config.primary_index, 0u);
}

TEST(ObsDock, AddsAndRemovesTargets) {
  app();
  rs::Dock dock;
  dock.set_config(rs::PipelineConfig());
  EXPECT_EQ(dock.target_row_count(), 0);

  dock.add_target_row(QStringLiteral("rtmp://one"));
  dock.add_target_row(QStringLiteral("rtmp://two"));
  EXPECT_EQ(dock.target_row_count(), 2);
  EXPECT_EQ(dock.current_config().targets.size(), 2u);

  auto* table = dock.findChild<QTableWidget*>();
  ASSERT_TRUE(table != nullptr);
  table->selectRow(0);
  dock.remove_selected_target();
  EXPECT_EQ(dock.target_row_count(), 1);
  ASSERT_EQ(dock.current_config().targets.size(), 1u);
  EXPECT_EQ(dock.current_config().targets.front().url, "rtmp://two");
}

TEST(ObsDock, RendersLiveStatistics) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());
  dock.apply_stats(running_stats());

  EXPECT_EQ(dock.target_cell(0, 2).toStdString(), "113");  // sent
  EXPECT_EQ(dock.target_cell(0, 3).toStdString(), "7");    // dropped
  EXPECT_EQ(dock.target_cell(0, 4).toStdString(), "3");    // queue
  EXPECT_NE(dock.status_text().toStdString().find("Live"), std::string::npos);
  const std::string relay_text = dock.relay_stats_text().toStdString();
  EXPECT_NE(relay_text.find("sent 120"), std::string::npos) << relay_text;
  EXPECT_EQ(relay_text.find("shedding"), std::string::npos)
      << "the primary relay never sheds";
}

TEST(ObsDock, ClearsCountersWhenIdle) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());
  dock.apply_stats(running_stats());
  dock.apply_stats(rs::PipelineStats{});

  EXPECT_EQ(dock.target_cell(0, 2).toStdString(), "-");
  EXPECT_EQ(dock.target_cell(0, 4).toStdString(), "-");
  EXPECT_EQ(dock.status_text().toStdString(), "Idle");
}

TEST(ObsDock, SaveHandsCurrentConfigToHost) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());

  int calls = 0;
  rs::PipelineConfig saved;
  rs::Dock::Actions actions;
  actions.save = [&](const rs::PipelineConfig& config) {
    ++calls;
    saved = config;
  };
  dock.set_actions(actions);
  dock.apply_config();

  EXPECT_EQ(calls, 1);
  EXPECT_EQ(saved.targets.size(), 2u);
  EXPECT_NE(dock.status_text().toStdString().find("Saved"), std::string::npos);
}

TEST(ObsDock, StartReportsHostErrors) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());

  rs::Dock::Actions actions;
  actions.start = [](std::string* error) {
    if (error != nullptr) {
      *error = "pick the ReSaitrea output type first";
    }
    return false;
  };
  dock.set_actions(actions);
  dock.start_output();

  EXPECT_EQ(dock.status_text().toStdString(), "pick the ReSaitrea output type first");
}

TEST(ObsDock, StartAndStopToggleButtons) {
  app();
  rs::Dock dock;
  dock.set_config(sample_config());

  bool started = false;
  bool stopped = false;
  rs::Dock::Actions actions;
  actions.start = [&](std::string*) {
    started = true;
    return true;
  };
  actions.stop = [&] { stopped = true; };
  dock.set_actions(actions);

  dock.apply_stats(running_stats());
  dock.stop_output();
  EXPECT_TRUE(stopped);

  dock.apply_stats(rs::PipelineStats{});
  dock.start_output();
  EXPECT_TRUE(started);
}
