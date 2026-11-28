// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_config.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace rs {

namespace {

using nlohmann::json;

std::string lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool starts_with_ci(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         lower(text.substr(0, prefix.size())) == prefix;
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream stream(text);
  std::string line;
  while (std::getline(stream, line)) {
    lines.push_back(trim(line));
  }
  return lines;
}

bool is_comment_or_blank(const std::string& line) {
  return line.empty() || line.front() == '#';
}

TargetConfig target_from_url(const std::string& url, const std::string& token) {
  TargetConfig target;
  target.url = url;
  target.kind = kind_for_url(url);
  if (target.kind == TargetKind::WebSocket) {
    target.token = token;
  }
  return target;
}

}  // namespace

std::string trim(std::string_view text) {
  const auto begin = std::find_if_not(text.begin(), text.end(), [](unsigned char c) {
    return std::isspace(c) != 0;
  });
  const auto end = std::find_if_not(text.rbegin(), text.rend(), [](unsigned char c) {
                      return std::isspace(c) != 0;
                    }).base();
  if (begin >= end) {
    return {};
  }
  return std::string(begin, end);
}

TargetKind kind_for_url(std::string_view url) {
  if (starts_with_ci(url, "ws://") || starts_with_ci(url, "wss://")) {
    return TargetKind::WebSocket;
  }
  if (starts_with_ci(url, "srt://")) {
    return TargetKind::Srt;
  }
  return TargetKind::Ffmpeg;
}

std::string kind_name(TargetKind kind) {
  switch (kind) {
    case TargetKind::WebSocket:
      return "ws";
    case TargetKind::Srt:
      return "srt";
    case TargetKind::Ffmpeg:
      break;
  }
  return "ffmpeg";
}

bool parse_kind(std::string_view name, TargetKind& out) {
  const std::string value = lower(trim(name));
  if (value == "ws" || value == "websocket" || value == "wss") {
    out = TargetKind::WebSocket;
    return true;
  }
  if (value == "srt") {
    out = TargetKind::Srt;
    return true;
  }
  if (value == "ffmpeg" || value == "rtmp" || value == "rtmps" ||
      value == "file") {
    out = TargetKind::Ffmpeg;
    return true;
  }
  return false;
}

PipelineConfig from_settings(const SettingsValues& values) {
  PipelineConfig config;

  const std::string relay = trim(values.relay_url);
  if (!relay.empty()) {
    config.targets.push_back(target_from_url(relay, trim(values.relay_token)));
  }

  for (const std::string& line : split_lines(values.targets)) {
    if (is_comment_or_blank(line)) {
      continue;
    }
    config.targets.push_back(target_from_url(line, {}));
  }

  if (config.targets.empty()) {
    config.primary_index = 0;
  } else {
    const auto requested = static_cast<std::size_t>(std::max<long long>(0, values.primary));
    config.primary_index = std::min(requested, config.targets.size() - 1);
  }
  return config;
}

SettingsValues to_settings(const PipelineConfig& config) {
  SettingsValues values;
  std::size_t index = 0;
  for (const TargetConfig& target : config.targets) {
    const bool is_relay = target.kind == TargetKind::WebSocket ||
                          target.kind == TargetKind::Srt;
    if (is_relay && values.relay_url.empty()) {
      values.relay_url = target.url;
      values.relay_token = target.token;
    } else {
      if (!values.targets.empty()) {
        values.targets += '\n';
      }
      values.targets += target.url;
    }
    if (index == config.primary_index) {
      values.primary = static_cast<long long>(index);
    }
    ++index;
  }
  return values;
}

