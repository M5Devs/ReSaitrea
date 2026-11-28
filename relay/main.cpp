// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "relay_config.h"
#include "resaitrea/adaptive_scheduler.h"
#include "resaitrea/ffmpeg_mux_sink.h"
#include "resaitrea/packet_hub.h"
#include "resaitrea/rclone_bridge.h"
#include "resaitrea/redact.h"
#include "resaitrea/queued_sink.h"
#include "resaitrea/srt_transport.h"
#include "resaitrea/websocket_transport.h"

namespace {

using resaitrea::FFmpegMuxConfig;
using resaitrea::FFmpegMuxSink;
using resaitrea::IPacketSink;
using resaitrea::PacketHub;
using resaitrea::RcloneBridge;
using resaitrea::RcloneBridgeConfig;
using resaitrea::RcloneIngestConfig;
using resaitrea::RcloneIngestStats;
using resaitrea::RcloneMediaIngest;
using resaitrea::QueuedSink;
using resaitrea::SrtSink;
using resaitrea::SrtSinkConfig;
using resaitrea::SrtSource;
using resaitrea::SrtSourceConfig;
using resaitrea::WebSocketSink;
using resaitrea::WebSocketSource;
using resaitrea::WebSocketSourceConfig;
using resaitrea::relay::Config;
using resaitrea::relay::OutputConfig;

std::atomic<bool> g_stop{false};

void handle_signal(int /*signal*/) { g_stop.store(true); }

void log_line(const char* level, const std::string& message) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
  std::tm utc{};
  gmtime_r(&seconds, &utc);
  char stamp[32] = {0};
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
  std::fprintf(stderr, "%s [%s] %s\n", stamp, level, message.c_str());
}

bool starts_with(const std::string& text, const char* prefix) {
  return text.rfind(prefix, 0) == 0;
}

struct Output {
  std::string url;
  std::string kind;
  bool primary = false;
  std::shared_ptr<IPacketSink> sink;
};

std::string kind_of(const std::string& url) {
  if (starts_with(url, "srt://")) {
    return "srt";
  }
  if (starts_with(url, "rtmp://") || starts_with(url, "rtmps://")) {
    return "rtmp";
  }
  return "file";
}

std::shared_ptr<IPacketSink> create_sink(const OutputConfig& output,
                                         std::string& error) {
  if (kind_of(output.url) == "srt") {
#if defined(RESAITREA_HAS_SRT)
    SrtSinkConfig config;
    config.url = output.url;
    config.max_queue = output.max_queue;
    auto sink = std::make_shared<SrtSink>(config);
    if (!sink->start(&error)) {
      return nullptr;
    }
    return sink;
#else
    error = "this build has no SRT support";
    return nullptr;
#endif
  }

#if defined(RESAITREA_HAS_FFMPEG)
  FFmpegMuxConfig config;
  config.url = output.url;
  config.format = output.format;
  config.video_codec = output.video_codec;
  config.max_queue = output.max_queue;
  config.options = output.options;
  auto sink = std::make_shared<FFmpegMuxSink>(config);
  if (!sink->start(&error)) {
    return nullptr;
  }
  return sink;
#else
  error = "this build has no FFmpeg support (needed for " + output.url + ")";
  return nullptr;
#endif
}

nlohmann::json sink_stats_json(const Output& output) {
  nlohmann::json entry;
  entry["url"] = output.url;
  entry["kind"] = output.kind;
  entry["role"] = output.primary ? "primary" : "secondary";
  if (auto* queued = dynamic_cast<QueuedSink*>(output.sink.get())) {
    const auto stats = queued->stats();
    entry["enqueued"] = stats.enqueued;
    entry["sent"] = stats.sent;
    entry["refused"] = stats.refused;
    entry["failed"] = stats.failed;
    entry["queue_depth"] = stats.queue_depth;
    entry["peak_queue_depth"] = stats.peak_queue_depth;
  }
  return entry;
}

using RcloneIngests = std::vector<std::unique_ptr<RcloneMediaIngest>>;

