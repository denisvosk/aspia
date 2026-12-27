// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/computer_visual.h"
#include "qt_base/frozen_tree_column.h"
#include <QApplication>
#include <gtest/gtest.h>

namespace console {
namespace {
constexpr auto kUnlocked = proto::HostStatus::DESKTOP_UNLOCKED;
constexpr auto kLocked = proto::HostStatus::DESKTOP_LOCKED;

TEST(ComputerVisual, UnknownTransitionIsNeverInvented)
{
    const auto unknown = desktopPresentation(kUnlocked, true, true, 0, 2000, false, 3000);
    EXPECT_EQ(unknown.text, QString::fromUtf8("\xE2\x80\x94"));
    EXPECT_TRUE(unknown.tooltip.contains(QStringLiteral("unknown")));
    EXPECT_EQ(desktopPresentation(kUnlocked, true, true, 2100, 2000, false, 3000).text, unknown.text);
    EXPECT_EQ(desktopPresentation(kLocked, false, true, 1000, 2000, false, 3000).text,
        elapsedLabel(2000));
    EXPECT_EQ(desktopPresentation(kLocked, false, true, 1000, 2000, true, 3000).text,
        elapsedLabel(1000));
}

TEST(ComputerVisual, InputUnknownAndIdleHaveDistinctPresentation)
{
    const auto missing = desktopPresentation(kUnlocked, false, false, 0, 2000, false, 3000);
    const auto idle = desktopPresentation(kUnlocked, false, true, 0, 2000, false, 3000);
    const auto active = desktopPresentation(kUnlocked, true, true, 0, 2000, false, 3000);
    EXPECT_NE(missing.color, idle.color);
    EXPECT_NE(active.color, idle.color);
    EXPECT_TRUE(missing.tooltip.contains(QStringLiteral("unavailable")));
    EXPECT_TRUE(idle.tooltip.contains(QStringLiteral("at least 10 minutes")));
    EXPECT_EQ(desktopPresentation(kUnlocked, true, true, 0, 2000, true, 3000).color, missing.color);
    EXPECT_NE(desktopPresentation(kLocked, false, false, 0, 2000, false, 3000).color, missing.color);
}

TEST(ComputerVisual, MonitoringDoesNotGrowRowsOrMisalignFrozenName)
{
    QTreeWidget tree;
    tree.setHeaderLabels({QStringLiteral("Computer"), QStringLiteral("Windows session")});
    tree.setRootIsDecorated(false);
    tree.setUniformRowHeights(true);
    tree.setIconSize(QSize(kComputerIconSize, kComputerIconSize));
    tree.resize(460, 250);
    QPixmap computer(kComputerIconSize, kComputerIconSize); computer.fill(Qt::blue);
    for (int i = 0; i < 6; ++i) {
        auto* row = new QTreeWidgetItem(&tree, {QStringLiteral("PC %1").arg(i)});
        row->setIcon(0, QIcon(computer));
    }
    new qt_base::FrozenTreeColumn(&tree);
    auto* frozen = tree.findChild<QTreeView*>();
    ASSERT_NE(frozen, nullptr);
    tree.show();
    auto settle = [&]() { tree.doItemsLayout(); for (int i = 0; i < 5; ++i) QApplication::processEvents(); };
    for (int points : {9, 14}) {
        QFont font = tree.font(); font.setPointSize(points); tree.setFont(font);
        for (int row = 0; row < tree.topLevelItemCount(); ++row) {
            tree.topLevelItem(row)->setIcon(1, QIcon()); tree.topLevelItem(row)->setText(1, QString());
        }
        settle();
        const int original = tree.visualRect(tree.model()->index(0, 0)).height();
        for (const auto state : {kUnlocked, kLocked, proto::HostStatus::DESKTOP_UNKNOWN}) {
            for (int row = 0; row < tree.topLevelItemCount(); ++row) {
                const auto view = desktopPresentation(state, row % 2, true, 1000, 2000, false, 3000);
                tree.topLevelItem(row)->setIcon(1, view.icon);
                tree.topLevelItem(row)->setText(1, view.text);
            }
            settle();
            for (int row = 0; row < tree.topLevelItemCount(); ++row) {
                const auto index = tree.model()->index(row, 0);
                const auto owner_rect = tree.visualRect(index), frozen_rect = frozen->visualRect(index);
                EXPECT_EQ(owner_rect.height(), original);
                EXPECT_EQ(frozen_rect.height(), owner_rect.height());
                EXPECT_EQ(tree.viewport()->mapToGlobal(owner_rect.topLeft()).y(),
                    frozen->viewport()->mapToGlobal(frozen_rect.topLeft()).y());
            }
        }
    }
}
} // namespace
} // namespace console

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QApplication::setStyle(QStringLiteral("Fusion"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
