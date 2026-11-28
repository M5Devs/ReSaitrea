// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_config.hpp"

#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>

namespace {

using rs::PipelineConfig;
using rs::SettingsValues;
using rs::TargetKind;

std::filesystem::path temp_dir() {
  const auto dir = std::filesystem::temp_directory_path() / "resaitrea-obs-config-test";
  std::filesystem::create_directories(dir);
  return dir;
}

SettingsValues make_values() {
  SettingsValues values;
  values.relay_url = "wss://relay.example.com/stream";
  values.relay_token = "s3cret";
  values.targets = "rtmp://a.example/live/key\n\n# scratch pad\n  rtmps://b.example/live/key  \n";
  return values;
}

}  // namespace

TEST(ObsConfig, ClassifiesUrls) {
  EXPECT_EQ(rs::kind_for_url("ws://127.0.0.1:9000/stream"), TargetKind::WebSocket);
  EXPECT_EQ(rs::kind_for_url("WSS://relay.example/x"), TargetKind::WebSocket);
  EXPECT_EQ(rs::kind_for_url("srt://host:9000?mode=caller"), TargetKind::Srt);
  EXPECT_EQ(rs::kind_for_url("rtmp://host/app/key"), TargetKind::Ffmpeg);
  EXPECT_EQ(rs::kind_for_url("/tmp/out.mkv"), TargetKind::Ffmpeg);
}

TEST(ObsConfig, KindNamesRoundTrip) {
  for (TargetKind kind : {TargetKind::WebSocket, TargetKind::Srt, TargetKind::Ffmpeg}) {
    TargetKind parsed = TargetKind::Ffmpeg;
    ASSERT_TRUE(rs::parse_kind(rs::kind_name(kind), parsed));
    EXPECT_EQ(parsed, kind);
  }
  TargetKind ignored = TargetKind::Srt;
  EXPECT_FALSE(rs::parse_kind("quic", ignored));
}

TEST(ObsConfig, BuildsTargetsFromSettingsText) {
  const PipelineConfig config = rs::from_settings(make_values());

  ASSERT_EQ(config.targets.size(), 3u);
  EXPECT_EQ(config.targets[0].kind, TargetKind::WebSocket);
  EXPECT_EQ(config.targets[0].url, "wss://relay.example.com/stream");
  EXPECT_EQ(config.targets[0].token, "s3cret");
  EXPECT_EQ(config.targets[1].url, "rtmp://a.example/live/key");
  EXPECT_EQ(config.targets[2].url, "rtmps://b.example/live/key");
  EXPECT_EQ(config.primary_index, 0u);
}

TEST(ObsConfig, RelayIsOptionalAndTokenStaysWithRelay) {
  SettingsValues values;
  values.targets = "rtmp://only.example/live/key";
  values.relay_token = "unused";
  const PipelineConfig config = rs::from_settings(values);
  ASSERT_EQ(config.targets.size(), 1u);
  EXPECT_EQ(config.targets.front().kind, TargetKind::Ffmpeg);
  EXPECT_TRUE(config.targets.front().token.empty());
}

TEST(ObsConfig, ClampsPrimaryIndex) {
  SettingsValues values = make_values();
  values.primary = 99;
  const PipelineConfig config = rs::from_settings(values);
  EXPECT_EQ(config.primary_index, config.targets.size() - 1);

  values.primary = -5;
  EXPECT_EQ(rs::from_settings(values).primary_index, 0u);

  SettingsValues empty;
  EXPECT_EQ(rs::from_settings(empty).primary_index, 0u);
}

TEST(ObsConfig, SettingsRoundTrip) {
  const PipelineConfig original = rs::from_settings(make_values());
  const SettingsValues values = rs::to_settings(original);
  EXPECT_EQ(values.relay_url, "wss://relay.example.com/stream");
  EXPECT_EQ(values.relay_token, "s3cret");
  EXPECT_EQ(values.targets, "rtmp://a.example/live/key\nrtmps://b.example/live/key");

  const PipelineConfig again = rs::from_settings(values);
  ASSERT_EQ(again.targets.size(), original.targets.size());
  for (std::size_t i = 0; i < again.targets.size(); ++i) {
    EXPECT_EQ(again.targets[i].url, original.targets[i].url);
    EXPECT_EQ(again.targets[i].kind, original.targets[i].kind);
  }
}

