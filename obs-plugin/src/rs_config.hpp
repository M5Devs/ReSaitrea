// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_CONFIG_HPP
#define RESAITREA_OBS_RS_CONFIG_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "resaitrea/adaptive_scheduler.h"

namespace rs {

// Where a target's packets go.
enum class TargetKind {
  WebSocket,  // ws:// or wss:// tunnel to resaitrea-relay
  Srt,        // srt:// caller to a relay or an SRT listener
  Ffmpeg,     // rtmp://, rtmps://, or a local file (mp4/mkv/ts)
};

struct TargetConfig {
  TargetKind kind = TargetKind::Ffmpeg;
  std::string url;
  std::string token;   // WebSocket tunnel shared secret
  std::string format;  // libavformat muxer override, empty = infer from url
  std::string video_codec = "h264";
  int video_stream_index = 0;
  std::size_t max_queue = 256;
  // Codec extradata (SPS/PPS). Required by FLV/MP4 muxers, ignored by MPEG-TS.
  std::vector<std::uint8_t> extradata;
};

struct PipelineConfig {
  std::vector<TargetConfig> targets;
  std::size_t primary_index = 0;
  resaitrea::SchedulerConfig scheduler;

  [[nodiscard]] bool empty() const noexcept { return targets.empty(); }
};

// The subset of a ReSaitrea preset that maps 1:1 onto OBS settings widgets.
struct SettingsValues {
  std::string relay_url;    // ws://, wss:// or srt:// (empty = no relay)
  std::string relay_token;  // relay shared secret
  std::string targets;      // one RTMP/RTMPS/file URL per line
  long long primary = 0;    // index into the resulting target list
};

// Classifies a URL: ws/wss -> WebSocket, srt -> Srt, anything else -> Ffmpeg.
TargetKind kind_for_url(std::string_view url);
std::string kind_name(TargetKind kind);
bool parse_kind(std::string_view name, TargetKind& out);

// Settings text <-> pipeline config. Blank lines and '#' comments are skipped,
// so the multiline properties field doubles as a scratch pad.
PipelineConfig from_settings(const SettingsValues& values);
SettingsValues to_settings(const PipelineConfig& config);

std::string trim(std::string_view text);

// JSON persistence for the module-level preset file the dock edits.
std::string config_to_json(const PipelineConfig& config);
bool config_from_json(std::string_view json, PipelineConfig& out,
                      std::string* error);
bool load_config_file(const std::string& path, PipelineConfig& out,
                      std::string* error);
bool save_config_file(const std::string& path, const PipelineConfig& config,
                      std::string* error);

}  // namespace rs

#endif  // RESAITREA_OBS_RS_CONFIG_HPP
