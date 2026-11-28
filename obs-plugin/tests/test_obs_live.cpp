// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

// Drives the real OBS glue against a real libobs: real obs_data settings, real
// encoder_packet structure, real FFmpeg muxer. Needs an X display, so the test
// is registered under xvfb-run and skips when obs_startup fails.

#include <obs-module.h>

#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rs_config.hpp"
#include "rs_output.hpp"
#include "rs_pipeline.hpp"
#include "rs_registry.hpp"

// libobs does not export obs_module_text: every plugin defines it through
// OBS_MODULE_USE_DEFAULT_LOCALE. The test binary returns the lookup key.
extern "C" const char* obs_module_text(const char* key) { return key; }

namespace {

class ObsEnvironment : public ::testing::Environment {
 public:
  void SetUp() override {
    const auto dir = std::filesystem::temp_directory_path() / "resaitrea-obs-live";
    std::filesystem::create_directories(dir);
    config_dir_ = dir.string();
    started_ = obs_startup("en-US", config_dir_.c_str(), nullptr);
  }

  void TearDown() override {
    if (started_) {
      obs_shutdown();
    }
  }

  [[nodiscard]] bool started() const { return started_; }
  [[nodiscard]] const std::string& config_dir() const { return config_dir_; }

 private:
  std::string config_dir_;
  bool started_ = false;
};

ObsEnvironment* g_env = nullptr;

ObsEnvironment* env() { return g_env; }

// Minimal Annex-B H.264 shaped payload; the muxer only needs opaque bytes for
// MPEG-TS, the shape just keeps the file realistic.
std::vector<std::uint8_t> annex_b_payload(std::size_t size, bool keyframe) {
  std::vector<std::uint8_t> bytes(size, 0x11);
  bytes[0] = 0;
  bytes[1] = 0;
  bytes[2] = 0;
  bytes[3] = 1;
  bytes[4] = keyframe ? 0x65 : 0x41;
  return bytes;
}

encoder_packet make_packet(const std::vector<std::uint8_t>& payload, std::int64_t pts,
                           std::int64_t dts, bool keyframe) {
  encoder_packet packet{};
  packet.data = const_cast<std::uint8_t*>(payload.data());
  packet.size = payload.size();
  packet.pts = pts;
  packet.dts = dts;
  packet.timebase_num = 1;
  packet.timebase_den = 1000;
  packet.type = OBS_ENCODER_VIDEO;
  packet.keyframe = keyframe;
  return packet;
}

obs_data* make_settings(const std::string& targets, const std::string& relay = "") {
  obs_data* settings = obs_data_create();
  obs_data_set_string(settings, rs::kSettingRelayUrl, relay.c_str());
  obs_data_set_string(settings, rs::kSettingRelayToken, "");
  obs_data_set_string(settings, rs::kSettingTargets, targets.c_str());
  obs_data_set_int(settings, rs::kSettingPrimary, 0);
  return settings;
}

}  // namespace

class ObsLive : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(env() != nullptr) << "environment not initialised";
    if (!env()->started()) {
      GTEST_SKIP() << "libobs cannot start without a display (run under xvfb-run)";
    }
  }

  void TearDown() override { rs::Registry::instance().clear_active(); }
};

