// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "qt_base/shadow_copies_widget.h"
#include "common/shadow_copies_policy.h"
#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTimeEdit>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
namespace qt_base {
namespace {
QString bytes(uint64_t amount) {
    static const char* const units[] = {QT_TRANSLATE_NOOP("ShadowCopiesWidget", "B"), QT_TRANSLATE_NOOP("ShadowCopiesWidget", "KB"),
        QT_TRANSLATE_NOOP("ShadowCopiesWidget", "MB"), QT_TRANSLATE_NOOP("ShadowCopiesWidget", "GB"), QT_TRANSLATE_NOOP("ShadowCopiesWidget", "TB")};
    int unit = 0; double value = static_cast<double>(amount);
    while (value >= 1024 && unit < 4) { value /= 1024; ++unit; }
    return QLocale().toString(value, 'f', unit && value < 100 ? 1 : 0) + QLatin1Char(' ') +
        QCoreApplication::translate("ShadowCopiesWidget", units[unit]);
}
QString errorText(const proto::system_info::ShadowCopiesReport& report) {
    using R = proto::system_info::ShadowCopiesReport;
    QString text;
    switch (report.status()) {
        case R::SUCCESS: text = QCoreApplication::translate("ShadowCopiesWidget", "Updated"); break;
        case R::PARTIAL: text = QCoreApplication::translate("ShadowCopiesWidget", "Partial data"); break;
        case R::ACCESS_DENIED: text = QCoreApplication::translate("ShadowCopiesWidget", "Administrator access required"); break;
        case R::BUSY: text = QCoreApplication::translate("ShadowCopiesWidget", "Another shadow copy operation is running"); break;
        case R::INVALID_REQUEST: text = QCoreApplication::translate("ShadowCopiesWidget", "Invalid request"); break;
        case R::UNAVAILABLE: text = QCoreApplication::translate("ShadowCopiesWidget", "Shadow copies are unavailable"); break;
        default: text = QCoreApplication::translate("ShadowCopiesWidget", "Operation failed"); break;
    }
    if (report.native_error()) text += QStringLiteral(" (0x%1)").arg(report.native_error(), 8, 16, QLatin1Char('0'));
    if (report.mutation_outcome_unknown()) text += QLatin1Char('\n') +
        QCoreApplication::translate("ShadowCopiesWidget", "The result is unknown. Refresh before repeating the operation.");
    return text;
}
}
ShadowCopiesWidget::ShadowCopiesWidget(bool local, Sender sender, QWidget* parent)
    : QWidget(parent), sender_(std::move(sender)), local_(local) {
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(6, 6, 6, 6);
    auto* controls = new QHBoxLayout;
    refresh_ = new QPushButton(tr("Refresh"), this); create_ = new QPushButton(tr("Create now"), this);
    browse_ = new QPushButton(tr("Open in Explorer"), this); browse_->setVisible(local_);
    controls->addWidget(refresh_); controls->addWidget(create_); controls->addWidget(browse_); controls->addStretch();
    layout->addLayout(controls);
    auto* split = new QSplitter(Qt::Vertical, this); layout->addWidget(split, 1);
    volumes_ = new QTreeWidget(split);
    volumes_->setHeaderLabels({tr("Volume"), tr("Label"), tr("Copies"), tr("Used"), tr("Allocated"), tr("Limit"), tr("Aspia schedule"), tr("Status")});
    volumes_->setRootIsDecorated(false); volumes_->setUniformRowHeights(true); volumes_->setAllColumnsShowFocus(true);
    const int widths[] = {120, 160, 65, 100, 100, 100, 145, 180};
    for (int i = 0; i < 8; ++i) volumes_->setColumnWidth(i, widths[i]);
    auto* lower = new QWidget(split); auto* lower_layout = new QVBoxLayout(lower); lower_layout->setContentsMargins(0, 4, 0, 0);
    auto* schedule = new QHBoxLayout;
    enabled_ = new QCheckBox(tr("Daily at"), this); time_ = new QTimeEdit(QTime(12, 0), this); time_->setDisplayFormat(QStringLiteral("HH:mm"));
    apply_ = new QPushButton(tr("Apply schedule"), this);
    schedule->addWidget(enabled_); schedule->addWidget(time_); schedule->addWidget(new QLabel(tr("Host local time"), this));
    schedule->addWidget(apply_); schedule->addStretch(); lower_layout->addLayout(schedule);
    summary_ = new QLabel(this); summary_->setWordWrap(true); summary_->setTextFormat(Qt::PlainText); lower_layout->addWidget(summary_);
    snapshots_ = new QTreeWidget(lower);
    snapshots_->setHeaderLabels({tr("Created"), tr("Type"), tr("Snapshot ID")});
    snapshots_->setRootIsDecorated(false); snapshots_->setUniformRowHeights(true);
    snapshots_->setColumnWidth(0, 190); snapshots_->setColumnWidth(1, 200); lower_layout->addWidget(snapshots_, 1);
    split->setStretchFactor(0, 1); split->setStretchFactor(1, 2);
    auto* note = new QLabel(tr("Includes existing Windows and other software copies. Storage is shared per volume. Turning off the Aspia schedule keeps existing copies."), this);
    note->setWordWrap(true); layout->addWidget(note);
    status_ = new QLabel(this); status_->setTextFormat(Qt::PlainText); status_->setWordWrap(true); layout->addWidget(status_);
    connect(refresh_, &QPushButton::clicked, this, [this]() { refresh(); });
    connect(volumes_, &QTreeWidget::currentItemChanged, this, [this]() { showVolume(); });
    connect(snapshots_, &QTreeWidget::currentItemChanged, this, [this]() { updateControls(); });
    connect(enabled_, &QCheckBox::toggled, this, [this]() { updateControls(); });
    connect(apply_, &QPushButton::clicked, this, [this]() {
        const auto* volume = selectedVolume(); if (!volume) return;
        Request request; request.set_action(Request::SET_SCHEDULE); request.set_volume_id(volume->id());
        request.set_enabled(enabled_->isChecked()); request.set_hour(time_->time().hour()); request.set_minute(time_->time().minute()); send(request);
    });
    connect(create_, &QPushButton::clicked, this, [this]() {
        const auto* volume = selectedVolume(); if (!volume) return;
        if (QMessageBox::question(this, tr("Create shadow copy"),
            tr("Create a copy of the selected volume now? Open databases may require their own backup tools.")) != QMessageBox::Yes) return;
        Request request; request.set_action(Request::CREATE); request.set_volume_id(volume->id()); send(request);
    });
    connect(browse_, &QPushButton::clicked, this, [this]() {
        const auto* snapshot = selectedSnapshot(); if (!local_ || !snapshot || !snapshot->local_browse_supported()) return;
        Request request; request.set_action(Request::OPEN_LOCAL); request.set_volume_id(snapshot->volume_id()); request.set_snapshot_id(snapshot->id()); send(request);
    });
    updateControls();
}
void ShadowCopiesWidget::refresh() { Request request; send(request); }
void ShadowCopiesWidget::send(const Request& request) {
    if (busy_ || !sender_ || !common::shadow_copies::valid(request, local_)) return;
    busy_ = true; mutation_ = common::shadow_copies::mutation(request); updateControls();
    status_->setText(request.action() == Request::CREATE ? tr("Creating shadow copy...") : tr("Working..."));
    QPointer<ShadowCopiesWidget> self(this);
    sender_(request, [self, request](const Report& report, const QString& error) { if (self) self->receive(request, report, error); });
}
void ShadowCopiesWidget::receive(const Request& request, const Report& report, const QString& error) {
    busy_ = false; mutation_ = false;
    const bool success = error.isEmpty() && (report.status() == Report::SUCCESS || report.status() == Report::PARTIAL);
    if (local_ && request.action() == Request::OPEN_LOCAL &&
        (success || report.error_code().compare(0, 7, "browse_") == 0)) {
        // A failure to expose one local copy does not revoke the already-read list.
        // Authentication/authorization failures still take the clearing path below.
        if (!success) {
            QString message = tr("Could not open the snapshot.");
            if (report.native_error()) message += QStringLiteral(" (0x%1)").arg(report.native_error(), 8, 16, QLatin1Char('0'));
            status_->setText(message);
        } else if (report.local_explorer_path().empty() ||
            !QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(report.local_explorer_path()))))
            status_->setText(tr("Could not open the snapshot. Its original file permissions still apply."));
        else status_->setText(tr("Snapshot opened read-only"));
    } else {
        if (report.status() == Report::ACCESS_DENIED) rebuild(Report());
        if (success) rebuild(report);
        QString text = error.isEmpty() ? errorText(report) : error;
        if (success && request.action() == Request::CREATE && report.operation_completed()) text = tr("Shadow copy created");
        if (success && request.action() == Request::SET_SCHEDULE && report.operation_completed()) text = tr("Schedule saved");
        if (success && report.operation_completed() && report.status() == Report::PARTIAL) text += QStringLiteral(". ") + tr("Refresh returned partial data");
        if (!error.isEmpty() && report.mutation_outcome_unknown()) text += QLatin1Char('\n') + tr("The result is unknown. Refresh before repeating the operation.");
        if (report.truncated()) text += QStringLiteral(". ") + tr("List limit reached");
        status_->setText(text);
    }
    status_->setToolTip(QString::fromStdString(report.error_code())); updateControls();
}
const proto::system_info::ShadowCopyVolume* ShadowCopiesWidget::selectedVolume() const {
    const auto* item = volumes_->currentItem(); if (!item) return nullptr;
    const auto id = item->data(0, Qt::UserRole).toString().toStdString();
    for (const auto& volume : report_.volumes()) if (volume.id() == id) return &volume;
    return nullptr;
}
const proto::system_info::ShadowCopyEntry* ShadowCopiesWidget::selectedSnapshot() const {
    const auto* item = snapshots_->currentItem(); if (!item) return nullptr;
    const auto id = item->data(0, Qt::UserRole).toString().toStdString();
    for (const auto& snapshot : report_.snapshots()) if (snapshot.id() == id) return &snapshot;
    return nullptr;
}
void ShadowCopiesWidget::rebuild(const Report& report) {
    const auto current = volumes_->currentItem() ? volumes_->currentItem()->data(0, Qt::UserRole).toString() : QString();
    QSignalBlocker blocker(volumes_); report_ = report; volumes_->clear(); QTreeWidgetItem* restore = nullptr;
    const auto unknown = tr("Unknown");
    for (const auto& volume : report_.volumes()) {
        QStringList paths; for (const auto& path : volume.paths()) paths << QString::fromStdString(path);
        const auto schedule = !volume.schedule_known() ? unknown : !volume.schedule_present() || !volume.schedule_enabled() ? tr("Off") :
            tr("Daily %1").arg(QTime(volume.hour(), volume.minute()).toString(QStringLiteral("HH:mm")));
        const auto support = !volume.support_known() ? unknown : volume.supported() ? tr("Available") : tr("Unavailable");
        auto* item = new QTreeWidgetItem(volumes_, {paths.isEmpty() ? QString::fromStdString(volume.id()) : paths.join(QStringLiteral(", ")),
            volume.label_known() ? volume.label().empty() ? tr("No label") : QString::fromStdString(volume.label()) : unknown,
            volume.snapshots_known() ? QString::number(volume.snapshot_count()) : unknown,
            volume.storage_known() ? bytes(volume.used_bytes()) : unknown, volume.storage_known() ? bytes(volume.allocated_bytes()) : unknown,
            !volume.storage_known() ? unknown : volume.unlimited() ? tr("Unlimited") : volume.maximum_bytes() ? bytes(volume.maximum_bytes()) : tr("Not allocated"),
            schedule, support});
        item->setData(0, Qt::UserRole, QString::fromStdString(volume.id())); item->setToolTip(0, QString::fromStdString(volume.id()));
        item->setToolTip(1, item->text(1).toHtmlEscaped());
        if (volume.native_error()) item->setToolTip(6, tr("Schedule could not be read (0x%1)").arg(volume.native_error(), 8, 16, QLatin1Char('0')));
        if (volume.schedule_last_result_known()) item->setToolTip(7, tr("Last Aspia task result: 0x%1").arg(volume.schedule_last_result(), 8, 16, QLatin1Char('0')));
        if (QString::fromStdString(volume.id()) == current) restore = item;
    }
    volumes_->sortItems(0, Qt::AscendingOrder);
    if (!restore && volumes_->topLevelItemCount()) restore = volumes_->topLevelItem(0);
    volumes_->setCurrentItem(restore); showVolume();
}
void ShadowCopiesWidget::showVolume() {
    snapshots_->clear(); const auto* volume = selectedVolume();
    enabled_->setChecked(volume && volume->schedule_known() && volume->schedule_enabled());
    time_->setTime(volume && volume->schedule_present() ? QTime(volume->hour(), volume->minute()) : QTime(12, 0));
    if (!volume) { summary_->clear(); updateControls(); return; }
    summary_->setText(volume->snapshots_known() ? tr("Copies: %1").arg(volume->snapshot_count()) : tr("Snapshot list is incomplete"));
    for (const auto& snapshot : report_.snapshots()) {
        if (snapshot.volume_id() != volume->id()) continue;
        auto* item = new QTreeWidgetItem(snapshots_, {snapshot.created_at() > 0 ? QDateTime::fromSecsSinceEpoch(snapshot.created_at()).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : tr("Unknown"),
            snapshot.writers_involved() ? tr("With application writers") : tr("Without application writers"), QString::fromStdString(snapshot.id())});
        item->setData(0, Qt::UserRole, QString::fromStdString(snapshot.id()));
    }
    snapshots_->sortItems(0, Qt::DescendingOrder);
    if (snapshots_->topLevelItemCount()) snapshots_->setCurrentItem(snapshots_->topLevelItem(0));
    updateControls();
}
void ShadowCopiesWidget::updateControls() {
    const auto* volume = selectedVolume(); const auto* snapshot = selectedSnapshot();
    refresh_->setEnabled(!busy_); volumes_->setEnabled(!busy_); snapshots_->setEnabled(!busy_);
    create_->setEnabled(!busy_ && volume && volume->support_known() && volume->supported());
    const bool schedule = !busy_ && volume && volume->schedule_known() &&
        ((volume->support_known() && volume->supported()) || volume->schedule_present());
    enabled_->setEnabled(schedule); time_->setEnabled(schedule && enabled_->isChecked());
    apply_->setEnabled(schedule); browse_->setEnabled(local_ && !busy_ && snapshot && snapshot->local_browse_supported());
}
}
