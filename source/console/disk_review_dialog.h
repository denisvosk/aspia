// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DISK_REVIEW_DIALOG_H
#define CONSOLE_DISK_REVIEW_DIALOG_H
#include "common/diagnostic_policy.h"
#include "console/diagnostic_report.h"
#include "console/diagnostic_request.h"
#include "console/display_units.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace console {
// The selected computer is fixed for this window. Results are not cached or
// included in the ordinary scheduled diagnostics, exports or address book.
class DiskReviewDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(console::DiskReviewDialog)
    using Report = proto::system_info::DiagnosticsReport;
    using Item = proto::system_info::DiskReview::Item;
    QComboBox* filter_ = new QComboBox(this);
    QLineEdit* search_ = new QLineEdit(this);
    QTreeWidget* list_ = new QTreeWidget(this);
    QLabel* status_ = new QLabel(this);

    static QString label(Item::Kind kind) {
        switch (kind) {
            case Item::EXACT_COPY: return tr("Identical files");
            case Item::SIMILAR_FOLDER: return tr("Similar folders");
            case Item::LARGE: return tr("Large files");
            case Item::VIDEO: return tr("Videos");
            case Item::PHOTOS: return tr("Photo folders");
            case Item::ARCHIVE: return tr("Archives and images");
            case Item::INSTALLER: return tr("Installers");
            case Item::OLD: return tr("Over 3 years old");
            case Item::TEMP: return tr("Temporary files");
            case Item::CACHE: return tr("Browser cache");
            case Item::SAME_SIZE: return tr("Same size only");
            default: return {};
        }
    }

    void filter() {
        const auto text = search_->text().trimmed();
        const int kind = filter_->currentData().toInt();
        QSet<uint> groups;
        for (int i = 0; i < list_->topLevelItemCount(); ++i) {
            auto* row = list_->topLevelItem(i);
            const auto group = row->data(0, Qt::UserRole).toUInt();
            if (group && row->text(5).contains(text, Qt::CaseInsensitive)) groups.insert(group);
        }
        list_->clearSelection();
        for (int i = 0; i < list_->topLevelItemCount(); ++i) {
            auto* row = list_->topLevelItem(i);
            const auto group = row->data(0, Qt::UserRole).toUInt();
            row->setHidden((kind && row->data(1, Qt::UserRole).toInt() != kind) ||
                !(group ? groups.contains(group) : row->text(5).contains(text, Qt::CaseInsensitive)));
        }
    }

    void populate(const Report& report, const QString& error) {
        if (!error.isEmpty()) { status_->setText(error); return; }
        if (report.status() == Report::DISABLED) {
            status_->setText(tr("Enable on-demand file review in Host settings, save and try again."));
            return;
        }
        if (report.status() != Report::SUCCESS || !report.has_disk_review()) {
            status_->setText(report.status() == Report::UNAVAILABLE || report.status() == Report::SUCCESS ?
                tr("Review unavailable. Check the Host version and try again.") : diagnosticStatus(report.status()));
            return;
        }
        const auto& review = report.disk_review();
        QSet<int> kinds;
        uint32_t previous = 0;
        bool band = false;
        for (const auto& file : review.items()) {
            const QString title = label(file.kind());
            if (title.isEmpty() || file.path().empty() || file.path().size() > 2000) continue;
            const auto path = QString::fromStdString(file.path());
            const auto group = file.group_id();
            if (!kinds.contains(file.kind())) {
                filter_->addItem(title, int(file.kind()));
                kinds.insert(file.kind());
            }
            const auto date = file.modified_utc() > 0 ?
                QDateTime::fromSecsSinceEpoch(file.modified_utc()).toString(Qt::ISODate) : QString();
            auto* row = new QTreeWidgetItem(list_, {group ? QString::number(group) : QString(), title,
                displayBytes(file.size_bytes()), QString::number(file.files()), date.left(10), path});
            row->setData(0, Qt::UserRole, group);
            row->setData(1, Qt::UserRole, int(file.kind()));
            row->setToolTip(5, QStringLiteral("<qt>%1</qt>").arg(path.toHtmlEscaped()));
            if (!group || group != previous) band = !band;
            previous = group;
            if (band) for (int col = 0; col < list_->columnCount(); ++col)
                row->setBackground(col, palette().alternateBase());
        }
        status_->setText(tr("Files: %1   Folders: %2   Skipped: %3   Rows: %4")
            .arg(review.files_seen()).arg(review.folders_seen()).arg(review.skipped()).arg(list_->topLevelItemCount())
            + (review.limited() ? tr("   Limited review: some results or comparisons were omitted.") : QString()));
        filter();
    }
public:
    DiskReviewDialog(QWidget* parent, const client::Config& config, const QString& name) : QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Disk review — %1").arg(name));
        resize(1080, 560);
        auto* layout = new QVBoxLayout(this);
        auto* filters = new QHBoxLayout;
        filter_->addItem(tr("All categories"), 0);
        search_->setPlaceholderText(tr("Find a path. Matching groups are shown in full."));
        filters->addWidget(filter_); filters->addWidget(search_, 1);
        layout->addLayout(filters);
        list_->setRootIsDecorated(false);
        list_->setUniformRowHeights(true);
        list_->setHeaderLabels({tr("Group"), tr("Category"), tr("Size"), tr("Files"), tr("Modified"), tr("Path on Host")});
        list_->setColumnWidth(0, 75); list_->setColumnWidth(1, 200);
        list_->setColumnWidth(2, 110); list_->setColumnWidth(3, 85);
        list_->setColumnWidth(4, 110); list_->setColumnWidth(5, 600);
        layout->addWidget(list_);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        status_->setText(tr("Reviewing local profile folders and caches. No files are deleted."));
        layout->addWidget(status_);
        auto* hint = new QLabel(tr("Identical files were compared byte by byte. Similar folders match by file paths and sizes only. "
            "User files: from 10 MiB, other large files: from 100 MiB. Cache and temporary files: older than 7 days. Categories overlap."), this);
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        auto* copy = buttons->addButton(tr("Copy path"), QDialogButtonBox::ActionRole);
        copy->setEnabled(false);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(filter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { filter(); });
        connect(search_, &QLineEdit::textChanged, this, [this] { filter(); });
        connect(list_, &QTreeWidget::itemSelectionChanged, this, [this, copy] {
            copy->setEnabled(!list_->selectedItems().isEmpty());
        });
        connect(copy, &QPushButton::clicked, this, [this] {
            if (const auto* row = list_->currentItem(); row && row->isSelected() && !row->isHidden())
                QApplication::clipboard()->setText(row->text(5));
        });
        proto::system_info::DiagnosticsRequest request;
        request.set_channel(common::diagnostics::kDiskReviewChannel);
        auto* task = new DiagnosticRequest(config, request,
            [this](const Report& r, const QString& error) { populate(r, error); }, this);
        task->begin();
    }
};
}
#endif