std::string config_to_json(const PipelineConfig& config) {
  json root;
  root["version"] = 1;
  root["primary"] = config.primary_index;
  root["scheduler"] = {
      {"high_watermark", config.scheduler.high_watermark},
      {"critical_watermark", config.scheduler.critical_watermark},
      {"low_watermark", config.scheduler.low_watermark},
      {"drop_b_frames", config.scheduler.drop_b_frames},
      {"drop_non_key_when_critical", config.scheduler.drop_non_key_when_critical},
  };

  json targets = json::array();
  for (const TargetConfig& target : config.targets) {
    json entry = {
        {"kind", kind_name(target.kind)},
        {"url", target.url},
        {"token", target.token},
        {"format", target.format},
        {"video_codec", target.video_codec},
        {"video_stream_index", target.video_stream_index},
        {"max_queue", target.max_queue},
    };
    if (!target.extradata.empty()) {
      entry["extradata_size"] = target.extradata.size();
    }
    targets.push_back(std::move(entry));
  }
  root["targets"] = std::move(targets);
  return root.dump(2);
}

bool config_from_json(std::string_view text, PipelineConfig& out,
                      std::string* error) {
  const auto fail = [error](const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };

  json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return fail("config is not a JSON object");
  }

  PipelineConfig config;
  const auto scheduler = root.find("scheduler");
  if (scheduler != root.end() && scheduler->is_object()) {
    config.scheduler.high_watermark =
        scheduler->value("high_watermark", config.scheduler.high_watermark);
    config.scheduler.critical_watermark = scheduler->value(
        "critical_watermark", config.scheduler.critical_watermark);
    config.scheduler.low_watermark =
        scheduler->value("low_watermark", config.scheduler.low_watermark);
    config.scheduler.drop_b_frames =
        scheduler->value("drop_b_frames", config.scheduler.drop_b_frames);
    config.scheduler.drop_non_key_when_critical = scheduler->value(
        "drop_non_key_when_critical", config.scheduler.drop_non_key_when_critical);
    if (!config.scheduler.valid()) {
      return fail("scheduler watermarks are inverted");
    }
  }

  const auto targets = root.find("targets");
  if (targets != root.end()) {
    if (!targets->is_array()) {
      return fail("'targets' must be an array");
    }
    for (const json& entry : *targets) {
      if (!entry.is_object()) {
        return fail("every target must be an object");
      }
      TargetConfig target;
      target.url = entry.value("url", std::string());
      if (target.url.empty()) {
        return fail("target without url");
      }
      const std::string kind = entry.value("kind", std::string());
      if (!kind.empty() && !parse_kind(kind, target.kind)) {
        return fail("unknown target kind '" + kind + "'");
      } else if (kind.empty()) {
        target.kind = kind_for_url(target.url);
      }
      target.token = entry.value("token", std::string());
      target.format = entry.value("format", std::string());
      target.video_codec = entry.value("video_codec", std::string("h264"));
      target.video_stream_index = entry.value("video_stream_index", 0);
      target.max_queue = entry.value(
          "max_queue", static_cast<std::size_t>(target.max_queue));
      if (target.max_queue == 0) {
        return fail("target max_queue must be positive");
      }
      config.targets.push_back(std::move(target));
    }
  }

  const auto primary = root.value("primary", 0LL);
  if (primary < 0) {
    return fail("'primary' must not be negative");
  }
  config.primary_index =
      config.targets.empty()
          ? 0
          : std::min(static_cast<std::size_t>(primary), config.targets.size() - 1);

  out = std::move(config);
  return true;
}

bool load_config_file(const std::string& path, PipelineConfig& out,
                      std::string* error) {
  std::ifstream file(path);
  if (!file) {
    if (error != nullptr) {
      *error = "cannot open " + path;
    }
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return config_from_json(buffer.str(), out, error);
}

bool save_config_file(const std::string& path, const PipelineConfig& config,
                      std::string* error) {
  std::error_code code;
  const std::filesystem::path target(path);
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), code);
  }
  std::ofstream file(path, std::ios::trunc);
  if (!file) {
    if (error != nullptr) {
      *error = "cannot write " + path;
    }
    return false;
  }
  file << config_to_json(config) << '\n';
  return static_cast<bool>(file);
}

}  // namespace rs
