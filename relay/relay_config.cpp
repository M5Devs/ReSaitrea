// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "relay_config.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace resaitrea::relay {
namespace {

using json = nlohmann::json;

bool parse_size(const std::string& text, std::size_t& out) {
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  out = static_cast<std::size_t>(value);
  return true;
}

std::vector<std::string> split(const std::string& text, char separator) {
  std::vector<std::string> parts;
  std::string current;
  std::istringstream stream(text);
  while (std::getline(stream, current, separator)) {
    if (!current.empty()) {
      parts.push_back(current);
    }
  }
  return parts;
}

bool parse_host_port(const std::string& text, std::string& host, int& port) {
  const auto colon = text.rfind(':');
  if (colon == std::string::npos) {
    return false;
  }
  host = text.substr(0, colon);
  const std::string port_text = text.substr(colon + 1);
  char* end = nullptr;
  const long value = std::strtol(port_text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || value < 0 || value > 65535) {
    return false;
  }
  port = static_cast<int>(value);
  return true;
}

void apply_scheduler_json(Config& config, const json& node) {
  if (!node.is_object()) {
    return;
  }
  if (node.contains("high_watermark")) {
    config.high_watermark = node["high_watermark"].get<std::size_t>();
  }
  if (node.contains("critical_watermark")) {
    config.critical_watermark = node["critical_watermark"].get<std::size_t>();
  }
  if (node.contains("low_watermark")) {
    config.low_watermark = node["low_watermark"].get<std::size_t>();
  }
}

void apply_env(Config& config) {
  if (const char* port = std::getenv("PORT"); port != nullptr) {
    const int value = std::atoi(port);
    if (value > 0) {
      config.ws_port = value;
    }
  }
  if (const char* token = std::getenv("RELAY_TOKEN"); token != nullptr) {
    config.token = token;
  }
  if (const char* path = std::getenv("RELAY_WS_PATH"); path != nullptr) {
    config.ws_path = path;
  }
  if (const char* srt = std::getenv("RELAY_SRT_LISTEN"); srt != nullptr) {
    config.srt_listen = srt;
  }
  if (const char* outputs = std::getenv("RELAY_OUTPUTS"); outputs != nullptr) {
    config.outputs.clear();
    for (const auto& url : split(outputs, ',')) {
      OutputConfig output;
      output.url = url;
      config.outputs.push_back(std::move(output));
    }
  }
  if (const char* primary = std::getenv("RELAY_PRIMARY"); primary != nullptr) {
    std::size_t value = 0;
    if (parse_size(primary, value)) {
      config.primary_output = value;
    }
  }
  if (const char* high = std::getenv("RELAY_HIGH_WATERMARK"); high != nullptr) {
    std::size_t value = 0;
    if (parse_size(high, value)) {
      config.high_watermark = value;
    }
  }
  if (const char* critical = std::getenv("RELAY_CRITICAL_WATERMARK");
      critical != nullptr) {
    std::size_t value = 0;
    if (parse_size(critical, value)) {
      config.critical_watermark = value;
    }
  }
  if (const char* low = std::getenv("RELAY_LOW_WATERMARK"); low != nullptr) {
    std::size_t value = 0;
    if (parse_size(low, value)) {
      config.low_watermark = value;
    }
  }
  if (const char* interval = std::getenv("RELAY_STATS_INTERVAL");
      interval != nullptr) {
    config.stats_interval_seconds = std::atoi(interval);
  }
  if (const char* cert = std::getenv("RELAY_WS_CERT"); cert != nullptr) {
    config.ws_cert_file = cert;
  }
  if (const char* key = std::getenv("RELAY_WS_KEY"); key != nullptr) {
    config.ws_key_file = key;
  }
  if (const char* binary = std::getenv("RELAY_RCLONE_BINARY"); binary != nullptr) {
    config.rclone_binary = binary;
  }
  if (const char* remote = std::getenv("RELAY_RCLONE_REMOTE"); remote != nullptr) {
    config.rclone_remote = remote;
  }
  if (const char* path = std::getenv("RELAY_RCLONE_PATH"); path != nullptr) {
    config.rclone_path = path;
  }
  if (const char* ingest = std::getenv("RELAY_RCLONE_INGEST"); ingest != nullptr) {
    config.rclone_ingest = split(ingest, ',');
  }
  if (const char* loop = std::getenv("RELAY_RCLONE_LOOP"); loop != nullptr) {
    config.rclone_loop = std::string(loop) == "1" || std::string(loop) == "true";
  }
  if (const char* seconds = std::getenv("RELAY_RCLONE_INTERVAL");
      seconds != nullptr) {
    config.rclone_interval_seconds = std::atoi(seconds);
  }
}

}  // namespace

