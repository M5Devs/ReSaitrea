// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_registry.hpp"

#include <utility>

namespace rs {

Registry& Registry::instance() {
  static Registry registry;
  return registry;
}

void Registry::set_active(std::shared_ptr<Pipeline> pipeline) {
  std::lock_guard<std::mutex> lock(mutex_);
  active_ = std::move(pipeline);
}

void Registry::clear_active(const Pipeline* expected) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (expected != nullptr && active_.get() != expected) {
    return;
  }
  active_.reset();
}

std::shared_ptr<Pipeline> Registry::active() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return active_;
}

PipelineStats Registry::active_stats() const {
  const auto pipeline = active();
  if (!pipeline) {
    return {};
  }
  return pipeline->stats();
}

}  // namespace rs