std::string health_json(const PacketHub& hub, const WebSocketSource& websocket,
                        const SrtSource* srt, const RcloneBridge* rclone,
                        const RcloneIngests* ingests,
                        const std::vector<Output>& outputs,
                        std::int64_t uptime_seconds) {
  const auto stats = hub.stats();

  nlohmann::json root;
  root["status"] = "ok";
  root["service"] = "resaitrea-relay";
  root["version"] = "0.1.0";
  root["uptime_seconds"] = uptime_seconds;
  root["published"] = stats.published;
  root["forwarded"] = stats.forwarded;
  root["dropped"] = stats.dropped;
  root["refused"] = stats.refused;

  const auto ws_stats = websocket.stats();
  root["ingest"]["websocket"]["connections"] = ws_stats.connections;
  root["ingest"]["websocket"]["packets"] = ws_stats.packets;
  root["ingest"]["websocket"]["malformed"] = ws_stats.malformed;
  root["ingest"]["websocket"]["rejected"] = ws_stats.rejected;

  if (srt != nullptr) {
    const auto srt_stats = srt->stats();
    root["ingest"]["srt"]["connections"] = srt_stats.connections;
    root["ingest"]["srt"]["packets"] = srt_stats.packets;
    root["ingest"]["srt"]["malformed"] = srt_stats.malformed;
  }

  for (const auto& output : outputs) {
    if (output.sink) {
      root["outputs"].push_back(sink_stats_json(output));
    }
  }

  if (rclone != nullptr) {
    const auto bridge_stats = rclone->stats();
    root["rclone"]["running"] = rclone->running();
    // The staging URL is loopback-only, but never echo a token-bearing remote.
    root["rclone"]["base_url"] = resaitrea::redact_secrets(rclone->base_url());
    root["rclone"]["requests"] = bridge_stats.requests;
    root["rclone"]["bytes"] = bridge_stats.bytes;
    root["rclone"]["failures"] = bridge_stats.failures;
    const std::string error = rclone->last_error();
    if (!error.empty()) {
      root["rclone"]["last_error"] = resaitrea::redact_secrets(error);
    }
    if (ingests != nullptr) {
      for (const auto& ingest : *ingests) {
        const RcloneIngestStats ingest_stats = ingest->stats();
        root["rclone"]["ingest"].push_back({{"passes", ingest_stats.opened},
                                            {"packets", ingest_stats.packets},
                                            {"bytes", ingest_stats.bytes},
                                            {"failed", ingest_stats.failed}});
      }
    }
  }

  return root.dump();
}

