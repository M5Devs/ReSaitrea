// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "rs_dock.hpp"

#include <algorithm>
#include <utility>

#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

#include "rs_registry.hpp"

namespace rs {

namespace {

enum Column {
  kColumnUrl = 0,
  kColumnRole,
  kColumnSent,
  kColumnDropped,
  kColumnQueue,
  kColumnCount,
};

constexpr int kRefreshIntervalMs = 500;

QString number(std::uint64_t value) {
  return QString::number(static_cast<qulonglong>(value));
}

}  // namespace

Dock::Dock(QWidget* parent) : QWidget(parent) {
  build_ui();
  timer_ = new QTimer(this);
  timer_->setInterval(kRefreshIntervalMs);
  connect(timer_, &QTimer::timeout, this, &Dock::refresh);
  timer_->start();
}

Dock::~Dock() = default;

void Dock::build_ui() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(8, 8, 8, 8);
  root->setSpacing(8);

  auto* relay_box = new QGroupBox(tr("Relay (encode once)"), this);
  auto* relay_layout = new QVBoxLayout(relay_box);
  relay_enabled_ = new QCheckBox(tr("Stream through resaitrea-relay"), relay_box);
  relay_layout->addWidget(relay_enabled_);

  auto* relay_form = new QFormLayout();
  relay_form->setContentsMargins(0, 0, 0, 0);
  relay_url_ = new QLineEdit(relay_box);
  relay_url_->setPlaceholderText(QStringLiteral("wss://relay.example.com/stream"));
  relay_url_->setToolTip(tr("ws:// or wss:// tunnel, or srt://host:port?mode=caller"));
  relay_token_ = new QLineEdit(relay_box);
  relay_token_->setPlaceholderText(tr("shared secret (optional)"));
  relay_token_->setEchoMode(QLineEdit::Password);
  relay_form->addRow(tr("URL"), relay_url_);
  relay_form->addRow(tr("Token"), relay_token_);
  relay_layout->addLayout(relay_form);

  relay_stats_ = new QLabel(tr("relay idle"), relay_box);
  relay_stats_->setObjectName(QStringLiteral("relayStats"));
  relay_layout->addWidget(relay_stats_);
  root->addWidget(relay_box);

  connect(relay_enabled_, &QCheckBox::toggled, this, [this](bool on) {
    relay_url_->setEnabled(on);
    relay_token_->setEnabled(on);
    if (!on) {
      relay_stats_->setText(tr("relay off"));
    }
  });
  relay_url_->setEnabled(false);
  relay_token_->setEnabled(false);

  auto* targets_box = new QGroupBox(tr("Local targets (fan-out)"), this);
  auto* targets_layout = new QVBoxLayout(targets_box);
  targets_ = new QTableWidget(0, kColumnCount, targets_box);
  targets_->setHorizontalHeaderLabels(
      {tr("URL (rtmp://, rtmps://, file)"), tr("Role"), tr("Sent"), tr("Dropped"),
       tr("Queue")});
  targets_->horizontalHeader()->setSectionResizeMode(kColumnUrl, QHeaderView::Stretch);
  targets_->verticalHeader()->setVisible(false);
  targets_->setSelectionBehavior(QAbstractItemView::SelectRows);
  targets_->setEditTriggers(QAbstractItemView::DoubleClicked |
                            QAbstractItemView::EditKeyPressed);
  targets_layout->addWidget(targets_);

  auto* row = new QHBoxLayout();
  auto* add_button = new QPushButton(tr("Add target"), targets_box);
  remove_button_ = new QPushButton(tr("Remove"), targets_box);
  row->addWidget(add_button);
  row->addWidget(remove_button_);
  row->addStretch(1);
  targets_layout->addLayout(row);

  connect(add_button, &QPushButton::clicked, this, [this] { add_target_row(); });
  connect(remove_button_, &QPushButton::clicked, this, &Dock::remove_selected_target);

  root->addWidget(targets_box, 1);

