// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_widget.h"
#include "console/diagnostic_request.h"
#include "console/diagnostic_report.h"
#include "common/diagnostic_policy.h"
#include <QCheckBox>
#include <QDateTime>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QSpinBox>
#include <QSplitter>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace console {
namespace {
constexpr qint64 kGroupBudget = 32 * 1024 * 1024;
constexpr int kHostBudget = 4 * 1024 * 1024;
QString timestamp(qint64 value) {
    return value > 0 ? QDateTime::fromSecsSinceEpoch(value).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QString();
}
}
DiagnosticWidget::DiagnosticWidget(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    auto* controls = new QHBoxLayout;
    selected_button_ = new QPushButton(tr("Check selected"), this);
    group_button_ = new QPushButton(tr("Check this list"), this);
    stop_button_ = new QPushButton(tr("Stop"), this); stop_button_->setEnabled(false);
    controls->addWidget(selected_button_); controls->addWidget(group_button_); controls->addWidget(stop_button_);
    controls->addWidget(new QLabel(tr("History, days:"), this));
    days_ = new QSpinBox(this); days_->setRange(1, 35); days_->setValue(7); controls->addWidget(days_);
    history_ = new QCheckBox(tr("Read older event pages"), this); controls->addWidget(history_); controls->addStretch();
    layout->addLayout(controls);
    auto* options = new QHBoxLayout;
    automatic_ = new QCheckBox(tr("Automatic checks"), this); options->addWidget(automatic_);
    interval_ = new QSpinBox(this); interval_->setRange(5, 1440); interval_->setValue(15);
    interval_->setSuffix(tr(" min")); options->addWidget(interval_);
    auto* json = new QPushButton(tr("Export JSON"), this);
    auto* html = new QPushButton(tr("Export HTML"), this);
    options->addStretch(); options->addWidget(json); options->addWidget(html); layout->addLayout(options);
    status_ = new QLabel(tr("Read-only. Uses Host credentials from the address book and a separate diagnostic permission. Reports may include user names and paths."), this);
    status_->setWordWrap(true); layout->addWidget(status_);
    auto* split = new QSplitter(Qt::Vertical, this); layout->addWidget(split);
    computers_ = new QTreeWidget(split);
    computers_->setHeaderLabels({tr("Computer"), tr("Address / ID"), tr("Result"), tr("Last attempt")});
    computers_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    computers_->setRootIsDecorated(false); computers_->setUniformRowHeights(true);
    computers_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    auto* lower = new QWidget(split); auto* lower_layout = new QVBoxLayout(lower);
    search_ = new QLineEdit(lower); search_->setPlaceholderText(tr("Filter events: provider, ID or message")); lower_layout->addWidget(search_);
    events_ = new QTreeWidget(lower); events_->setHeaderLabels({tr("Time"), tr("Source"), tr("Provider"), tr("ID"), tr("Level"), tr("Message")});
    events_->setRootIsDecorated(false); events_->setUniformRowHeights(true); lower_layout->addWidget(events_);
    details_ = new QPlainTextEdit(lower); details_->setReadOnly(true); lower_layout->addWidget(details_);
    connect(group_button_, &QPushButton::clicked, this, [this]() { collect(false); });
    connect(selected_button_, &QPushButton::clicked, this, [this]() { collect(true); });
    connect(stop_button_, &QPushButton::clicked, this, &DiagnosticWidget::stop);
    connect(json, &QPushButton::clicked, this, [this]() { exportReport(false); });
    connect(html, &QPushButton::clicked, this, [this]() { exportReport(true); });
    connect(computers_, &QTreeWidget::currentItemChanged, this, [this]() { showDetails(); });
    connect(search_, &QLineEdit::textChanged, this, [this]() { showDetails(); });
    connect(events_, &QTreeWidget::currentItemChanged, this, [this]() {
        auto* row = events_->currentItem(); if (!row) return;
        const auto event = row->data(0, Qt::UserRole).toJsonObject();
        QString text = diagnosticAdvice(event.value(QStringLiteral("provider")).toString(), event.value(QStringLiteral("event_id")).toInt());
        text += QStringLiteral("\n\n") + event.value(QStringLiteral("message")).toString();
        text += QStringLiteral("\n\nXML:\n") + event.value(QStringLiteral("xml")).toString();
        if (event.value(QStringLiteral("truncated")).toBool()) text += QStringLiteral("\n") + tr("Event text was truncated by the collection limit.");
        details_->setPlainText(text);
    });
    refresh_.setSingleShot(false);
    connect(&refresh_, &QTimer::timeout, this, [this]() {
        if (!collecting_) { const bool previous = history_->isChecked(); history_->setChecked(false); collect(false); history_->setChecked(previous); }
    });
    const auto update_timer = [this]() {
        refresh_.stop(); if (automatic_->isChecked()) refresh_.start(interval_->value() * 60000);
    };
    connect(automatic_, &QCheckBox::toggled, this, update_timer);
    connect(interval_, QOverload<int>::of(&QSpinBox::valueChanged), this, update_timer);
}
DiagnosticWidget::~DiagnosticWidget() { stop(); }
void DiagnosticWidget::setTargets(QVector<InventoryTarget> targets) {
    stop(); automatic_->setChecked(false); targets_ = std::move(targets); rebuild();
}
void DiagnosticWidget::selectEndpoint(const QString& key) {
    for (int i = 0; i < computers_->topLevelItemCount(); ++i) {
        auto* row = computers_->topLevelItem(i);
        if (row->data(0, Qt::UserRole).toString() == key) { computers_->setCurrentItem(row); computers_->scrollToItem(row); break; }
    }
}
void DiagnosticWidget::collect(bool selected_only) {
    if (collecting_) return;
    QSet<QString> selected, queued;
    for (auto* row : computers_->selectedItems()) selected.insert(row->data(0, Qt::UserRole).toString());
    for (const auto& target : targets_) {
        if (queued.contains(target.key) || (selected_only && !selected.contains(target.key))) continue;
        queued.insert(target.key); pending_.enqueue(target);
    }
    if (pending_.isEmpty()) return;
    collecting_ = true; received_bytes_ = 0;
    history_mode_ = history_->isChecked(); days_value_ = days_->value();
    group_button_->setEnabled(false); selected_button_->setEnabled(false); stop_button_->setEnabled(true);
    pump();
}
void DiagnosticWidget::stop() {
    collecting_ = false;
    const int not_finished = pending_.size() + running_.size();
    pending_.clear();
    for (const auto& work : running_) if (work->request) delete work->request.data();
    running_.clear();
    if (group_button_) { group_button_->setEnabled(true); selected_button_->setEnabled(true); stop_button_->setEnabled(false); }
    if (not_finished) status_->setText(tr("Stopped. %1 computers were not completed; previous observations remain dated as before.").arg(not_finished));
}
void DiagnosticWidget::pump() {
    if (!collecting_) return;
    while (running_.size() < 2 && !pending_.isEmpty() && received_bytes_ < kGroupBudget) {
        auto work = std::make_shared<Work>(); work->target = pending_.dequeue(); work->history = history_mode_;
        proto::system_info::DiagnosticsRequest request; request.set_channel(0); request.set_days(days_value_); request.set_limit(50);
        work->requests.enqueue(request); running_.append(work);
        requestNext(work);
    }
    if (received_bytes_ >= kGroupBudget && !pending_.isEmpty()) {
        status_->setText(tr("The 32 MiB collection budget was reached. %1 computers remain unqueried; narrow the list or period.").arg(pending_.size()));
        pending_.clear();
    } else status_->setText(tr("Running: %1; waiting: %2. Read-only requests, at most two computers at once.").arg(running_.size()).arg(pending_.size()));
    if (running_.isEmpty() && pending_.isEmpty()) {
        collecting_ = false; group_button_->setEnabled(true); selected_button_->setEnabled(true); stop_button_->setEnabled(false);
    }
}
void DiagnosticWidget::requestNext(const std::shared_ptr<Work>& work) {
    if (!collecting_ || !running_.contains(work)) return;
    if (work->target.config.username.empty() || work->target.config.password.empty()) {
        work->failures.append(tr("Host credentials are missing in the address book")); finish(work); return;
    }
    if (work->requests.isEmpty()) { finish(work); return; }
    const auto request = work->requests.dequeue();
    work->request = new DiagnosticRequest(work->target.config, request,
        [this, work, request](const proto::system_info::DiagnosticsReport& report, const QString& error) {
        if (!collecting_ || !running_.contains(work)) return;
        work->request = nullptr;
        using R = proto::system_info::DiagnosticsReport;
        if (!error.isEmpty()) { work->failures.append(error); finish(work); return; }
        if (report.status() == R::BUSY && work->busy_retries++ < 2) {
            work->requests.prepend(request);
            QTimer::singleShot(1500, this, [this, work]() { requestNext(work); }); return;
        }
        work->busy_retries = 0;
        const auto page = diagnosticPage(report);
        const int bytes = QJsonDocument(page).toJson(QJsonDocument::Compact).size();
        received_bytes_ += bytes;
        if (work->bytes + bytes > kHostBudget || received_bytes_ > kGroupBudget) {
            work->failures.append(tr("Collection size limit reached; history is incomplete")); finish(work); return;
        }
        work->bytes += bytes; work->pages.append(page);
        if (report.status() != R::SUCCESS) {
            work->failures.append(diagnosticChannel(request.channel()) + QStringLiteral(": ") + diagnosticStatus(report.status()));
            if (report.status() == R::ACCESS_DENIED || report.status() == R::DISABLED || !request.channel()) { finish(work); return; }
        }
        if (request.channel() == 0 && report.status() == R::SUCCESS) {
            for (uint32_t channel : report.event_channels()) {
                if (channel < 1 || channel > 4 || !(report.enabled_modules() & common::diagnostics::channelModule(channel))) continue;
                auto next = request; next.set_channel(channel); work->requests.enqueue(next);
            }
        } else if (report.more() && work->history && report.status() == R::SUCCESS) {
            if (++work->page_count < 20 && report.next_before_record() &&
                (!request.before_record() || report.next_before_record() < request.before_record())) {
                auto next = request; next.set_before_record(report.next_before_record()); work->requests.prepend(next);
            } else work->failures.append(tr("Page limit or invalid cursor: history is incomplete"));
        }
        // A short gap avoids continuously occupying the Host collector and the connection.
        QTimer::singleShot(1100, this, [this, work]() { requestNext(work); });
    }, this);
    work->request->begin();
}
void DiagnosticWidget::finish(const std::shared_ptr<Work>& work) {
    QJsonObject result;
    result.insert(QStringLiteral("name"), work->target.name); result.insert(QStringLiteral("group"), work->target.group);
    result.insert(QStringLiteral("address"), work->target.address);
    result.insert(QStringLiteral("attempted_at_utc"), QString::number(QDateTime::currentSecsSinceEpoch()));
    result.insert(QStringLiteral("result"), work->failures.isEmpty() ? tr("Received; review source coverage and dates") : work->failures.join(QStringLiteral("; ")));
    bool permission_denied = false;
    for (const auto& page : work->pages) {
        if (page.toObject().value(QStringLiteral("status")).toInt() ==
            proto::system_info::DiagnosticsReport::ACCESS_DENIED) permission_denied = true;
    }
    result.insert(QStringLiteral("permission_denied"), permission_denied);
    result.insert(QStringLiteral("pages"), work->pages);
    result = diagnosticMergeAttempt(results_.value(work->target.key), result);
    if (result.value(QStringLiteral("showing_previous_observations")).toBool()) {
        const QString message = result.value(QStringLiteral("result")).toString() +
            QStringLiteral("; ") + tr("Showing previous observations");
        result.insert(QStringLiteral("result"), message);
    }
    const int new_size = QJsonDocument(result).toJson(QJsonDocument::Compact).size();
    cache_bytes_ -= result_sizes_.take(work->target.key);
    results_.remove(work->target.key);
    while (cache_bytes_ + new_size > kGroupBudget && !results_.isEmpty()) {
        auto oldest = results_.cbegin();
        for (auto i = results_.cbegin(); i != results_.cend(); ++i)
            if (i.value().value(QStringLiteral("attempted_at_utc")).toString().toLongLong() <
                oldest.value().value(QStringLiteral("attempted_at_utc")).toString().toLongLong()) oldest = i;
        const QString key = oldest.key(); cache_bytes_ -= result_sizes_.take(key); results_.remove(key);
        emit resultChanged(key);
    }
    results_.insert(work->target.key, result);
    result_sizes_.insert(work->target.key, new_size); cache_bytes_ += new_size;
    running_.removeAll(work);
    rebuild(); emit resultChanged(work->target.key);
    // Avoid recursion when many records have missing credentials.
    QTimer::singleShot(0, this, [this]() { pump(); });
}
void DiagnosticWidget::rebuild() {
    const QString current = computers_->currentItem() ? computers_->currentItem()->data(0, Qt::UserRole).toString() : QString();
    computers_->setUpdatesEnabled(false);
    computers_->clear();
    for (const auto& target : targets_) {
        const auto result = results_.value(target.key);
        auto* row = new QTreeWidgetItem(computers_, {target.name, target.address,
            result.value(QStringLiteral("result")).toString(tr("Not checked")), timestamp(result.value(QStringLiteral("attempted_at_utc")).toString().toLongLong())});
        row->setData(0, Qt::UserRole, target.key);
        if (diagnosticSeverity(result) >= 2) row->setIcon(0, style()->standardIcon(QStyle::SP_MessageBoxWarning));
    }
    if (!current.isEmpty()) selectEndpoint(current);
    computers_->setUpdatesEnabled(true);
}
void DiagnosticWidget::showDetails() {
    events_->clear(); details_->clear();
    auto* selected = computers_->currentItem(); if (!selected) return;
    const auto result = results_.value(selected->data(0, Qt::UserRole).toString());
    details_->setPlainText(diagnosticDetails(result));
    const QString filter = search_->text();
    QSet<QString> seen;
    for (const auto& p : result.value(QStringLiteral("pages")).toArray()) {
        const auto page = p.toObject();
        for (const auto& e : page.value(QStringLiteral("events")).toArray()) {
            const auto event = e.toObject();
            const QString provider = event.value(QStringLiteral("provider")).toString();
            const QString id = QString::number(event.value(QStringLiteral("event_id")).toInt());
            const QString message = event.value(QStringLiteral("message")).toString();
            const QString identity = QString::number(page.value(QStringLiteral("channel")).toInt()) + QLatin1Char(':') + event.value(QStringLiteral("record_id")).toString() + QLatin1Char(':') + event.value(QStringLiteral("time_utc")).toString();
            if (seen.contains(identity)) continue; seen.insert(identity);
            if (!filter.isEmpty() && !QString(provider + QLatin1Char(' ') + id + QLatin1Char(' ') + message).contains(filter, Qt::CaseInsensitive)) continue;
            const int level = event.value(QStringLiteral("level")).toInt();
            auto* row = new QTreeWidgetItem(events_, {timestamp(event.value(QStringLiteral("time_utc")).toString().toLongLong()),
                diagnosticChannel(page.value(QStringLiteral("channel")).toInt()), provider, id, QString::number(level), message.left(200).simplified()});
            row->setData(0, Qt::UserRole, event);
            if (level == 1 || level == 2) row->setForeground(4, QColor(QStringLiteral("#a82020")));
            else if (level == 3) row->setForeground(4, QColor(QStringLiteral("#956000")));
        }
    }
}
void DiagnosticWidget::exportReport(bool html) {
    QJsonArray computers; QSet<QString> seen;
    for (const auto& target : targets_) {
        if (seen.contains(target.key)) continue; seen.insert(target.key);
        auto result = results_.value(target.key);
        result.insert(QStringLiteral("name"), target.name); result.insert(QStringLiteral("group"), target.group); result.insert(QStringLiteral("address"), target.address);
        if (!result.contains(QStringLiteral("result"))) result.insert(QStringLiteral("result"), tr("Not checked"));
        computers.append(result);
    }
    QJsonObject report; report.insert(QStringLiteral("schema"), QStringLiteral("aspia-diagnostics/1"));
    report.insert(QStringLiteral("exported_at_utc"), QString::number(QDateTime::currentSecsSinceEpoch()));
    report.insert(QStringLiteral("computers"), computers);
    const auto path = QFileDialog::getSaveFileName(this, tr("Export diagnostic observations"),
        html ? QStringLiteral("aspia-diagnostics.html") : QStringLiteral("aspia-diagnostics.json"),
        html ? tr("HTML (*.html)") : tr("JSON (*.json)"));
    if (path.isEmpty()) return;
    const QByteArray data = html ? diagnosticHtml(report).toUtf8() : QJsonDocument(report).toJson(QJsonDocument::Compact);
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly) || output.write(data) != data.size() || !output.commit())
        QMessageBox::warning(this, tr("Export failed"), output.errorString());
}
}