void log_stats(const PacketHub& hub, const WebSocketSource& websocket,
               const SrtSource* srt, const RcloneBridge* rclone,
               const RcloneIngests* ingests, const std::vector<Output>& outputs,
               std::int64_t uptime_seconds) {
  log_line("stats", health_json(hub, websocket, srt, rclone, ingests, outputs,
                                uptime_seconds));
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);
  std::signal(SIGPIPE, SIG_IGN);

  Config config;
  const auto parsed = resaitrea::relay::parse_command_line(config, argc, argv);
  switch (parsed.action) {
    case resaitrea::relay::CliAction::ShowHelp:
      std::printf("%s", resaitrea::relay::usage().c_str());
      return 0;
    case resaitrea::relay::CliAction::ShowVersion:
      std::printf("resaitrea-relay 0.1.0 (libresaitrea)\n");
      return 0;
    case resaitrea::relay::CliAction::Error:
      std::fprintf(stderr, "error: %s\n\n%s", parsed.message.c_str(),
                   resaitrea::relay::usage().c_str());
      return 2;
    case resaitrea::relay::CliAction::Run:
      break;
  }

  if (config.outputs.empty()) {
    std::fprintf(stderr,
                 "error: at least one --out target is required\n\n%s",
                 resaitrea::relay::usage().c_str());
    return 2;
  }

  resaitrea::SchedulerConfig scheduler_config;
  scheduler_config.high_watermark = config.high_watermark;
  scheduler_config.critical_watermark = config.critical_watermark;
  scheduler_config.low_watermark = config.low_watermark;
  if (!scheduler_config.valid()) {
    std::fprintf(stderr,
                 "error: invalid watermarks (low <= high <= critical)\n");
    return 2;
  }

  PacketHub hub(scheduler_config);

  std::vector<Output> outputs;
  outputs.reserve(config.outputs.size());
  for (std::size_t i = 0; i < config.outputs.size(); ++i) {
    const auto& output_config = config.outputs[i];
    std::string error;
    auto sink = create_sink(output_config, error);
    if (!sink) {
      log_line("error", "output " + output_config.url + " unavailable: " + error);
      continue;
    }
    Output output;
    output.url = output_config.url;
    output.kind = kind_of(output_config.url);
    output.sink = std::move(sink);
    outputs.push_back(std::move(output));
    log_line("info", "output " + outputs.back().url + " ready");
  }

  if (outputs.empty()) {
    log_line("error", "no output could be opened, exiting");
    return 1;
  }

  // The configured primary may have failed to open; promote the first survivor.
  const std::size_t primary_index =
      config.primary_output < outputs.size() ? config.primary_output : 0;
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    outputs[i].primary = i == primary_index;
  }
  if (!hub.add_sink(outputs[primary_index].sink, PacketHub::SinkRole::Primary)) {
    log_line("error", "cannot register the primary output");
    return 1;
  }
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    if (i == primary_index) {
      continue;
    }
    hub.add_sink(outputs[i].sink, PacketHub::SinkRole::Secondary);
  }

  WebSocketSourceConfig source_config;
  source_config.host = config.ws_host;
  source_config.port = config.ws_port;
  source_config.path = config.ws_path;
  source_config.token = config.token;
  source_config.health_path = config.health_path;
  source_config.tls_cert_file = config.ws_cert_file;
  source_config.tls_key_file = config.ws_key_file;

  WebSocketSource websocket_source(source_config);

  std::unique_ptr<SrtSource> srt_source;
  if (!config.srt_listen.empty()) {
#if defined(RESAITREA_HAS_SRT)
    SrtSourceConfig srt_config;
    srt_config.url = config.srt_listen;
    srt_source = std::make_unique<SrtSource>(srt_config);
#else
    log_line("warn", "ignoring --listen-srt: this build has no SRT support");
#endif
  }

  // Cloud bridge: stage the remote over loopback so its media can be published
  // to exactly the same fan-out targets as a live device.
  std::unique_ptr<RcloneBridge> rclone_bridge;
  RcloneIngests rclone_ingests;
  std::vector<std::thread> rclone_threads;
  if (!config.rclone_remote.empty() || !config.rclone_ingest.empty()) {
    if (config.rclone_remote.empty()) {
      log_line("warn", "ignoring --rclone-ingest: no --rclone-remote to serve");
    } else {
      RcloneBridgeConfig bridge_config;
      bridge_config.binary = config.rclone_binary;
      bridge_config.remote = config.rclone_remote;
      rclone_bridge = std::make_unique<RcloneBridge>(bridge_config);
      std::string bridge_error;
      if (!rclone_bridge->start(&bridge_error)) {
        log_line("error", "rclone bridge unavailable: " +
                              resaitrea::redact_secrets(bridge_error));
        rclone_bridge.reset();
      } else {
        log_line("info", "rclone staging ready on " + rclone_bridge->base_url() +
                             " (remote " +
                             resaitrea::redact_secrets(config.rclone_remote) + ")");
      }
    }
  }

  if (rclone_bridge) {
    std::vector<std::string> media = config.rclone_ingest;
    if (media.empty() && config.rclone_interval_seconds > 0) {
      std::vector<resaitrea::RcloneFile> files;
      std::string list_error;
      if (rclone_bridge->list(config.rclone_path, files, &list_error)) {
        for (const auto& file : files) {
          if (file.is_media) {
            media.push_back(config.rclone_path.empty()
                                ? file.path
                                : config.rclone_path + "/" + file.path);
          }
        }
        log_line("info", "rclone library: " + std::to_string(media.size()) +
                             " media file(s) found");
      } else {
        log_line("warn", "cannot list the rclone remote: " +
                             resaitrea::redact_secrets(list_error));
      }
    }
    for (const auto& file : media) {
      RcloneIngestConfig ingest_config;
      ingest_config.path = config.rclone_path.empty()
                               ? file
                               : config.rclone_path + "/" + file;
      ingest_config.loop = config.rclone_loop;
      ingest_config.iterations = config.rclone_loop ? 0 : 1;
      auto ingest =
          std::make_unique<RcloneMediaIngest>(*rclone_bridge, ingest_config);
      auto* ingest_ptr = ingest.get();
      rclone_ingests.push_back(std::move(ingest));
      rclone_threads.emplace_back([&hub, ingest_ptr, file] {
        const bool ok = ingest_ptr->pump(hub, [] { return g_stop.load(); });
        log_line(ok ? "info" : "warn",
                 "rclone ingest " + file + (ok ? " finished" : " could not open"));
      });
      log_line("info", "publishing " + file + " from the rclone staging area");
    }
  }

  const auto started_at = std::chrono::steady_clock::now();
  const auto uptime = [&started_at] {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started_at)
            .count());
  };

  websocket_source.set_packet_handler(
      [&hub](const resaitrea::PacketPtr& packet) { hub.publish(packet); });
  websocket_source.set_health_provider([&] {
    return health_json(hub, websocket_source, srt_source.get(),
                       rclone_bridge.get(), &rclone_ingests, outputs, uptime());
  });

  std::string error;
  if (!websocket_source.start(&error)) {
    log_line("error", "websocket ingest failed: " + error);
    return 1;
  }
  const bool tls = !config.ws_cert_file.empty() && !config.ws_key_file.empty();
  if (tls && !resaitrea::websocket_tls_supported()) {
    log_line("error", "TLS listener configured but this build has no TLS backend");
    return 1;
  }
  log_line("info", std::string("listening on ") + (tls ? "wss://" : "ws://") +
                       config.ws_host + ":" +
                       std::to_string(websocket_source.port()) + config.ws_path +
                       " (health " + config.health_path + ")");

  if (srt_source) {
    srt_source->set_packet_handler(
        [&hub](const resaitrea::PacketPtr& packet) { hub.publish(packet); });
    if (!srt_source->start(&error)) {
      log_line("error", "srt ingest failed: " + error);
      srt_source.reset();
    } else {
      log_line("info", "listening on " + config.srt_listen + " (port " +
                           std::to_string(srt_source->port()) + ")");
    }
  }

  log_line("info", "relay running with " + std::to_string(outputs.size()) +
                       " output(s), primary=" + outputs[primary_index].url);

  const auto interval =
      std::chrono::seconds(config.stats_interval_seconds > 0
                               ? config.stats_interval_seconds
                               : 0);
  auto next_stats = std::chrono::steady_clock::now() + interval;

  while (!g_stop.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (interval.count() > 0 && std::chrono::steady_clock::now() >= next_stats) {
      log_stats(hub, websocket_source, srt_source.get(), rclone_bridge.get(),
                &rclone_ingests, outputs, uptime());
      next_stats = std::chrono::steady_clock::now() + interval;
    }
  }

  log_line("info", "shutting down");
  for (auto& ingest : rclone_ingests) {
    ingest->quit();
  }
  for (auto& thread : rclone_threads) {
    if (thread.joinable()) {
      thread.join();
    }
  }
  for (const auto& ingest : rclone_ingests) {
    const auto ingest_stats = ingest->stats();
    if (ingest_stats.packets > 0) {
      log_line("info", "rclone ingest published " +
                           std::to_string(ingest_stats.packets) + " packets");
    }
  }
  rclone_ingests.clear();
  if (rclone_bridge) {
    rclone_bridge->stop();
  }
  websocket_source.stop();
  if (srt_source) {
    srt_source->stop();
  }

  for (auto& output : outputs) {
    if (auto* queued = dynamic_cast<QueuedSink*>(output.sink.get())) {
      queued->flush(std::chrono::seconds(3));
    }
  }
  for (auto& output : outputs) {
    if (auto* mux = dynamic_cast<FFmpegMuxSink*>(output.sink.get())) {
      mux->stop();
    } else if (auto* srt = dynamic_cast<SrtSink*>(output.sink.get())) {
      srt->stop();
    } else if (auto* websocket = dynamic_cast<WebSocketSink*>(output.sink.get())) {
      websocket->stop();
    }
  }

  log_stats(hub, websocket_source, nullptr, rclone_bridge.get(), &rclone_ingests,
            outputs, uptime());
  log_line("info", "relay stopped");
  return 0;
}
