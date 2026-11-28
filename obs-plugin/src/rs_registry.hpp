// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_REGISTRY_HPP
#define RESAITREA_OBS_RS_REGISTRY_HPP

#include <memory>
#include <mutex>

#include "rs_pipeline.hpp"

namespace rs {

// Where the running output publishes its pipeline so the dock can read live
// statistics without touching OBS internals or the encoder thread.
class Registry {
 public:
  static Registry& instance();

  Registry(const Registry&) = delete;
  Registry& operator=(const Registry&) = delete;

  void set_active(std::shared_ptr<Pipeline> pipeline);
  // Clears only if `expected` is the active pipeline (nullptr = unconditional).
  void clear_active(const Pipeline* expected = nullptr);
  [[nodiscard]] std::shared_ptr<Pipeline> active() const;

  // Stats of the active pipeline, or a default (running = false) snapshot.
  [[nodiscard]] PipelineStats active_stats() const;

 private:
  Registry() = default;

  mutable std::mutex mutex_;
  std::shared_ptr<Pipeline> active_;
};

}  // namespace rs

#endif  // RESAITREA_OBS_RS_REGISTRY_HPP