TEST_F(ObsLive, RegistersOutputTypeWithLibobs) {
  obs_output_info* info = rs::output_info();
  ASSERT_TRUE(info != nullptr);
  EXPECT_STREQ(info->id, rs::kOutputId);
  EXPECT_NE(info->flags & OBS_OUTPUT_ENCODED, 0u);
  EXPECT_NE(info->flags & OBS_OUTPUT_VIDEO, 0u);
  EXPECT_NE(info->flags & OBS_OUTPUT_AUDIO, 0u);
  ASSERT_TRUE(info->create != nullptr);
  ASSERT_TRUE(info->start != nullptr);
  ASSERT_TRUE(info->stop != nullptr);
  ASSERT_TRUE(info->encoded_packet != nullptr);

  obs_register_output(info);

  bool found = false;
  for (std::size_t i = 0;; ++i) {
    const char* id = nullptr;
    if (!obs_enum_output_types(i, &id) || id == nullptr) {
      break;
    }
    if (std::string(id) == rs::kOutputId) {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found) << "the output type is visible to OBS";
}

TEST_F(ObsLive, DefaultsAndPropertiesAreExposed) {
  obs_output_info* info = rs::output_info();
  obs_data* settings = obs_data_create();
  info->get_defaults(settings);
  EXPECT_EQ(obs_data_get_int(settings, rs::kSettingPrimary), 0);
  EXPECT_STREQ(obs_data_get_string(settings, rs::kSettingTargets), "");
  obs_data_release(settings);

  obs_properties_t* props = info->get_properties(nullptr);
  ASSERT_TRUE(props != nullptr);
  EXPECT_TRUE(obs_properties_get(props, rs::kSettingRelayUrl) != nullptr);
  EXPECT_TRUE(obs_properties_get(props, rs::kSettingTargets) != nullptr);
  obs_properties_destroy(props);
}

TEST_F(ObsLive, StreamsPacketsToARealMuxer) {
  const auto output_path =
      std::filesystem::path(env()->config_dir()) / "live-output.ts";
  std::filesystem::remove(output_path);

  obs_data* settings = make_settings(output_path.string());
  obs_output* output = obs_output_create(rs::kOutputId, "resaitrea-test", settings,
                                         nullptr);
  ASSERT_TRUE(output != nullptr);

  rs::OutputContext* context = rs::output_create(settings, output);
  ASSERT_TRUE(context != nullptr);

  std::string error;
  ASSERT_TRUE(rs::output_start(context, &error)) << error;
  EXPECT_TRUE(rs::Registry::instance().active() != nullptr);
  EXPECT_TRUE(rs::Registry::instance().active_stats().running);

  constexpr int kFrames = 30;
  std::uint64_t expected_bytes = 0;
  for (int i = 0; i < kFrames; ++i) {
    const bool keyframe = i % 10 == 0;
    const auto payload = annex_b_payload(512, keyframe);
    expected_bytes += payload.size();
    const auto packet = make_packet(payload, i * 33, i * 33, keyframe);
    rs::output_packet(context, packet);
  }

  const auto stats = rs::Registry::instance().active_stats();
  EXPECT_EQ(stats.published, static_cast<std::uint64_t>(kFrames));
  EXPECT_EQ(stats.forwarded, static_cast<std::uint64_t>(kFrames));
  EXPECT_EQ(stats.dropped, 0u);
  EXPECT_EQ(rs::output_total_bytes(context), expected_bytes);
  EXPECT_EQ(rs::output_dropped_frames(context), 0);

  rs::output_stop(context);
  EXPECT_EQ(rs::Registry::instance().active(), nullptr);
  EXPECT_FALSE(rs::Registry::instance().active_stats().running);

  rs::output_destroy(context);
  obs_data_release(settings);
  obs_output_release(output);

  ASSERT_TRUE(std::filesystem::exists(output_path));
  EXPECT_GT(std::filesystem::file_size(output_path), 1024u)
      << "MPEG-TS header + 30 packets were written";
}

TEST_F(ObsLive, AppliesSettingsUpdates) {
  obs_data* settings = make_settings("rtmp://before.example/live/key");
  obs_output* output = obs_output_create(rs::kOutputId, "resaitrea-update", settings,
                                         nullptr);
  ASSERT_TRUE(output != nullptr);

  rs::OutputContext* context = rs::output_create(settings, output);
  ASSERT_EQ(rs::output_config(context).targets.size(), 1u);

  obs_data_set_string(settings, rs::kSettingTargets,
                      "rtmp://after.example/live/key");
  rs::output_update(context, settings);
  const auto config = rs::output_config(context);
  ASSERT_EQ(config.targets.size(), 1u);
  EXPECT_EQ(config.targets.front().url, "rtmp://after.example/live/key");

  rs::output_destroy(context);
  obs_data_release(settings);
  obs_output_release(output);
}

TEST_F(ObsLive, FailsWithoutTargets) {
  obs_data* settings = make_settings("");
  obs_output* output = obs_output_create(rs::kOutputId, "resaitrea-empty", settings,
                                         nullptr);
  ASSERT_TRUE(output != nullptr);

  rs::OutputContext* context = rs::output_create(settings, output);
  std::string error;
  EXPECT_FALSE(rs::output_start(context, &error));
  EXPECT_FALSE(error.empty());
  EXPECT_FALSE(rs::Registry::instance().active_stats().running);

  rs::output_destroy(context);
  obs_data_release(settings);
  obs_output_release(output);
}

TEST_F(ObsLive, FallsBackToTheDockPreset) {
  const auto preset_path =
      std::filesystem::path(env()->config_dir()) / "dock-preset.json";
  const auto output_path =
      std::filesystem::path(env()->config_dir()) / "preset-output.ts";
  std::filesystem::remove(output_path);

  rs::PipelineConfig preset;
  rs::TargetConfig target;
  target.url = output_path.string();
  target.kind = rs::TargetKind::Ffmpeg;
  target.format = "mpegts";
  preset.targets.push_back(target);
  std::string save_error;
  ASSERT_TRUE(rs::save_config_file(preset_path.string(), preset, &save_error))
      << save_error;

  rs::set_preset_path(preset_path.string());

  obs_data* settings = make_settings("");  // dock-only workflow: no OBS settings
  obs_output* output = obs_output_create(rs::kOutputId, "resaitrea-preset", settings,
                                         nullptr);
  ASSERT_TRUE(output != nullptr);

  rs::OutputContext* context = rs::output_create(settings, output);
  std::string error;
  ASSERT_TRUE(rs::output_start(context, &error)) << error;
  EXPECT_EQ(rs::output_config(context).targets.size(), 1u);

  const auto payload = annex_b_payload(256, true);
  const auto packet = make_packet(payload, 0, 0, true);
  rs::output_packet(context, packet);

  rs::output_stop(context);
  rs::output_destroy(context);
  obs_data_release(settings);
  obs_output_release(output);
  rs::set_preset_path({});

  ASSERT_TRUE(std::filesystem::exists(output_path));
  EXPECT_GT(std::filesystem::file_size(output_path), 0u);
}

// Loads the built module exactly like OBS does (dlopen + obs_module_load), which
// catches missing exports or unresolved symbols in the real .so. Runs as its own
// ctest entry so the process starts with a clean output registry.
TEST_F(ObsLive, ModuleLoadsStandalone) {
  const char* path = std::getenv("RESAITREA_OBS_MODULE");
  if (path == nullptr || *path == '\0') {
    GTEST_SKIP() << "set RESAITREA_OBS_MODULE to the built plugin";
  }

  void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_TRUE(handle != nullptr) << dlerror();

  auto load = reinterpret_cast<bool (*)(void)>(dlsym(handle, "obs_module_load"));
  auto unload = reinterpret_cast<void (*)(void)>(dlsym(handle, "obs_module_unload"));
  ASSERT_TRUE(load != nullptr);
  ASSERT_TRUE(unload != nullptr);

  EXPECT_TRUE(load());
  unload();
  EXPECT_EQ(dlclose(handle), 0);

  bool found = false;
  for (std::size_t i = 0;; ++i) {
    const char* id = nullptr;
    if (!obs_enum_output_types(i, &id) || id == nullptr) {
      break;
    }
    found = found || std::string(id) == rs::kOutputId;
  }
  EXPECT_TRUE(found);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  g_env = new ObsEnvironment();
  ::testing::AddGlobalTestEnvironment(g_env);
  return RUN_ALL_TESTS();
}
