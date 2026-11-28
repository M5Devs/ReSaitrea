// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_output.hpp"

#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>

#include "rs_packet_map.hpp"
#include "rs_registry.hpp"

namespace rs {

namespace {

std::mutex g_preset_mutex;
std::string g_preset_path;

SettingsValues read_settings(obs_data* settings) {
  SettingsValues values;
  if (settings == nullptr) {
    return values;
  }
  values.relay_url = obs_data_get_string(settings, kSettingRelayUrl);
  values.relay_token = obs_data_get_string(settings, kSettingRelayToken);
  values.targets = obs_data_get_string(settings, kSettingTargets);
  values.primary = obs_data_get_int(settings, kSettingPrimary);
  return values;
}

// Defaults must never overwrite what the user already configured, which is
// exactly what obs_data_set_default_* is for (libobs also calls get_defaults
// when it instantiates the output).
void write_defaults(obs_data* settings, const SettingsValues& values) {
  if (settings == nullptr) {
    return;
  }
  obs_data_set_default_string(settings, kSettingRelayUrl, values.relay_url.c_str());
  obs_data_set_default_string(settings, kSettingRelayToken, values.relay_token.c_str());
  obs_data_set_default_string(settings, kSettingTargets, values.targets.c_str());
  obs_data_set_default_int(settings, kSettingPrimary, values.primary);
}

// The encoder decides the actual codec; FFmpeg muxers must be told which one
// they are about to receive.
std::string video_codec_of(const obs_output* output) {
  obs_encoder_t* encoder =
      output != nullptr ? obs_output_get_video_encoder(output) : nullptr;
  const char* codec = encoder != nullptr ? obs_encoder_get_codec(encoder) : nullptr;
  return codec != nullptr ? std::string(codec) : std::string();
}

std::vector<std::uint8_t> video_extradata_of(const obs_output* output) {
  obs_encoder_t* encoder =
      output != nullptr ? obs_output_get_video_encoder(output) : nullptr;
  if (encoder == nullptr) {
    return {};
  }
  std::uint8_t* data = nullptr;
  std::size_t size = 0;
  if (!obs_encoder_get_extra_data(encoder, &data, &size) || data == nullptr ||
      size == 0) {
    return {};
  }
  return std::vector<std::uint8_t>(data, data + size);
}

void apply_encoder_hints(obs_output* output, PipelineConfig& config) {
  if (output == nullptr) {
    return;
  }
  const std::string codec = video_codec_of(output);
  const std::vector<std::uint8_t> extradata = video_extradata_of(output);
  for (TargetConfig& target : config.targets) {
    if (target.kind != TargetKind::Ffmpeg) {
      continue;
    }
    if (!codec.empty() && (target.video_codec.empty() || target.video_codec == "auto")) {
      target.video_codec = codec;
    }
    if (target.extradata.empty()) {
      target.extradata = extradata;
    }
  }
}

const char* output_get_name(void* /*type_data*/) {
  return obs_module_text("ReSaitrea.OutputName");
}

obs_properties_t* output_get_properties(void* /*data*/) {
  obs_properties_t* props = obs_properties_create();

  obs_properties_add_text(props, kSettingRelayUrl,
                          obs_module_text("ReSaitrea.RelayUrl"), OBS_TEXT_DEFAULT);
  obs_properties_add_text(props, kSettingRelayToken,
                          obs_module_text("ReSaitrea.RelayToken"), OBS_TEXT_PASSWORD);
  obs_properties_add_text(props, kSettingTargets,
                          obs_module_text("ReSaitrea.Targets"), OBS_TEXT_MULTILINE);
  obs_properties_add_int(props, kSettingPrimary, obs_module_text("ReSaitrea.Primary"),
                         0, 31, 1);
  obs_properties_add_text(props, "hint", obs_module_text("ReSaitrea.Hint"),
                          OBS_TEXT_INFO);
  return props;
}

void output_get_defaults(obs_data* settings) {
  write_defaults(settings, SettingsValues{});
}

}  // namespace

struct OutputContext {
  obs_output* output = nullptr;
  std::shared_ptr<Pipeline> pipeline;
  PipelineConfig config;
  mutable std::mutex mutex;
  std::atomic<std::uint64_t> total_bytes{0};
};

OutputContext* output_create(obs_data* settings, obs_output* output) {
  auto* context = new OutputContext();
  context->output = output;
  context->config = from_settings(read_settings(settings));
  return context;
}

void output_destroy(OutputContext* context) {
  if (context == nullptr) {
    return;
  }
  output_stop(context);
  delete context;
}

bool output_start(OutputContext* context, std::string* error) {
  if (context == nullptr) {
    return false;
  }

  PipelineConfig config;
  {
    std::lock_guard<std::mutex> lock(context->mutex);
    obs_data* settings = context->output != nullptr
                             ? obs_output_get_settings(context->output)
                             : nullptr;
    config = from_settings(read_settings(settings));
    if (config.empty() && !context->config.empty()) {
      config = context->config;
    }
  }
  if (config.empty()) {
    std::string path;
    {
      std::lock_guard<std::mutex> lock(g_preset_mutex);
      path = g_preset_path;
    }
    if (!path.empty()) {
      load_config_file(path, config, nullptr);
    }
  }
  if (config.empty()) {
    if (error != nullptr) {
      *error = obs_module_text("ReSaitrea.ErrorNoTarget");
    }
    return false;
  }

  apply_encoder_hints(context->output, config);

  auto pipeline = std::make_shared<Pipeline>();
  std::string start_error;
  if (!pipeline->start(config, &start_error)) {
    if (error != nullptr) {
      *error = start_error;
    }
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(context->mutex);
    context->pipeline = std::move(pipeline);
    context->config = config;
  }
  Registry::instance().set_active(context->pipeline);
  return true;
}

void output_update(OutputContext* context, obs_data* settings) {
  if (context == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(context->mutex);
  context->config = from_settings(read_settings(settings));
}

void output_stop(OutputContext* context) {
  if (context == nullptr) {
    return;
  }
  std::shared_ptr<Pipeline> pipeline;
  {
    std::lock_guard<std::mutex> lock(context->mutex);
    pipeline = std::move(context->pipeline);
  }
  if (!pipeline) {
    return;
  }
  Registry::instance().clear_active(pipeline.get());
  pipeline->stop();
}

void output_packet(OutputContext* context, const encoder_packet& packet) {
  if (context == nullptr || packet.data == nullptr || packet.size == 0) {
    return;
  }
  std::shared_ptr<Pipeline> pipeline;
  {
    std::lock_guard<std::mutex> lock(context->mutex);
    pipeline = context->pipeline;
  }
  if (!pipeline) {
    return;
  }

  FrameInfo frame;
  frame.data = packet.data;
  frame.size = packet.size;
  frame.pts = packet.pts;
  frame.dts = packet.dts;
  frame.timebase_num = packet.timebase_num;
  frame.timebase_den = packet.timebase_den;
  frame.keyframe = packet.keyframe;
  frame.stream_index = static_cast<std::int32_t>(packet.track_idx);
  frame.kind = packet.type == OBS_ENCODER_AUDIO ? resaitrea::MediaKind::Audio
                                               : resaitrea::MediaKind::Video;
  context->total_bytes.fetch_add(packet.size, std::memory_order_relaxed);
  pipeline->publish(frame);
}

std::uint64_t output_total_bytes(const OutputContext* context) {
  return context != nullptr ? context->total_bytes.load(std::memory_order_relaxed) : 0;
}

int output_dropped_frames(const OutputContext* context) {
  if (context == nullptr) {
    return 0;
  }
  std::shared_ptr<Pipeline> pipeline;
  {
    std::lock_guard<std::mutex> lock(context->mutex);
    pipeline = context->pipeline;
  }
  if (!pipeline) {
    return 0;
  }
  const PipelineStats stats = pipeline->stats();
  std::uint64_t dropped = 0;
  for (const TargetStats& target : stats.targets) {
    dropped += target.dropped;
  }
  return static_cast<int>(std::min<std::uint64_t>(dropped, 1u << 30));
}

PipelineConfig output_config(const OutputContext* context) {
  std::lock_guard<std::mutex> lock(context->mutex);
  return context->config;
}

void set_preset_path(std::string path) {
  std::lock_guard<std::mutex> lock(g_preset_mutex);
  g_preset_path = std::move(path);
}

std::string preset_path() {
  std::lock_guard<std::mutex> lock(g_preset_mutex);
  return g_preset_path;
}

obs_output_info* output_info() {
  static obs_output_info info = [] {
    obs_output_info value{};
    value.id = kOutputId;
    value.flags = OBS_OUTPUT_AV | OBS_OUTPUT_ENCODED;
    value.get_name = output_get_name;
    value.create = [](obs_data* settings, obs_output* output) -> void* {
      return output_create(settings, output);
    };
    value.destroy = [](void* data) { output_destroy(static_cast<OutputContext*>(data)); };
    value.start = [](void* data) -> bool {
      auto* context = static_cast<OutputContext*>(data);
      std::string error;
      if (!output_start(context, &error)) {
        if (context != nullptr && context->output != nullptr) {
          obs_output_set_last_error(context->output, error.c_str());
        }
        blog(LOG_ERROR, "[resaitrea] start failed: %s", error.c_str());
        return false;
      }
      if (context->output != nullptr &&
          !obs_output_can_begin_data_capture(context->output, 0)) {
        output_stop(context);
        obs_output_set_last_error(context->output,
                                  obs_module_text("ReSaitrea.ErrorDataCapture"));
        return false;
      }
      if (context->output != nullptr &&
          !obs_output_initialize_encoders(context->output, 0)) {
        output_stop(context);
        obs_output_set_last_error(context->output,
                                  obs_module_text("ReSaitrea.ErrorDataCapture"));
        return false;
      }
      if (context->output != nullptr &&
          !obs_output_begin_data_capture(context->output, 0)) {
        output_stop(context);
        obs_output_set_last_error(context->output,
                                  obs_module_text("ReSaitrea.ErrorDataCapture"));
        return false;
      }
      return true;
    };
    value.stop = [](void* data, std::uint64_t /*ts*/) {
      auto* context = static_cast<OutputContext*>(data);
      if (context == nullptr) {
        return;
      }
      if (context->output != nullptr) {
        obs_output_end_data_capture(context->output);
      }
      output_stop(context);
    };
    value.encoded_packet = [](void* data, encoder_packet* packet) {
      if (packet == nullptr) {
        return;
      }
      output_packet(static_cast<OutputContext*>(data), *packet);
    };
    value.update = [](void* data, obs_data* settings) {
      output_update(static_cast<OutputContext*>(data), settings);
    };
    value.get_defaults = output_get_defaults;
    value.get_properties = output_get_properties;
    value.get_total_bytes = [](void* data) {
      return output_total_bytes(static_cast<OutputContext*>(data));
    };
    value.get_dropped_frames = [](void* data) {
      return output_dropped_frames(static_cast<OutputContext*>(data));
    };
    value.encoded_video_codecs = "h264;hevc;av1";
    value.encoded_audio_codecs = "aac;opus";
    return value;
  }();
  return &info;
}

}  // namespace rs