std::string usage() {
  return R"(resaitrea-relay - headless ReSaitrea relay

Usage: resaitrea-relay [options]

Ingest (the WebSocket tunnel is always enabled):
  --listen-ws <host:port>     Bind address for the WebSocket tunnel (default 0.0.0.0:8080)
  --ws-path <path>            WebSocket path (default /stream)
  --token <token>             Shared secret required from publishers (?token=...)
  --listen-srt <url>          Also accept RSWire over SRT, e.g. srt://0.0.0.0:9000?mode=listener
  --ws-cert <pem>             Serve the tunnel over wss:// (with --ws-key)
  --ws-key <pem>              Private key matching --ws-cert

Cloud bridge (needs the rclone binary next to the relay):
  --rclone-remote <remote>    Remote rclone serves, e.g. :local:/srv/media or s3:bucket/live
  --rclone-binary <path>      rclone executable (default "rclone" from PATH)
  --rclone-path <path>        Sub-directory inside the remote to publish
  --rclone-ingest <file>      Remote-relative media file to publish (repeatable)
  --rclone-loop               Restart the ingested files when they end
  --rclone-interval <s>       Re-scan the remote every <s> seconds (0 = never)

Fan-out (repeat --out for every target):
  --out <url>                 rtmp://, rtmps://, srt://host:port or a file path (.mkv/.ts/.mp4)
  --out-format <name>         Muxer for the preceding --out (flv, matroska, mpegts, mp4)
  --out-option <k=v>          Extra muxer/protocol option for the preceding --out
  --primary <index>           Output that never sheds frames (default 0)
  --high-watermark <n>        Queue depth that starts B-frame shedding (default 16)
  --critical-watermark <n>    Queue depth that sheds all non-key frames (default 64)
  --low-watermark <n>         Queue depth that clears congestion (default 4)

Runtime:
  --config <file.json>        Load settings from JSON (env and flags override it)
  --stats-interval <seconds>  Log interval, 0 disables periodic logs (default 10)
  --help, --version

Environment: PORT, RELAY_TOKEN, RELAY_WS_PATH, RELAY_SRT_LISTEN, RELAY_OUTPUTS
(comma separated), RELAY_PRIMARY, RELAY_HIGH_WATERMARK, RELAY_CRITICAL_WATERMARK,
RELAY_LOW_WATERMARK, RELAY_STATS_INTERVAL, RELAY_WS_CERT, RELAY_WS_KEY,
RELAY_RCLONE_BINARY, RELAY_RCLONE_REMOTE, RELAY_RCLONE_PATH, RELAY_RCLONE_INGEST
(comma separated), RELAY_RCLONE_LOOP, RELAY_RCLONE_INTERVAL.
)";
}

