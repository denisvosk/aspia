// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "qt_base/shadow_copies_widget.h"
#include <QApplication>
#include <QLabel>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QProgressBar>
#include <QTimeEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QBrush>
#include <gtest/gtest.h>

namespace qt_base {
namespace {
using Request = ShadowCopiesWidget::Request;
using Report = ShadowCopiesWidget::Report;
constexpr char kVolume[] = "{11111111-1111-1111-1111-111111111111}";
constexpr char kSnapshot[] = "{22222222-2222-2222-2222-222222222222}";
Report snapshotList() {
    Report report; report.set_status(Report::SUCCESS);
    auto* volume = report.add_volumes(); volume->set_id(kVolume); volume->add_paths("C:\\");
    volume->set_snapshots_known(true); volume->set_snapshot_count(1);
    auto* snapshot = report.add_snapshots(); snapshot->set_id(kSnapshot); snapshot->set_volume_id(kVolume);
    snapshot->set_created_at(100); snapshot->set_local_browse_supported(true);
    return report;
}
QPushButton* button(QWidget* widget, const QString& text) {
    for (auto* candidate : widget->findChildren<QPushButton*>())
        if (candidate->text() == text) return candidate;
    return nullptr;
}
TEST(ShadowCopiesWidget, LocalDriveSelectionUsesKnownDataAndNeverWrites) {
    auto report = snapshotList();
    auto* volume = report.mutable_volumes(0);
    volume->set_storage_known(true);
    volume->set_used_bytes(5ull << 30);
    volume->set_maximum_bytes(20ull << 30);
    auto* other = report.add_volumes();
    other->set_id("{33333333-3333-3333-3333-333333333333}");
    other->add_paths("D:\\");
    other->set_snapshots_known(true);
    int reads = 0;
    ShadowCopiesWidget widget(true, [&](const Request& request, auto callback) {
        EXPECT_EQ(request.action(), Request::LIST); ++reads;
        callback(report, {});
    });
    widget.refresh();
    auto* drives = widget.findChild<QTreeWidget*>(QStringLiteral("driveList"));
    auto* copies = widget.findChild<QTreeWidget*>(QStringLiteral("history"));
    auto* usage = widget.findChild<QProgressBar*>();
    ASSERT_TRUE(drives && copies && usage);
    EXPECT_EQ(usage->value(), 250);
    EXPECT_FALSE(usage->isHidden());
    EXPECT_EQ(copies->topLevelItemCount(), 1);
    drives->setCurrentItem(drives->topLevelItem(1));
    EXPECT_TRUE(usage->isHidden());
    EXPECT_EQ(copies->topLevelItemCount(), 0);
    EXPECT_FALSE(button(&widget, QStringLiteral("Open in Explorer"))->isEnabled());
    EXPECT_EQ(reads, 1);
    other->set_storage_known(true); other->set_unlimited(true);
    widget.refresh();
    EXPECT_EQ(drives->currentItem()->text(0), QStringLiteral("D:\\"));
    EXPECT_TRUE(usage->isHidden());
    drives->setCurrentItem(drives->topLevelItem(0));
    EXPECT_FALSE(usage->isHidden());
    report.set_status(Report::ACCESS_DENIED); widget.refresh();
    EXPECT_TRUE(usage->isHidden());
    for (auto* field : widget.findChildren<QLabel*>()) {
        EXPECT_FALSE(field->text().contains(QString::fromLatin1(kSnapshot)));
        EXPECT_FALSE(field->toolTip().contains(QString::fromLatin1(kVolume)));
    }
}
TEST(ShadowCopiesWidget, LocalBrowseDenialKeepsListedCopiesAndSelection) {
    int opens = 0;
    ShadowCopiesWidget widget(true, [&](const Request& request, auto callback) {
        if (request.action() == Request::LIST) { callback(snapshotList(), {}); return; }
        EXPECT_EQ(request.action(), Request::OPEN_LOCAL); ++opens;
        EXPECT_EQ(request.volume_id(), kVolume); EXPECT_EQ(request.snapshot_id(), kSnapshot);
        Report denied; denied.set_status(Report::ACCESS_DENIED);
        denied.set_error_code("browse_link_permissions"); denied.set_native_error(0x80070005);
        callback(denied, {});
    });
    widget.refresh();
    auto* open = button(&widget, QStringLiteral("Open in Explorer")); ASSERT_NE(open, nullptr);
    ASSERT_TRUE(open->isEnabled()); open->click(); EXPECT_EQ(opens, 1);
    for (auto* tree : widget.findChildren<QTreeWidget*>()) {
        EXPECT_EQ(tree->topLevelItemCount(), 1); EXPECT_NE(tree->currentItem(), nullptr);
    }
    EXPECT_TRUE(open->isEnabled());
    bool explains = false;
    for (auto* label : widget.findChildren<QLabel*>())
        explains |= label->text().contains(QStringLiteral("Could not open")) && label->text().contains(QStringLiteral("80070005"));
    EXPECT_TRUE(explains);
}
TEST(ShadowCopiesWidget, AuthorizationDenialStillClearsRemoteAndLocalLists) {
    for (const bool local : {false, true}) {
        bool denied = false;
        ShadowCopiesWidget widget(local, [&](const Request&, auto callback) {
            if (!denied) { callback(snapshotList(), {}); return; }
            Report report; report.set_status(Report::ACCESS_DENIED); report.set_error_code("elevation_required");
            callback(report, {});
        });
        widget.refresh(); denied = true; widget.refresh();
        for (auto* tree : widget.findChildren<QTreeWidget*>()) EXPECT_EQ(tree->topLevelItemCount(), 0);
        EXPECT_FALSE(button(&widget, QStringLiteral("Open in Explorer"))->isEnabled());
    }
}
TEST(ShadowCopiesWidget, CannotVerifyNoonAfterSaveDoesNotMeanNoTask) {
    for (bool local : {false, true}) {
        auto report = snapshotList(); auto* v = report.mutable_volumes(0);
        v->set_file_system("NTFS"); v->set_schedule_known(true);
        ShadowCopiesWidget widget(local, [&](const Request& request, auto callback) {
            if (request.action() == Request::SET_SCHEDULE) {
                EXPECT_EQ(request.hour(), 12u);
                report.set_operation_completed(true);
                v->set_schedule_known(false); v->set_native_error(0x8007000d);
                v->set_error_code("schedule_identity");
            }
            callback(report, {});
        });
        widget.refresh();
        for (auto* c : widget.findChildren<QCheckBox*>()) if (c->text() == QStringLiteral("Daily at")) c->setChecked(true);
        auto* apply = button(&widget, QStringLiteral("Apply schedule")); ASSERT_NE(apply, nullptr);
        apply->click();
        EXPECT_FALSE(apply->isEnabled());
        EXPECT_FALSE(button(&widget, QStringLiteral("Delete schedule"))->isEnabled());
        QString all;
        for (auto* label : widget.findChildren<QLabel*>()) all += label->text();
        EXPECT_TRUE(all.contains(QStringLiteral("8007000d")));
        EXPECT_TRUE(all.contains(QStringLiteral("could not be verified")));
        EXPECT_FALSE(all.contains(QStringLiteral("No Aspia task")));
        EXPECT_FALSE(all.contains(QStringLiteral("Schedule saved")));
        v->set_schedule_known(true); v->set_schedule_present(true); v->set_schedule_enabled(true);
        v->set_hour(12); v->clear_native_error(); v->clear_error_code(); widget.refresh();
        EXPECT_TRUE(button(&widget, QStringLiteral("Delete schedule"))->isEnabled());
    }
}
TEST(ShadowCopiesWidget, ScheduleDoesNotDependOnCreationProbeAndRepeatedSavesReuseVolume) {
    auto report = snapshotList(); auto* volume = report.mutable_volumes(0);
    volume->set_file_system("NTFS"); volume->set_schedule_known(true);
    volume->set_support_known(true); volume->set_supported(false);
    volume->set_limit_editable(true); volume->set_capacity_bytes(uint64_t(100) << 30);
    volume->set_maximum_bytes(6345812378ull);
    int saves = 0;
    ShadowCopiesWidget widget(false, [&](const Request& request, auto callback) {
        if (request.action() == Request::SET_SCHEDULE) {
            ++saves; EXPECT_EQ(request.volume_id(), kVolume);
            volume->set_schedule_present(true); volume->set_schedule_enabled(request.enabled());
            volume->set_hour(request.hour()); volume->set_minute(request.minute());
        }
        callback(report, {});
    });
    widget.refresh();
    EXPECT_FALSE(button(&widget, QStringLiteral("Create now"))->isEnabled());
    auto* saveLimit = button(&widget, QStringLiteral("Save storage limit")); ASSERT_NE(saveLimit, nullptr);
    EXPECT_FALSE(saveLimit->isEnabled());
    auto* limit = widget.findChild<QDoubleSpinBox*>(); ASSERT_NE(limit, nullptr);
    const double displayed = limit->value();
    limit->setValue(displayed + 1); EXPECT_TRUE(saveLimit->isEnabled());
    limit->setValue(displayed); EXPECT_FALSE(saveLimit->isEnabled());
    auto* apply = button(&widget, QStringLiteral("Apply schedule")); ASSERT_FALSE(apply->isEnabled());
    for(auto* checkbox : widget.findChildren<QCheckBox*>()) if(checkbox->text() == QStringLiteral("Daily at")) checkbox->setChecked(true);
    ASSERT_TRUE(apply->isEnabled()); apply->click(); EXPECT_EQ(saves, 1);
    EXPECT_FALSE(apply->isEnabled());
    auto* time = widget.findChild<QTimeEdit*>(); ASSERT_NE(time, nullptr);
    time->setTime(QTime(13, 5));
    ASSERT_TRUE(apply->isEnabled()); apply->click(); EXPECT_EQ(saves, 2);
    EXPECT_EQ(volume->hour(), 13u); EXPECT_EQ(volume->minute(), 5u);
    EXPECT_FALSE(saveLimit->isEnabled());
    EXPECT_TRUE(button(&widget, QStringLiteral("Delete schedule"))->isEnabled());
}
TEST(ShadowCopiesWidget, OnlyPersistedAspiaOriginsAreBlueIncludingAfterRefresh) {
    auto report = snapshotList();
    auto* aspia = report.add_snapshots(); *aspia = report.snapshots(0);
    aspia->set_id("{33333333-3333-3333-3333-333333333333}");
    aspia->set_origin(proto::system_info::ShadowCopyEntry::ASPIA);
    report.mutable_volumes(0)->set_snapshot_count(2);
    ShadowCopiesWidget widget(false, [&](const Request&, auto callback) { callback(report, {}); });
    for (int refresh = 0; refresh < 2; ++refresh) {
        widget.refresh();
        for (auto* tree : widget.findChildren<QTreeWidget*>()) {
            if (tree->headerItem()->text(1) != QStringLiteral("Source")) continue;
            ASSERT_EQ(tree->topLevelItemCount(), 2);
            for (int i = 0; i < 2; ++i) {
                const auto* row = tree->topLevelItem(i);
                if (row->data(0, Qt::UserRole).toString() == QString::fromLatin1(kSnapshot)) {
                    EXPECT_EQ(row->text(1), QStringLiteral("Unknown"));
                    EXPECT_EQ(row->foreground(0).style(), Qt::NoBrush);
                } else {
                    EXPECT_EQ(row->text(1), QStringLiteral("Aspia"));
                    EXPECT_GT(row->foreground(0).color().blue(), row->foreground(0).color().red());
                }
            }
        }
    }
}
} // namespace
} // namespace qt_base
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
