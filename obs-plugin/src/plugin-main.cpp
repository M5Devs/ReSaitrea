// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <memory>
#include <string>

#include <QWidget>

#include "rs_config.hpp"
#include "rs_dock.hpp"
#include "rs_output.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("resaitrea-obs", "en-US")

namespace {

constexpr const char* kDockId = "resaitrea_dock";

rs::Dock* g_dock = nullptr;

std::string preset_file() {
  // obs_module_config_path dereferences the module pointer, which only exists
  // when libobs owns the module (it does in OBS, not in a bare dlopen probe).
  if (obs_current_module() == nullptr) {
    return {};
  }
  char* path = obs_module_config_path("preset.json");
  if (path == nullptr) {
    return {};
  }
  std::string out(path);
  bfree(path);
  return out;
}

// The dock drives the regular OBS streaming output; it only makes sense when
// the user picked this plugin as the streaming output type.
bool streaming_output_is_ours(obs_output_t** owned = nullptr) {
  obs_output_t* output = obs_frontend_get_streaming_output();
  if (output == nullptr) {
    return false;
  }
  const char* id = obs_output_get_id(output);
  const bool ours = id != nullptr && std::string(id) == rs::kOutputId;
  if (ours && owned != nullptr) {
    *owned = output;
    return true;
  }
  obs_output_release(output);
  return false;
}

void push_settings_to_live_output(const rs::PipelineConfig& config) {
  obs_output_t* output = nullptr;
  if (!streaming_output_is_ours(&output)) {
    return;
  }
  obs_data_t* settings = obs_output_get_settings(output);
  if (settings != nullptr) {
    const rs::SettingsValues values = rs::to_settings(config);
    obs_data_set_string(settings, rs::kSettingRelayUrl, values.relay_url.c_str());
    obs_data_set_string(settings, rs::kSettingRelayToken, values.relay_token.c_str());
    obs_data_set_string(settings, rs::kSettingTargets, values.targets.c_str());
    obs_data_set_int(settings, rs::kSettingPrimary, values.primary);
    obs_output_update(output, settings);
    obs_data_release(settings);
  }
  obs_output_release(output);
}

rs::Dock::Actions make_actions() {
  rs::Dock::Actions actions;

  actions.save = [](const rs::PipelineConfig& config) {
    std::string error;
    const std::string path = rs::preset_path();
    if (!path.empty() && !rs::save_config_file(path, config, &error)) {
      blog(LOG_WARNING, "[resaitrea] cannot save preset: %s", error.c_str());
    }
    push_settings_to_live_output(config);
  };

  actions.start = [](std::string* error) {
    if (!streaming_output_is_ours()) {
      if (error != nullptr) {
        *error = obs_module_text("ReSaitrea.ErrorNotStreamingOutput");
      }
      return false;
    }
    obs_frontend_streaming_start();
    return true;
  };

  actions.stop = [] { obs_frontend_streaming_stop(); };

  actions.is_active = [] { return streaming_output_is_ours(); };
  return actions;
}

void load_preset_into_dock() {
  if (g_dock == nullptr) {
    return;
  }
  const std::string path = rs::preset_path();
  if (path.empty()) {
    return;
  }
  rs::PipelineConfig config;
  std::string error;
  if (rs::load_config_file(path, config, &error)) {
    g_dock->set_config(config);
  } else {
    blog(LOG_INFO, "[resaitrea] no preset yet (%s)", error.c_str());
  }
}

}  // namespace

bool obs_module_load(void) {
  obs_register_output(rs::output_info());
  rs::set_preset_path(preset_file());
  blog(LOG_INFO, "[resaitrea] output '%s' registered", rs::kOutputId);
  return true;
}

// Docks need the main window, which only exists after the frontend finished
// loading modules. Without a frontend (obs --headless, CI) the plugin still
// registers its output type and skips the dock.
void obs_module_post_load(void) {
  if (obs_frontend_get_main_window() == nullptr) {
    blog(LOG_INFO, "[resaitrea] no OBS frontend, dock skipped");
    return;
  }

  auto* dock = new rs::Dock();
  dock->set_actions(make_actions());
  if (obs_frontend_add_dock_by_id(kDockId, obs_module_text("ReSaitrea.DockTitle"),
                                  dock)) {
    g_dock = dock;
    load_preset_into_dock();
  } else {
    delete dock;
    blog(LOG_WARNING, "[resaitrea] OBS refused the dock, UI unavailable");
  }
}

void obs_module_unload(void) {
  if (g_dock != nullptr) {
    obs_frontend_remove_dock(kDockId);
    g_dock = nullptr;
  }
  blog(LOG_INFO, "[resaitrea] module unloaded");
}
