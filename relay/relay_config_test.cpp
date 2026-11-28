// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "relay_config.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using resaitrea::relay::CliAction;
using resaitrea::relay::Config;
using resaitrea::relay::parse_command_line;

class Argv {
 public:
  explicit Argv(std::vector<std::string> args) : storage_(std::move(args)) {
    for (auto& arg : storage_) {
      pointers_.push_back(arg.data());
    }
  }
  int argc() const { return static_cast<int>(pointers_.size()); }
  char** argv() { return pointers_.data(); }

 private:
  std::vector<std::string> storage_;
  std::vector<char*> pointers_;
};

void clear_relay_env() {
  for (const char* name :
       {"PORT", "RELAY_TOKEN", "RELAY_WS_PATH", "RELAY_SRT_LISTEN",
        "RELAY_OUTPUTS", "RELAY_PRIMARY", "RELAY_HIGH_WATERMARK",
        "RELAY_CRITICAL_WATERMARK", "RELAY_LOW_WATERMARK",
        "RELAY_STATS_INTERVAL"}) {
    ::unsetenv(name);
  }
}

std::filesystem::path write_config(const std::string& body) {
  const auto path = std::filesystem::temp_directory_path() /
                    ("resaitrea-relay-" + std::to_string(::getpid()) + ".json");
  std::ofstream file(path);
  file << body;
  return path;
}

}  // namespace

TEST(RelayConfig, LoadsJsonFile) {
  const auto path = write_config(R"({
    "listen": {"host": "127.0.0.1", "port": 9999, "path": "/in",
               "token": "abc", "health_path": "/live", "srt": "srt://0.0.0.0:9000?mode=listener"},
    "scheduler": {"high_watermark": 3, "critical_watermark": 9, "low_watermark": 1},
    "primary_output": 1,
    "stats_interval_seconds": 4,
    "outputs": [
      {"url": "rtmp://a/key", "format": "flv", "video_codec": "h264",
       "options": {"rw_timeout": "5000000"}},
      {"url": "/tmp/rec.ts", "max_queue": 7}
    ]
  })");

  clear_relay_env();
  Argv argv({"resaitrea-relay", "--config", path.string()});
  Config config;
  const auto result = parse_command_line(config, argv.argc(), argv.argv());

  ASSERT_EQ(result.action, CliAction::Run) << result.message;
  EXPECT_EQ(config.ws_host, "127.0.0.1");
  EXPECT_EQ(config.ws_port, 9999);
  EXPECT_EQ(config.ws_path, "/in");
  EXPECT_EQ(config.token, "abc");
  EXPECT_EQ(config.health_path, "/live");
  EXPECT_EQ(config.srt_listen, "srt://0.0.0.0:9000?mode=listener");
  EXPECT_EQ(config.high_watermark, 3u);
  EXPECT_EQ(config.critical_watermark, 9u);
  EXPECT_EQ(config.low_watermark, 1u);
  EXPECT_EQ(config.primary_output, 1u);
  EXPECT_EQ(config.stats_interval_seconds, 4);
  ASSERT_EQ(config.outputs.size(), 2u);
  EXPECT_EQ(config.outputs[0].url, "rtmp://a/key");
  EXPECT_EQ(config.outputs[0].format, "flv");
  ASSERT_EQ(config.outputs[0].options.size(), 1u);
  EXPECT_EQ(config.outputs[0].options[0].first, "rw_timeout");
  EXPECT_EQ(config.outputs[1].max_queue, 7u);

  std::filesystem::remove(path);
}

TEST(RelayConfig, FlagsOverrideEnvironmentAndFile) {
  const auto path = write_config(R"({
    "listen": {"port": 1111},
    "outputs": [{"url": "rtmp://from-file"}]
  })");

  clear_relay_env();
  ::setenv("PORT", "2222", 1);
  ::setenv("RELAY_TOKEN", "from-env", 1);
  ::setenv("RELAY_OUTPUTS", "rtmp://env-a,rtmp://env-b", 1);
  ::setenv("RELAY_HIGH_WATERMARK", "8", 1);

  Argv argv({"resaitrea-relay", "--config", path.string(), "--listen-ws",
             "0.0.0.0:3333", "--token", "from-flag", "--out", "srt://flag:9000",
             "--primary", "0", "--low-watermark", "2"});
  Config config;
  const auto result = parse_command_line(config, argv.argc(), argv.argv());
  ASSERT_EQ(result.action, CliAction::Run) << result.message;

  EXPECT_EQ(config.ws_port, 3333);          // flag beats env and file
  EXPECT_EQ(config.token, "from-flag");     // flag beats env
  EXPECT_EQ(config.high_watermark, 8u);     // env beats default
  EXPECT_EQ(config.low_watermark, 2u);      // flag
  ASSERT_EQ(config.outputs.size(), 1u);     // --out replaces env outputs
  EXPECT_EQ(config.outputs[0].url, "srt://flag:9000");

  clear_relay_env();
  std::filesystem::remove(path);
}

TEST(RelayConfig, ParsesOutputModifiers) {
  clear_relay_env();
  Argv argv({"resaitrea-relay", "--out", "rtmp://host/key", "--out-format",
             "flv", "--out-option", "rw_timeout=5000000", "--out", "/tmp/a.ts"});
  Config config;
  const auto result = parse_command_line(config, argv.argc(), argv.argv());
  ASSERT_EQ(result.action, CliAction::Run) << result.message;
  ASSERT_EQ(config.outputs.size(), 2u);
  EXPECT_EQ(config.outputs[0].format, "flv");
  ASSERT_EQ(config.outputs[0].options.size(), 1u);
  EXPECT_EQ(config.outputs[0].options[0].second, "5000000");
  EXPECT_EQ(config.outputs[1].url, "/tmp/a.ts");
  EXPECT_TRUE(config.outputs[1].format.empty());
}

TEST(RelayConfig, RejectsBadInput) {
  clear_relay_env();
  {
    Argv argv({"resaitrea-relay", "--bogus"});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::Error);
  }
  {
    Argv argv({"resaitrea-relay", "--listen-ws", "no-port"});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::Error);
  }
  {
    Argv argv({"resaitrea-relay", "--out-format", "flv"});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::Error);
  }
  {
    const auto path = write_config("{ not json }");
    Argv argv({"resaitrea-relay", "--config", path.string()});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::Error);
    std::filesystem::remove(path);
  }
}

TEST(RelayConfig, HelpAndVersionShortCircuit) {
  clear_relay_env();
  {
    Argv argv({"resaitrea-relay", "--help"});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::ShowHelp);
  }
  {
    Argv argv({"resaitrea-relay", "--version"});
    Config config;
    EXPECT_EQ(parse_command_line(config, argv.argc(), argv.argv()).action,
              CliAction::ShowVersion);
  }
  const auto text = resaitrea::relay::usage();
  EXPECT_NE(text.find("--out"), std::string::npos);
  EXPECT_NE(text.find("--listen-ws"), std::string::npos);
  EXPECT_NE(text.find("RELAY_OUTPUTS"), std::string::npos);
}