  auto* buttons = new QHBoxLayout();
  auto* apply_button = new QPushButton(tr("Save"), this);
  start_button_ = new QPushButton(tr("Start streaming"), this);
  stop_button_ = new QPushButton(tr("Stop"), this);
  buttons->addWidget(apply_button);
  buttons->addStretch(1);
  buttons->addWidget(start_button_);
  buttons->addWidget(stop_button_);
  root->addLayout(buttons);

  connect(apply_button, &QPushButton::clicked, this, &Dock::apply_config);
  connect(start_button_, &QPushButton::clicked, this, &Dock::start_output);
  connect(stop_button_, &QPushButton::clicked, this, &Dock::stop_output);

  status_ = new QLabel(tr("Idle"), this);
  status_->setObjectName(QStringLiteral("status"));
  status_->setWordWrap(true);
  root->addWidget(status_);

  stop_button_->setEnabled(false);
}

void Dock::set_actions(Actions actions) { actions_ = std::move(actions); }

void Dock::set_config(const PipelineConfig& config) {
  updating_ = true;
  targets_->setRowCount(0);

  bool relay_taken = false;
  std::vector<std::string> local;
  for (const TargetConfig& target : config.targets) {
    const bool is_relay = target.kind == TargetKind::WebSocket ||
                          target.kind == TargetKind::Srt;
    if (is_relay && !relay_taken) {
      relay_enabled_->setChecked(true);
      relay_url_->setText(QString::fromStdString(target.url));
      relay_token_->setText(QString::fromStdString(target.token));
      relay_taken = true;
    } else {
      local.push_back(target.url);
    }
  }
  if (!relay_taken) {
    relay_enabled_->setChecked(false);
    relay_url_->clear();
    relay_token_->clear();
  }
  for (const std::string& url : local) {
    add_target_row(QString::fromStdString(url));
  }
  // Without a relay the first local target is the primary sink.
  if (!relay_taken && targets_->rowCount() > 0) {
    if (auto* role = targets_->item(0, kColumnRole)) {
      role->setText(tr("Primary"));
    }
  }
  updating_ = false;
}

PipelineConfig Dock::current_config() const {
  PipelineConfig config;

  if (relay_enabled()) {
    TargetConfig relay;
    relay.url = relay_url().toStdString();
    relay.kind = kind_for_url(relay.url);
    relay.token = relay_token_->text().toStdString();
    config.targets.push_back(std::move(relay));
  }

  for (int row = 0; row < targets_->rowCount(); ++row) {
    const QString url = target_cell(row, kColumnUrl).trimmed();
    if (url.isEmpty()) {
      continue;
    }
    TargetConfig target;
    target.url = url.toStdString();
    target.kind = kind_for_url(target.url);
    config.targets.push_back(std::move(target));
  }

  config.primary_index = 0;
  return config;
}

bool Dock::relay_enabled() const {
  return relay_enabled_->isChecked() && !relay_url_->text().trimmed().isEmpty();
}

QString Dock::relay_url() const { return relay_url_->text().trimmed(); }

