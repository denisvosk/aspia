// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/shadow_copies_dialog.h"
#include "console/shadow_copies_request.h"
#include "qt_base/shadow_copies_widget.h"
#include <QCloseEvent>
#include <QDialog>
#include <QCoreApplication>
#include <QMessageBox>
#include <QTimer>
#include <QVBoxLayout>
namespace console {
namespace {
class Dialog final : public QDialog {
public:
    static QString tr(const char* text) { return QCoreApplication::translate("console::ShadowCopiesDialog", text); }
    Dialog(const InventoryTarget& target, QWidget* parent) : QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose); setWindowTitle(tr("Shadow copies — %1").arg(target.name)); resize(1100, 650);
        auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0);
        widget_ = new qt_base::ShadowCopiesWidget(false, [this, config = target.config](const auto& request, auto callback) {
            auto* work = new ShadowCopiesRequest(config, request, std::move(callback), this); work->begin();
        }, this);
        layout->addWidget(widget_); QTimer::singleShot(0, widget_, [this]() { widget_->refresh(); });
    }
    void closeEvent(QCloseEvent* event) final {
        if (widget_->mutationRunning() && QMessageBox::question(this, tr("Operation in progress"),
            tr("The operation may still finish on the Host. Close this window?")) != QMessageBox::Yes) { event->ignore(); return; }
        QDialog::closeEvent(event);
    }
private:
    qt_base::ShadowCopiesWidget* widget_ = nullptr;
};
}
void showShadowCopiesDialog(const InventoryTarget& target, QWidget* parent) { (new Dialog(target, parent))->show(); }
}
