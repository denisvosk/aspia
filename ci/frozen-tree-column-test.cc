// SPDX-License-Identifier: GPL-3.0-or-later
#include "qt_base/frozen_tree_column.h"
#include <QApplication>
#include <QMouseEvent>
#include <QPixmap>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <iostream>

namespace {
void settle()
{
    for (int i = 0; i < 5; ++i) QApplication::processEvents();
}

bool aligned(QTreeWidget& owner, QTreeView& frozen, const char* stage)
{
    settle();
    for (int row = 0; row < owner.topLevelItemCount(); ++row) {
        const auto index = owner.model()->index(row, 0);
        const auto a = owner.visualRect(index), b = frozen.visualRect(index);
        const int ay = owner.viewport()->mapToGlobal(a.topLeft()).y();
        const int by = frozen.viewport()->mapToGlobal(b.topLeft()).y();
        if (a.height() != b.height() || ay != by) {
            std::cerr << stage << ": row " << row << " owner y/height " << ay << '/' << a.height()
                      << ", frozen " << by << '/' << b.height()
                      << ", scroll " << owner.verticalScrollBar()->value() << '/' << frozen.verticalScrollBar()->value()
                      << ", mode " << owner.verticalScrollMode() << '/' << frozen.verticalScrollMode() << '\n';
            return false;
        }
    }
    return true;
}

class TallStatusDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(28 + (index.row() % 3) * 7);
        return size;
    }
};
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QApplication::setStyle(QStringLiteral("Fusion"));
    qt_base::FrozenColumnTree owner;
    owner.setHeaderLabels({QStringLiteral("Computer"), QStringLiteral("Status"), QStringLiteral("Attention")});
    owner.setRootIsDecorated(false);
    owner.setUniformRowHeights(true);
    owner.setIconSize(QSize(32, 32));
    owner.setColumnWidth(0, 180); owner.setColumnWidth(1, 250); owner.setColumnWidth(2, 180);
    owner.resize(470, 280);
    new qt_base::FrozenTreeColumn(&owner);
    auto* frozen = owner.findChild<QTreeView*>();
    if (!frozen || frozen == &owner) return 1;
    QPixmap pixmap(32, 32); pixmap.fill(Qt::red);
    for (int i = 0; i < 60; ++i) {
        auto* item = new QTreeWidgetItem(&owner, {QStringLiteral("PC %1").arg(i, 2, 10, QLatin1Char('0')),
            QStringLiteral("Online"), QStringLiteral("Warning")});
        // The first column has no icon. This reproduces the Diagnostics layout.
        item->setIcon(2, QIcon(pixmap));
    }
    owner.show();
    if (!aligned(owner, *frozen, "icon in another column")) return 2;
    owner.header()->setFixedHeight(41);
    if (!aligned(owner, *frozen, "header height")) return 3;
    for (const auto mode : {QAbstractItemView::ScrollPerItem, QAbstractItemView::ScrollPerPixel}) {
        owner.setVerticalScrollMode(mode);
        settle();
        owner.verticalScrollBar()->setValue(owner.verticalScrollBar()->maximum() / 2);
        owner.horizontalScrollBar()->setValue(owner.horizontalScrollBar()->maximum());
        if (!aligned(owner, *frozen, "scroll owner")) return 4;
        frozen->verticalScrollBar()->setValue(frozen->verticalScrollBar()->maximum() / 3);
        if (!aligned(owner, *frozen, "scroll frozen")) return 5;
    }
    owner.setIconSize(QSize(24, 24));
    if (!aligned(owner, *frozen, "icon size changed")) return 6;
    QFont font = owner.font(); font.setPointSize(15); owner.setFont(font);
    if (!aligned(owner, *frozen, "font changed")) return 7;
    owner.setUniformRowHeights(false);
    owner.setItemDelegateForColumn(1, new TallStatusDelegate(&owner));
    owner.doItemsLayout();
    if (!aligned(owner, *frozen, "different per-row delegate heights")) return 8;
    owner.topLevelItem(7)->setSizeHint(2, QSize(60, 58));
    if (!aligned(owner, *frozen, "one row height changed")) return 13;
    owner.setColumnHidden(1, true);
    if (!aligned(owner, *frozen, "hide tall column")) return 9;
    owner.sortItems(0, Qt::DescendingOrder);
    if (!aligned(owner, *frozen, "sort")) return 10;
    owner.verticalScrollBar()->setValue(0);
    settle();
    owner.setColumnHidden(1, false);
    owner.setColumnWidth(1, 900);
    for (const auto mode : {QAbstractItemView::ScrollPerItem, QAbstractItemView::ScrollPerPixel}) {
        owner.setHorizontalScrollMode(mode);
        owner.setCurrentItem(owner.topLevelItem(0), 2);
        settle();
        auto* bar = owner.horizontalScrollBar();
        const int right = bar->maximum();
        if (right <= 0) return 14;
        bar->setValue(right);
        settle();
        const auto index = owner.model()->index(2, 0);
        const QPoint point = frozen->visualRect(index).center();
        QMouseEvent press(QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(frozen->viewport(), &press);
        QApplication::sendEvent(frozen->viewport(), &release);
        settle();
        if (owner.currentIndex() != index || frozen->currentIndex() != index) return 11;
        if (bar->value() != right) return 15;
        owner.scrollTo(owner.model()->index(55, 0));
        settle();
        if (bar->value() != right || !frozen->viewport()->rect().intersects(
                frozen->visualRect(owner.model()->index(55, 0)))) return 16;
        owner.verticalScrollBar()->setValue(0);
    }
    owner.clear();
    for (int i = 0; i < 20; ++i)
        new QTreeWidgetItem(&owner, {QStringLiteral("New %1").arg(i), QStringLiteral("Online")});
    if (!aligned(owner, *frozen, "replace model rows")) return 12;
    // Exercise both normal deletion and parent/tab destruction while visible.
    for (bool parented : {false, true}) {
        auto* parent = parented ? new QWidget : nullptr;
        auto* tree = new QTreeWidget(parent);
        tree->setHeaderLabels({QStringLiteral("Computer"), QStringLiteral("Status")});
        new qt_base::FrozenTreeColumn(tree);
        new QTreeWidgetItem(tree, {QStringLiteral("Live row"), QStringLiteral("Online")});
        if (parent) { auto* layout = new QVBoxLayout(parent); layout->addWidget(tree); parent->show(); }
        else tree->show();
        settle();
        if (parent) delete parent; else delete tree;
        settle();
    }
    std::cout << "Frozen column row geometry, scrolling, header and selection passed\n";
    return 0;
}
