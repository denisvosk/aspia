// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "qt_base/shadow_copies_widget.h"
#include <QApplication>
#include <QLabel>
#include <QCheckBox>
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
TEST(ShadowCopiesWidget, ScheduleDoesNotDependOnCreationProbeAndRepeatedSavesReuseVolume) {
    auto report = snapshotList(); auto* volume = report.mutable_volumes(0);
    volume->set_file_system("NTFS"); volume->set_schedule_known(true);
    volume->set_support_known(true); volume->set_supported(false);
    volume->set_limit_editable(true); volume->set_capacity_bytes(uint64_t(100) << 30);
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
    EXPECT_TRUE(button(&widget, QStringLiteral("Save storage limit"))->isEnabled());
    auto* apply = button(&widget, QStringLiteral("Apply schedule")); ASSERT_TRUE(apply->isEnabled());
    for(auto* checkbox : widget.findChildren<QCheckBox*>()) if(checkbox->text() == QStringLiteral("Daily at")) checkbox->setChecked(true);
    apply->click(); apply->click(); EXPECT_EQ(saves, 2);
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
