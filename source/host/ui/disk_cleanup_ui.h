// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_UI_DISK_CLEANUP_UI_H
#define HOST_UI_DISK_CLEANUP_UI_H

class QAction;
class QWidget;

namespace host {
void installDiskCleanup(QWidget* window, QAction* action);
}

#endif
