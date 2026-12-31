// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "console/shadow_copies_pane.h"
#include "console/shadow_copies_request.h"
#include "qt_base/shadow_copies_widget.h"
#include <QLabel>
#include <QMessageBox>
#include <QScrollArea>
#include <QVBoxLayout>

namespace console {
ShadowCopiesPane::ShadowCopiesPane(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    caption_ = new QLabel(this);
    caption_->setTextFormat(Qt::PlainText);
    caption_->setWordWrap(true);
    layout->addWidget(caption_);
    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    layout->addWidget(scroll_, 1);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] { load(); });
    setTarget(nullptr);
}
void ShadowCopiesPane::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!view_ || changing_) timer_.start(0);
}
void ShadowCopiesPane::setTarget(const InventoryTarget* target) {
    timer_.stop();
    target_.reset();
    if (target) target_ = *target;
    changing_ = true;
    // Keep an in-flight write pinned to its original target. The next
    // computer must never inherit either the old table or its actions.
    scroll_->hide();
    caption_->setText(target ? tr("Loading shadow copies for %1…").arg(target->name)
                             : tr("Select a computer."));
    if (view_ || isVisible()) timer_.start(120);
}
void ShadowCopiesPane::load() {
    if (view_ && changing_) {
        if (view_->mutationRunning() || view_->findChild<QMessageBox*>()) {
            caption_->setText(tr("Waiting for the operation on %1 to finish…").arg(previous_name_));
            timer_.start(200);
            return;
        }
        scroll_->takeWidget()->deleteLater();
        view_ = nullptr;
    }
    changing_ = false;
    if (view_ || !isVisible()) return;
    if (!target_) { caption_->setText(tr("Select a computer.")); return; }
    const auto& t = *target_;
    previous_name_ = t.name + QStringLiteral(" [") + t.address + QLatin1Char(']');
    caption_->setText(previous_name_);
    if (!t.online_state) {
        caption_->setText(tr("%1 is offline.").arg(previous_name_)); return;
    }
    if (t.config.username.empty() || t.config.password.empty()) {
        caption_->setText(tr("%1 — Host credentials are missing in the address book.").arg(previous_name_));
        return;
    }
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    view_ = new qt_base::ShadowCopiesWidget(false, [this, content, config = t.config](const auto& request, auto callback) {
        // A modal confirmation can outlive a change of group or credentials.
        if (changing_ || scroll_->widget() != content) {
            callback({}, tr("Selection changed. Refresh the selected computer.")); return;
        }
        auto* work = new ShadowCopiesRequest(config, request, std::move(callback), content);
        work->begin();
    }, content);
    layout->addWidget(view_);
    content->setMinimumSize(view_->minimumSizeHint().expandedTo(QSize(820, 450)));
    scroll_->setWidget(content);
    scroll_->show();
    view_->refresh();
}
}
