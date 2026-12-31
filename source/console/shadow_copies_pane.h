// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_SHADOW_COPIES_PANE_H
#define CONSOLE_SHADOW_COPIES_PANE_H
#include "console/inventory_report.h"
#include <QCoreApplication>
#include <QTimer>
#include <QWidget>
class QLabel;
class QScrollArea;
namespace qt_base { class ShadowCopiesWidget; }
namespace console {
class ShadowCopiesPane final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(console::ShadowCopiesPane)
public:
    explicit ShadowCopiesPane(QWidget* parent);
    const std::optional<InventoryTarget>& target() const { return target_; }
    void setTarget(const InventoryTarget* target);
protected:
    void showEvent(QShowEvent*) final;
private:
    void load();
    QLabel* caption_;
    QScrollArea* scroll_;
    qt_base::ShadowCopiesWidget* view_ = nullptr;
    std::optional<InventoryTarget> target_;
    QString previous_name_;
    QTimer timer_;
    bool changing_ = false;
};
}
#endif