void Dock::apply_stats(const PipelineStats& stats) {
  updating_ = true;

  QString relay_text = tr("relay off");
  const bool relay_present = relay_enabled();
  std::size_t local_index = relay_present ? 1 : 0;

  for (int row = 0; row < targets_->rowCount(); ++row) {
    if (auto* item = targets_->item(row, kColumnRole)) {
      item->setText(row == 0 && !relay_present ? tr("Primary") : tr("Secondary"));
    }
  }

  if (!stats.running) {
    for (int row = 0; row < targets_->rowCount(); ++row) {
      targets_->item(row, kColumnSent)->setText(QStringLiteral("-"));
      targets_->item(row, kColumnDropped)->setText(QStringLiteral("-"));
      targets_->item(row, kColumnQueue)->setText(QStringLiteral("-"));
    }
    if (relay_present) {
      relay_text = tr("relay idle");
    }
    set_status(tr("Idle"));
    relay_stats_->setText(relay_text);
    stop_button_->setEnabled(false);
    start_button_->setEnabled(true);
    updating_ = false;
    return;
  }

  if (relay_present && !stats.targets.empty()) {
    const TargetStats& relay = stats.targets.front();
    relay_text = tr("%1 · sent %2 · dropped %3 · queue %4")
                     .arg(QString::fromStdString(relay.url), number(relay.sent),
                          number(relay.dropped), number(relay.queue_depth));
    if (relay.congested) {
      relay_text += tr(" · shedding");
    }
  }

  for (int row = 0; row < targets_->rowCount(); ++row) {
    const std::size_t index = local_index + static_cast<std::size_t>(row);
    if (index >= stats.targets.size()) {
      targets_->item(row, kColumnSent)->setText(QStringLiteral("-"));
      targets_->item(row, kColumnDropped)->setText(QStringLiteral("-"));
      targets_->item(row, kColumnQueue)->setText(QStringLiteral("-"));
      continue;
    }
    const TargetStats& target = stats.targets[index];
    targets_->item(row, kColumnSent)->setText(number(target.sent));
    targets_->item(row, kColumnDropped)->setText(number(target.dropped));
    targets_->item(row, kColumnQueue)->setText(number(target.queue_depth));
    if (auto* role = targets_->item(row, kColumnRole)) {
      role->setText(target.primary ? tr("Primary") : tr("Secondary"));
    }
  }

  set_status(tr("Live · %1 packets · %2 forwarded · %3 dropped")
                 .arg(number(stats.published), number(stats.forwarded),
                      number(stats.dropped)));
  relay_stats_->setText(relay_text);
  stop_button_->setEnabled(true);
  start_button_->setEnabled(false);
  updating_ = false;
}

void Dock::refresh() {
  if (updating_) {
    return;
  }
  apply_stats(Registry::instance().active_stats());
}

void Dock::add_target_row(const QString& url) {
  const int row = targets_->rowCount();
  targets_->insertRow(row);
  targets_->setItem(row, kColumnUrl, new QTableWidgetItem(url));
  for (int column = kColumnRole; column < kColumnCount; ++column) {
    auto* item = new QTableWidgetItem(column == kColumnRole ? tr("Secondary")
                                                            : QStringLiteral("-"));
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    targets_->setItem(row, column, item);
  }
}

void Dock::remove_selected_target() {
  const auto rows = targets_->selectionModel()
                        ? targets_->selectionModel()->selectedRows()
                        : QModelIndexList();
  if (rows.isEmpty()) {
    return;
  }
  std::vector<int> indices;
  indices.reserve(static_cast<std::size_t>(rows.size()));
  for (const QModelIndex& index : rows) {
    indices.push_back(index.row());
  }
  std::sort(indices.begin(), indices.end(), std::greater<int>());
  for (int row : indices) {
    targets_->removeRow(row);
  }
}

void Dock::apply_config() {
  if (actions_.save) {
    actions_.save(current_config());
  }
  set_status(tr("Saved. Restart streaming to apply."));
}

void Dock::start_output() {
  if (!actions_.start) {
    set_status(tr("Start is unavailable: OBS frontend API not loaded."), true);
    return;
  }
  std::string error;
  if (actions_.start(&error)) {
    set_status(tr("Starting…"));
  } else {
    set_status(QString::fromStdString(error.empty() ? "failed to start" : error), true);
  }
}

void Dock::stop_output() {
  if (actions_.stop) {
    actions_.stop();
  }
  set_status(tr("Stopping…"));
}

void Dock::set_status(const QString& text, bool error) {
  status_->setText(text);
  status_->setStyleSheet(error ? QStringLiteral("color:#d9534f;")
                               : QString());
}

int Dock::target_row_count() const { return targets_->rowCount(); }

QString Dock::target_cell(int row, int column) const {
  const auto* item = targets_->item(row, column);
  return item != nullptr ? item->text() : QString();
}

QString Dock::relay_stats_text() const { return relay_stats_->text(); }

QString Dock::status_text() const { return status_->text(); }

}  // namespace rs
