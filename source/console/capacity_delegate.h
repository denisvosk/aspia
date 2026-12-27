// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_CAPACITY_DELEGATE_H
#define CONSOLE_CAPACITY_DELEGATE_H
#include "console/display_units.h"
#include <QApplication>
#include <QStyle>
#include <QLocale>
#include <QPainter>
#include <QStyledItemDelegate>
#include <algorithm>
namespace console {
// A fixed-width capacity gauge: background is free space, colored foreground is used.
class CapacityDelegate final : public QStyledItemDelegate {
public:
    enum { UsedRole = Qt::UserRole + 100, WarningRole };
    explicit CapacityDelegate(QObject* parent) : QStyledItemDelegate(parent) {}
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyleOptionViewItem base(option); initStyleOption(&base, index); base.text.clear();
        auto* style = option.widget ? option.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &base, painter, option.widget);
        if (!index.data(UsedRole).isValid()) {
            QStyledItemDelegate::paint(painter, option, index); return;
        }
        painter->save();
        const QRect area(option.rect.left() + 8, option.rect.center().y() - 6,
                         qMax(0, qMin(150, option.rect.width() - 16)), 12);
        painter->setPen(QColor(170, 180, 188)); painter->setBrush(QColor(236, 240, 243));
        painter->drawRect(area.adjusted(0, 0, -1, -1));
        QRect filled = area.adjusted(1, 1, -1, -1);
        filled.setWidth(qRound(filled.width() * qBound(0.0, index.data(UsedRole).toDouble(), 1.0)));
        painter->fillRect(filled, index.data(WarningRole).toBool() ? QColor(200, 48, 44) : QColor(35, 145, 196));
        painter->restore();
    }
};
}
#endif
