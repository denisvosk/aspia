// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/ui/disk_review_window.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <gtest/gtest.h>
namespace host {
namespace {
using namespace disk_review;
LocalReview example() {
    std::vector<Group> groups = {
        {Kind::Duplicate, {{L"C:\\A\\One & two.zip", 10*MiB, 42}, {L"C:\\A\\Other.zip", 10*MiB, 42},
                           {L"C:\\B\\Copy.zip", 10*MiB, 42}}},
        {Kind::SimilarFolder, {{L"C:\\A", 30*MiB, 42, 2}, {L"C:\\B", 30*MiB, 42, 2}}},
        {Kind::SameSize, {{L"C:\\One", MiB, 42}, {L"C:\\Two", MiB, 42}}}
    };
    LocalReview data;
    data.take(groups);
    return data;
}
QPushButton* findAction(QWidget& parent, const QString& text) {
    for (auto* b : parent.findChildren<QPushButton*>()) if (b->text() == text) return b;
    return nullptr;
}
TEST(DiskReviewWindow, ExplorerGroupsFilesAndOpensFoldersIndividually) {
    const auto data = example();
    const auto folders = DiskReviewWindow::locations(data.groups.at(0));
    ASSERT_EQ(folders.size(), 2u);
    EXPECT_TRUE(folders.at(L"C:\\A").empty());
    EXPECT_TRUE(folders.at(L"C:\\B").empty());
    const auto files = DiskReviewWindow::locations(data.groups.at(1));
    ASSERT_EQ(files.size(), 2u);
    EXPECT_EQ(files.at(L"C:\\A").size(), 2u);
    EXPECT_EQ(files.at(L"C:\\B").size(), 1u);
    const auto root = DiskReviewWindow::locations(data.groups.at(2));
    EXPECT_EQ(root.at(L"C:\\").size(), 2u);
}
TEST(DiskReviewWindow, VisibleControlsAndCopyUseCompletePath) {
    DiskReviewWindow w(nullptr, true);
    Locations seen;
    w.reveal = [&](const Locations& paths){ seen = paths; };
    w.display(example(), {L'C', 100 * MiB, 300 * MiB}, 500);
    w.resize(1140, 740); w.show();
    QApplication::processEvents();
    auto* nav = w.findChild<QListWidget*>();
    ASSERT_TRUE(nav && nav->isVisible());
    EXPECT_EQ(nav->count(), 3);
    auto* group = findAction(w, QStringLiteral("Open folders (2)"));
    ASSERT_NE(group, nullptr); group->click();
    EXPECT_EQ(seen.size(), 2u);
    auto* file = findAction(w, QStringLiteral("Show in folder"));
    ASSERT_NE(file, nullptr); file->click();
    EXPECT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen.at(L"C:\\A").at(0), L"C:\\A\\One & two.zip");
    auto* copy = w.findChild<QPushButton*>(QStringLiteral("copy"));
    ASSERT_NE(copy, nullptr); copy->click();
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("C:\\A\\One & two.zip"));
    bool saving = false;
    for (auto* l : w.findChildren<QLabel*>())
        if (l->text().startsWith(QStringLiteral("Potential saving: ")) && l->text().contains(DiskReviewWindow::bytes(20*MiB))) saving = true;
    EXPECT_TRUE(saving);
    nav->setCurrentRow(1);
    auto* folder = findAction(w, QStringLiteral("Open folder"));
    ASSERT_NE(folder, nullptr); folder->click();
    EXPECT_TRUE(seen.at(L"C:\\A").empty());
    EXPECT_EQ(findAction(w, QStringLiteral("Show in folder")), nullptr);
    for (auto* l : w.findChildren<QLabel*>()) EXPECT_FALSE(l->text().startsWith(QStringLiteral("Potential saving: ")));
}
TEST(DiskReviewWindow, CompactLayoutRescanAndEmptyState) {
    DiskReviewWindow w(nullptr, false);
    bool reminder = false;
    w.remindersChanged = [&](bool on){ reminder = on; };
    w.display(example(), {}, 10); w.resize(780, 520); w.show();
    QApplication::processEvents();
    auto* compact = w.findChild<QComboBox*>(QStringLiteral("categoryPicker"));
    ASSERT_TRUE(compact && compact->isVisible());
    EXPECT_GT(compact->width(), 350);
    auto* list = w.findChild<QScrollArea*>();
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->horizontalScrollBar()->maximum(), 0);
    compact->setCurrentIndex(2);
    w.rescan = [&]{w.searching({});};
    auto* scan = findAction(w, QStringLiteral("Check again"));
    ASSERT_NE(scan, nullptr); scan->click();
    EXPECT_FALSE(scan->isEnabled());
    EXPECT_EQ(findAction(w, QStringLiteral("Show in folder")), nullptr);
    w.display(example(), {}, 20);
    EXPECT_TRUE(scan->isEnabled());
    EXPECT_EQ(compact->currentIndex(), 2);
    w.display({}, {}, 50);
    EXPECT_EQ(compact->count(), 0);
    EXPECT_FALSE(compact->isVisible());
    w.findChild<QCheckBox*>()->click();
    EXPECT_TRUE(reminder);
}
TEST(DiskReviewWindow, DriveChangesClearOldRowsAndDoNotStartOnListRefresh) {
    DiskReviewWindow w(nullptr, true);
    Volume first{L'C', 20*MiB, 100*MiB, L"System", L"vol1", 1, true};
    Volume second{L'D', 40*MiB, 200*MiB, L"Photos", L"vol2", 2};
    Volume usb{L'E', 8*MiB, 50*MiB, L"USB", L"vol3", 3, false, true};
    w.display(example(), first, 10);
    int requests = 0, reloads = 0;
    Volume selected;
    w.selectDrive = [&](Volume v) { selected = v; ++requests; w.searching(v); };
    w.reloadDrives = [&] { ++reloads; };
    w.setDrives({first, second, usb});
    auto* picker = w.findChild<QComboBox*>(QStringLiteral("drivePicker"));
    ASSERT_NE(picker, nullptr);
    EXPECT_EQ(requests, 0);
    EXPECT_TRUE(picker->currentText().contains(QStringLiteral("C:")));
    EXPECT_TRUE(picker->itemText(1).contains(QStringLiteral("Photos")));
    picker->activated(1);
    EXPECT_EQ(requests, 1);
    EXPECT_TRUE(second.sameMedia(selected));
    EXPECT_EQ(findAction(w, QStringLiteral("Show in folder")), nullptr);
    EXPECT_TRUE(picker->isEnabled());
    picker->activated(2);
    EXPECT_TRUE(usb.sameMedia(selected));
    EXPECT_EQ(requests, 2);
    w.unavailable(usb.letter);
    w.setDrives({first, second});
    EXPECT_TRUE(picker->currentText().contains(QStringLiteral("unavailable")));
    picker->activated(picker->count() - 1);
    EXPECT_EQ(requests, 2);
    EXPECT_EQ(reloads, 1);
    picker->activated(0);
    EXPECT_TRUE(first.sameMedia(selected));
}
TEST(DiskReviewWindow, IdentityAndAutomaticScope) {
    Volume disk{L'C', 20*MiB, 100*MiB, L"System", L"vol1", 1, true};
    EXPECT_TRUE(disk.canReview(true));
    auto other = disk;
    other.available = 1;
    EXPECT_TRUE(disk.sameMedia(other));
    ++other.serial;
    EXPECT_FALSE(disk.sameMedia(other));
    other = disk;
    other.mount = L"new media";
    EXPECT_FALSE(disk.sameMedia(other));
    other = disk;
    other.letter = L'D';
    other.system = false;
    EXPECT_FALSE(disk.sameMedia(other));
    EXPECT_FALSE(other.canReview(true));
    EXPECT_TRUE(other.canReview(false));
    other.removable = true;
    EXPECT_TRUE(other.canReview(false));
    EXPECT_FALSE(other.canReview(true));
    other.mount.clear();
    EXPECT_FALSE(other.canReview(false));
    EXPECT_FALSE(Volume{}.canReview(true));
}

}
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
