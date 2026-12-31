// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_HOST_PREFERENCES_DIALOG_H
#define CONSOLE_HOST_PREFERENCES_DIALOG_H
#include "console/inventory_report.h"
#include <QVector>

class QWidget;
namespace console {
void openHostPreferences(const InventoryTarget& target, QWidget* parent);
void protectMarkedHosts(const QVector<InventoryTarget>& marked, const QVector<InventoryTarget>& selected, QWidget* parent);
}
#endif