TEST(ObsConfig, JsonRoundTripKeepsTargetsAndScheduler) {
  PipelineConfig config = rs::from_settings(make_values());
  config.targets[1].format = "flv";
  config.targets[1].video_codec = "hevc";
  config.targets[1].max_queue = 64;
  config.targets[1].extradata = {1, 2, 3};
  config.scheduler.high_watermark = 5;
  config.scheduler.critical_watermark = 40;
  config.scheduler.low_watermark = 1;
  config.scheduler.drop_b_frames = false;
  config.primary_index = 2;

  const std::string json = rs::config_to_json(config);
  EXPECT_NE(json.find("\"kind\": \"ws\""), std::string::npos)
      << "kinds are serialized by name";

  PipelineConfig parsed;
  std::string error;
  ASSERT_TRUE(rs::config_from_json(json, parsed, &error)) << error;
  ASSERT_EQ(parsed.targets.size(), config.targets.size());
  EXPECT_EQ(parsed.primary_index, 2u);
  EXPECT_EQ(parsed.targets[1].format, "flv");
  EXPECT_EQ(parsed.targets[1].video_codec, "hevc");
  EXPECT_EQ(parsed.targets[1].max_queue, 64u);
  EXPECT_TRUE(parsed.targets[1].extradata.empty()) << "extradata is not persisted";
  EXPECT_EQ(parsed.scheduler.high_watermark, 5u);
  EXPECT_EQ(parsed.scheduler.critical_watermark, 40u);
  EXPECT_FALSE(parsed.scheduler.drop_b_frames);
}

TEST(ObsConfig, RejectsInvalidJson) {
  PipelineConfig out;
  std::string error;

  EXPECT_FALSE(rs::config_from_json("[]", out, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(rs::config_from_json("{", out, &error));
  EXPECT_FALSE(rs::config_from_json(R"({"targets": {}})", out, &error));
  EXPECT_FALSE(rs::config_from_json(R"({"targets": [{"url": ""}]})", out, &error));
  EXPECT_FALSE(rs::config_from_json(
      R"({"targets": [{"url": "rtmp://x", "kind": "telepathy"}]})", out, &error));
  EXPECT_FALSE(rs::config_from_json(
      R"({"targets": [{"url": "rtmp://x", "max_queue": 0}]})", out, &error));
  EXPECT_FALSE(rs::config_from_json(R"({"primary": -1})", out, &error));
  EXPECT_FALSE(rs::config_from_json(
      R"({"scheduler": {"low_watermark": 30, "high_watermark": 4}})", out, &error));
}

TEST(ObsConfig, AcceptsMinimalJsonAndInfersKind) {
  PipelineConfig out;
  ASSERT_TRUE(rs::config_from_json(R"({"targets": [{"url": "srt://host:9000"}]})",
                                   out, nullptr));
  ASSERT_EQ(out.targets.size(), 1u);
  EXPECT_EQ(out.targets.front().kind, TargetKind::Srt);
  EXPECT_EQ(out.primary_index, 0u);
}

TEST(ObsConfig, SavesAndLoadsPresetFile) {
  const auto path = temp_dir() / "preset.json";
  std::filesystem::remove(path);

  PipelineConfig missing;
  EXPECT_FALSE(rs::load_config_file(path.string(), missing, nullptr));

  const PipelineConfig config = rs::from_settings(make_values());
  std::string error;
  ASSERT_TRUE(rs::save_config_file(path.string(), config, &error)) << error;
  ASSERT_TRUE(std::filesystem::exists(path));

  PipelineConfig loaded;
  ASSERT_TRUE(rs::load_config_file(path.string(), loaded, &error)) << error;
  EXPECT_EQ(loaded.targets.size(), config.targets.size());
  EXPECT_EQ(loaded.targets.front().token, "s3cret");
}

TEST(ObsConfig, TrimHandlesWhitespaceOnly) {
  EXPECT_EQ(rs::trim("  a b \t\n"), "a b");
  EXPECT_TRUE(rs::trim("   ").empty());
  EXPECT_TRUE(rs::trim("").empty());
}
