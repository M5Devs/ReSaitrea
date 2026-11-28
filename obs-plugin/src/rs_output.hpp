// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_OUTPUT_HPP
#define RESAITREA_OBS_RS_OUTPUT_HPP

#include <cstdint>
#include <memory>

#include "rs_config.hpp"
#include "rs_pipeline.hpp"

struct obs_data;
struct obs_output;
struct obs_output_info;
struct encoder_packet;

namespace rs {

// OBS output type id, also the name shown in Settings -> Output.
inline constexpr const char* kOutputId = "resaitrea_fanout";

// Settings keys shared with the dock.
inline constexpr const char* kSettingRelayUrl = "relay_url";
inline constexpr const char* kSettingRelayToken = "relay_token";
inline constexpr const char* kSettingTargets = "targets";
inline constexpr const char* kSettingPrimary = "primary";

// Per-output-instance state. Opaque outside the OBS glue.
struct OutputContext;

// Host-agnostic entry points. The obs_output_info callbacks below are thin
// wrappers, which lets the test harness drive the real glue (real obs_data,
// real encoder_packet, real muxer) without OBS's video pipeline.
OutputContext* output_create(obs_data* settings, obs_output* output);
void output_destroy(OutputContext* context);
bool output_start(OutputContext* context, std::string* error);
void output_update(OutputContext* context, obs_data* settings);
void output_stop(OutputContext* context);
void output_packet(OutputContext* context, const encoder_packet& packet);
[[nodiscard]] std::uint64_t output_total_bytes(const OutputContext* context);
[[nodiscard]] int output_dropped_frames(const OutputContext* context);
[[nodiscard]] PipelineConfig output_config(const OutputContext* context);

// Preset file the dock edits. When an output instance has no targets in its
// own settings, it falls back to this file, so a dock-only workflow works even
// before the output type is configured in Settings -> Output.
void set_preset_path(std::string path);
[[nodiscard]] std::string preset_path();

// The vtable registered with libobs.
obs_output_info* output_info();

}  // namespace rs

#endif  // RESAITREA_OBS_RS_OUTPUT_HPP
