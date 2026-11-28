// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_OBS_RS_DOCK_HPP
#define RESAITREA_OBS_RS_DOCK_HPP

#include <functional>
#include <string>

#include <QString>
#include <QWidget>

#include "rs_config.hpp"
#include "rs_pipeline.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTimer;

namespace rs {

// The ReSaitrea dock: relay endpoint on top, local RTMP targets below, live
// counters from PacketHub at the bottom.
//
// The widget owns no pipeline: it edits a PipelineConfig, hands it to the host
// through `Actions`, and renders whatever `apply_stats()` is given, which keeps
// it fully testable with the Qt offscreen platform.
class Dock : public QWidget {
  Q_OBJECT

 public:
  struct Actions {
    std::function<void(const PipelineConfig&)> save;
    std::function<bool(std::string*)> start;
    std::function<void()> stop;
    std::function<bool()> is_active;
  };

  explicit Dock(QWidget* parent = nullptr);
  ~Dock() override;

  void set_actions(Actions actions);
  void set_config(const PipelineConfig& config);
  [[nodiscard]] PipelineConfig current_config() const;

  // Renders a snapshot. Rows are matched to targets by URL, then by index.
  void apply_stats(const PipelineStats& stats);
  // Pulls a snapshot from the active pipeline and renders it.
  void refresh();

  // Test/inspection hooks.
  [[nodiscard]] int target_row_count() const;
  [[nodiscard]] QString target_cell(int row, int column) const;
  [[nodiscard]] QString relay_stats_text() const;
  [[nodiscard]] QString status_text() const;

 public slots:
  void add_target_row(const QString& url = QString());
  void remove_selected_target();
  void apply_config();
  void start_output();
  void stop_output();

 private:
  void build_ui();
  void set_status(const QString& text, bool error = false);
  [[nodiscard]] bool relay_enabled() const;
  [[nodiscard]] QString relay_url() const;

  Actions actions_;
  bool updating_ = false;

  QCheckBox* relay_enabled_ = nullptr;
  QLineEdit* relay_url_ = nullptr;
  QLineEdit* relay_token_ = nullptr;
  QLabel* relay_stats_ = nullptr;
  QTableWidget* targets_ = nullptr;
  QPushButton* remove_button_ = nullptr;
  QPushButton* start_button_ = nullptr;
  QPushButton* stop_button_ = nullptr;
  QLabel* status_ = nullptr;
  QTimer* timer_ = nullptr;
};

}  // namespace rs

#endif  // RESAITREA_OBS_RS_DOCK_HPP