bool load_config_file(Config& config, const std::string& path,
                      std::string* error) {
  std::ifstream file(path);
  if (!file.is_open()) {
    if (error != nullptr) {
      *error = "cannot open config file: " + path;
    }
    return false;
  }

  json root;
  try {
    file >> root;
  } catch (const std::exception& exception) {
    if (error != nullptr) {
      *error = std::string("invalid JSON in ") + path + ": " + exception.what();
    }
    return false;
  }

  try {
    if (root.contains("listen") && root["listen"].is_object()) {
      const auto& listen = root["listen"];
      if (listen.contains("host")) {
        config.ws_host = listen["host"].get<std::string>();
      }
      if (listen.contains("port")) {
        config.ws_port = listen["port"].get<int>();
      }
      if (listen.contains("path")) {
        config.ws_path = listen["path"].get<std::string>();
      }
      if (listen.contains("token")) {
        config.token = listen["token"].get<std::string>();
      }
      if (listen.contains("health_path")) {
        config.health_path = listen["health_path"].get<std::string>();
      }
      if (listen.contains("srt")) {
        config.srt_listen = listen["srt"].get<std::string>();
      }
      if (listen.contains("tls_cert")) {
        config.ws_cert_file = listen["tls_cert"].get<std::string>();
      }
      if (listen.contains("tls_key")) {
        config.ws_key_file = listen["tls_key"].get<std::string>();
      }
    }

    if (root.contains("scheduler")) {
      apply_scheduler_json(config, root["scheduler"]);
    }
    if (root.contains("primary_output")) {
      config.primary_output = root["primary_output"].get<std::size_t>();
    }
    if (root.contains("stats_interval_seconds")) {
      config.stats_interval_seconds = root["stats_interval_seconds"].get<int>();
    }

    if (root.contains("rclone") && root["rclone"].is_object()) {
      const auto& rclone = root["rclone"];
      if (rclone.contains("binary")) {
        config.rclone_binary = rclone["binary"].get<std::string>();
      }
      if (rclone.contains("remote")) {
        config.rclone_remote = rclone["remote"].get<std::string>();
      }
      if (rclone.contains("path")) {
        config.rclone_path = rclone["path"].get<std::string>();
      }
      if (rclone.contains("ingest")) {
        config.rclone_ingest = rclone["ingest"].get<std::vector<std::string>>();
      }
      if (rclone.contains("loop")) {
        config.rclone_loop = rclone["loop"].get<bool>();
      }
      if (rclone.contains("interval_seconds")) {
        config.rclone_interval_seconds = rclone["interval_seconds"].get<int>();
      }
    }

    if (root.contains("outputs")) {
      config.outputs.clear();
      for (const auto& node : root["outputs"]) {
        OutputConfig output;
        output.url = node.value("url", std::string{});
        output.format = node.value("format", std::string{});
        output.video_codec = node.value("video_codec", std::string{"h264"});
        output.max_queue = node.value("max_queue", std::size_t{128});
        if (node.contains("options") && node["options"].is_object()) {
          for (const auto& [key, value] : node["options"].items()) {
            output.options.emplace_back(key, value.get<std::string>());
          }
        }
        if (output.url.empty()) {
          if (error != nullptr) {
            *error = "config file contains an output without a url";
          }
          return false;
        }
        config.outputs.push_back(std::move(output));
      }
    }
  } catch (const std::exception& exception) {
    if (error != nullptr) {
      *error = std::string("invalid config value: ") + exception.what();
    }
    return false;
  }

  return true;
}

