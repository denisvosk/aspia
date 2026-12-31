// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/ui/shadow_copies_dialog.h"
#include "host/shadow_copies_collector.h"
#include "qt_base/shadow_copies_widget.h"
#include "qt_base/application.h"
#include <QCloseEvent>
#include <QMessageBox>
#include <QTimer>
#include <QScreen>
#include <QScrollArea>
#include <QGuiApplication>
#include <QVBoxLayout>
namespace host {
ShadowCopiesDialog::ShadowCopiesDialog(QWidget* parent) : QDialog(parent),
    collector_(std::make_unique<ShadowCopiesCollector>(qt_base::Application::uiTaskRunner())) {
    setWindowTitle(tr("Shadow copies")); setWindowFlag(Qt::WindowMaximizeButtonHint);
    const auto* screen = QGuiApplication::screenAt((parent ? parent->window()->frameGeometry() : frameGeometry()).center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    resize(QSize(1140, 716).boundedTo(screen->availableGeometry().size() - QSize(36, 76)));
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0);
    widget_ = new qt_base::ShadowCopiesWidget(true, [this](const auto& request, auto callback) {
        const auto result = callback;
        if (!collector_->collect(request, [callback = std::move(callback)](auto report) { callback(report, {}); })) {
            proto::system_info::ShadowCopiesReport report; report.set_status(proto::system_info::ShadowCopiesReport::BUSY); result(report, {});
        }
    }, this);
    auto* scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(widget_);
    layout->addWidget(scroll);
    QTimer::singleShot(0, widget_, [this]() { widget_->refresh(); });
}
ShadowCopiesDialog::~ShadowCopiesDialog() = default;
void ShadowCopiesDialog::closeEvent(QCloseEvent* event) {
    if (widget_->mutationRunning() && QMessageBox::question(this, tr("Operation in progress"),
        tr("The operation may still finish. Close this window?")) != QMessageBox::Yes) { event->ignore(); return; }
    QDialog::closeEvent(event);
}
}
