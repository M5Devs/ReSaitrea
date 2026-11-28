// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_RELAY_CONFIG_H
#define RESAITREA_RELAY_CONFIG_H

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace resaitrea::relay {

struct OutputConfig {
  std::string url;     // rtmp://, rtmps://, srt://, or a file path
  std::string format;  // optional muxer override
  std::string video_codec = "h264";
  std::size_t max_queue = 128;
  std::vector<std::pair<std::string, std::string>> options;
};

struct Config {
  // WebSocket tunnel ingest (always on; it also serves the health endpoint).
  std::string ws_host = "0.0.0.0";
  int ws_port = 8080;
  std::string ws_path = "/stream";
  std::string token;
  std::string health_path = "/healthz";

  // Optional SRT ingest, e.g. "srt://0.0.0.0:9000?mode=listener".
  std::string srt_listen;

  // Terminate TLS on the ingest port (both set = wss:// + https://health).
  std::string ws_cert_file;
  std::string ws_key_file;

  // rclone cloud bridge: stage a remote over loopback HTTP and optionally
  // publish the files it holds as if they were a live source.
  std::string rclone_binary = "rclone";
  std::string rclone_remote;  // e.g. ":local:/srv/media" or "s3:bucket/live"
  std::string rclone_path;    // sub-path inside the remote
  std::vector<std::string> rclone_ingest;  // remote-relative files to publish
  bool rclone_loop = false;                // loop the ingested files forever
  int rclone_interval_seconds = 0;         // >0 = re-publish libraries on a timer

  // Fan-out targets; index `primary_output` is never shed.
  std::vector<OutputConfig> outputs;
  std::size_t primary_output = 0;

  // AdaptiveScheduler watermarks.
  std::size_t high_watermark = 16;
  std::size_t critical_watermark = 64;
  std::size_t low_watermark = 4;

  int stats_interval_seconds = 10;
};

enum class CliAction {
  Run,
  ShowHelp,
  ShowVersion,
  Error,
};

struct CliResult {
  CliAction action = CliAction::Run;
  std::string message;
};

// Applies defaults <- JSON file <- environment <- command line flags.
CliResult parse_command_line(Config& config, int argc, char** argv);

// Loads a JSON config file into `config` (missing keys keep their values).
bool load_config_file(Config& config, const std::string& path,
                      std::string* error);

std::string usage();

}  // namespace resaitrea::relay

#endif  // RESAITREA_RELAY_CONFIG_H
