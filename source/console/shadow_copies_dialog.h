// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_SHADOW_COPIES_DIALOG_H
#define CONSOLE_SHADOW_COPIES_DIALOG_H
#include "console/inventory_report.h"
class QWidget;
namespace console {
void showShadowCopiesDialog(const InventoryTarget& target, QWidget* parent);
}
#endif