CliResult parse_command_line(Config& config, int argc, char** argv) {
  CliResult result;

  std::string config_path;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      config_path = argv[i + 1];
    }
  }
  if (!config_path.empty()) {
    std::string error;
    if (!load_config_file(config, config_path, &error)) {
      result.action = CliAction::Error;
      result.message = error;
      return result;
    }
  }

  apply_env(config);

  bool saw_out_flag = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto value = [&](std::string& out) {
      if (i + 1 >= argc) {
        return false;
      }
      out = argv[++i];
      return true;
    };

    if (arg == "--help" || arg == "-h") {
      result.action = CliAction::ShowHelp;
      return result;
    }
    if (arg == "--version") {
      result.action = CliAction::ShowVersion;
      return result;
    }
    if (arg == "--config") {
      std::string ignored;
      if (!value(ignored)) {
        result.action = CliAction::Error;
        result.message = "--config requires a path";
        return result;
      }
      continue;
    }
    if (arg == "--listen-ws") {
      std::string text;
      if (!value(text) ||
          !parse_host_port(text, config.ws_host, config.ws_port)) {
        result.action = CliAction::Error;
        result.message = "--listen-ws expects host:port";
        return result;
      }
      continue;
    }
    if (arg == "--ws-path") {
      if (!value(config.ws_path)) {
        result.action = CliAction::Error;
        result.message = "--ws-path requires a value";
        return result;
      }
      continue;
    }
    if (arg == "--token") {
      if (!value(config.token)) {
        result.action = CliAction::Error;
        result.message = "--token requires a value";
        return result;
      }
      continue;
    }
    if (arg == "--listen-srt") {
      if (!value(config.srt_listen)) {
        result.action = CliAction::Error;
        result.message = "--listen-srt requires a url";
        return result;
      }
      continue;
    }
    if (arg == "--ws-cert") {
      if (!value(config.ws_cert_file)) {
        result.action = CliAction::Error;
        result.message = "--ws-cert requires a path";
        return result;
      }
      continue;
    }
    if (arg == "--ws-key") {
      if (!value(config.ws_key_file)) {
        result.action = CliAction::Error;
        result.message = "--ws-key requires a path";
        return result;
      }
      continue;
    }
    if (arg == "--rclone-binary") {
      if (!value(config.rclone_binary)) {
        result.action = CliAction::Error;
        result.message = "--rclone-binary requires a path";
        return result;
      }
      continue;
    }
    if (arg == "--rclone-remote") {
      if (!value(config.rclone_remote)) {
        result.action = CliAction::Error;
        result.message = "--rclone-remote requires a remote";
        return result;
      }
      continue;
    }
    if (arg == "--rclone-path") {
      if (!value(config.rclone_path)) {
        result.action = CliAction::Error;
        result.message = "--rclone-path requires a path";
        return result;
      }
      continue;
    }
    if (arg == "--rclone-ingest") {
      std::string file;
      if (!value(file)) {
        result.action = CliAction::Error;
        result.message = "--rclone-ingest requires a file";
        return result;
      }
      config.rclone_ingest.push_back(file);
      continue;
    }
    if (arg == "--rclone-loop") {
      config.rclone_loop = true;
      continue;
    }
    if (arg == "--rclone-interval") {
      std::string text;
      std::size_t seconds = 0;
      if (!value(text) || !parse_size(text, seconds)) {
        result.action = CliAction::Error;
        result.message = "--rclone-interval expects a number";
        return result;
      }
      config.rclone_interval_seconds = static_cast<int>(seconds);
      continue;
    }
    if (arg == "--out") {
      OutputConfig output;
      if (!value(output.url)) {
        result.action = CliAction::Error;
        result.message = "--out requires a url";
        return result;
      }
      // The first flag replaces any file/env target list; later ones append.
      if (!saw_out_flag) {
        config.outputs.clear();
        saw_out_flag = true;
      }
      config.outputs.push_back(std::move(output));
      continue;
    }
    if (arg == "--out-format") {
      std::string format;
      if (!value(format) || config.outputs.empty()) {
        result.action = CliAction::Error;
        result.message = "--out-format must follow an --out";
        return result;
      }
      config.outputs.back().format = format;
      continue;
    }
    if (arg == "--out-option") {
      std::string option;
      if (!value(option) || config.outputs.empty()) {
        result.action = CliAction::Error;
        result.message = "--out-option must follow an --out";
        return result;
      }
      const auto eq = option.find('=');
      if (eq == std::string::npos) {
        result.action = CliAction::Error;
        result.message = "--out-option expects key=value";
        return result;
      }
      config.outputs.back().options.emplace_back(option.substr(0, eq),
                                                 option.substr(eq + 1));
      continue;
    }
    if (arg == "--primary") {
      std::string text;
      std::size_t index = 0;
      if (!value(text) || !parse_size(text, index)) {
        result.action = CliAction::Error;
        result.message = "--primary expects an index";
        return result;
      }
      config.primary_output = index;
      continue;
    }
    if (arg == "--high-watermark" || arg == "--critical-watermark" ||
        arg == "--low-watermark" || arg == "--stats-interval") {
      std::string text;
      std::size_t number = 0;
      if (!value(text) || !parse_size(text, number)) {
        result.action = CliAction::Error;
        result.message = arg + " expects a number";
        return result;
      }
      if (arg == "--high-watermark") {
        config.high_watermark = number;
      } else if (arg == "--critical-watermark") {
        config.critical_watermark = number;
      } else if (arg == "--low-watermark") {
        config.low_watermark = number;
      } else {
        config.stats_interval_seconds = static_cast<int>(number);
      }
      continue;
    }

    result.action = CliAction::Error;
    result.message = "unknown option: " + arg;
    return result;
  }

  return result;
}

}  // namespace resaitrea::relay
