// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Presentation for the local Host only. Commands and their checks live in ShadowCopiesWidget.
#include "qt_base/shadow_copies_widget.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTimeEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace qt_base {
namespace {
enum class Glyph { Layers, Clock, Drive, Plus, Folder, Refresh };

QPixmap glyph(Glyph kind, int side, QRgb color = 0x087970) {
    QPixmap pix(side * 2, side * 2);
    pix.setDevicePixelRatio(2);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(side / 24., side / 24.);
    p.setPen(QPen(QColor::fromRgb(color), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    switch (kind) {
        case Glyph::Layers:
            p.drawPolygon(QPolygon({{2, 7}, {12, 2}, {22, 7}, {12, 12}}));
            for (int y : {12, 17}) p.drawPolyline(QPolygon({{2, y}, {12, y+5}, {22, y}}));
            break;
        case Glyph::Drive:
            p.drawPolyline(QPolygon({{2, 13}, {5, 5}, {19, 5}, {22, 13}}));
            p.drawRoundedRect(QRect(2, 12, 20, 7), 2, 2);
            p.drawLine(16, 15, 18, 15);
            break;
        case Glyph::Clock:
            p.drawEllipse(QPoint(12, 12), 9, 9);
            p.drawPolyline(QPolygon({{12, 6}, {12, 12}, {16, 14}}));
            break;
        case Glyph::Plus:
            p.drawLine(4, 12, 20, 12); p.drawLine(12, 4, 12, 20);
            break;
        case Glyph::Folder:
            p.drawPolygon(QPolygon({{2, 5}, {9, 5}, {11, 8}, {21, 8}, {21, 19}, {2, 19}}));
            p.drawLine(2, 11, 21, 11);
            break;
        case Glyph::Refresh:
            p.drawArc(QRect(3, 3, 18, 18), 30 * 16, 285 * 16);
            p.drawPolyline(QPolygon({{20, 2}, {20, 8}, {14, 8}}));
            break;
    }
    return pix;
}

class DriveRows final : public QStyledItemDelegate {
public:
    explicit DriveRows(QWidget* parent) : QStyledItemDelegate(parent),
        disk_(glyph(Glyph::Drive, 22)), clock_(glyph(Glyph::Clock, 16, 0x536982)) {}
    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const override {
        return {180, 3 * opt.fontMetrics.height() + 40};
    }
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        const auto text = [&](int col) { return idx.sibling(idx.row(), col).data().toString(); };
        const QRect cell = opt.rect.adjusted(6, 3, -6, -3);
        const bool current = opt.state & QStyle::State_Selected;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(current ? QColor(111, 204, 191) : QColor(224, 232, 241));
        p->setBrush(current ? QColor(223, 245, 241) : (opt.state & QStyle::State_MouseOver)
            ? QColor(242, 248, 252) : QColor(Qt::white));
        p->drawRoundedRect(cell, 8, 8);
        const int h = opt.fontMetrics.height();
        QRect line = cell.adjusted(13, 10, -13, 0);
        line.setHeight(h + 2);
        QFont bold = opt.font;
        bold.setBold(true);
        p->setFont(bold);
        p->setPen(current ? QColor(0, 98, 91) : QColor(28, 51, 77));
        p->drawPixmap(line.x(), line.center().y() - 10, disk_);
        QString path = text(0);
        if (path.size() == 3 && path.endsWith(QLatin1Char('\\'))) path.chop(1);
        p->drawText(line.adjusted(29, 0, 0, 0), Qt::AlignVCenter,
            p->fontMetrics().elidedText(path + QStringLiteral("  ") + text(1), Qt::ElideRight, line.width()-29));
        p->setFont(opt.font);
        p->setPen(QColor(68, 91, 116));
        line.translate(0, h + 5);
        p->drawText(line, Qt::AlignVCenter, opt.fontMetrics.elidedText(
            idx.data(Qt::UserRole+1).toString(), Qt::ElideRight, line.width()));
        line.translate(0, h + 5);
        p->drawPixmap(line.x(), line.center().y() - 7, clock_);
        p->drawText(line.adjusted(22, 0, 0, 0), Qt::AlignVCenter,
            opt.fontMetrics.elidedText(text(6), Qt::ElideRight, line.width()-22));
        p->restore();
    }
private:
    QPixmap disk_, clock_;
};

// The sortable model retains its ISO timestamps.
class LocalTime final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QString displayText(const QVariant& value, const QLocale& locale) const override {
        const auto text = value.toString();
        const auto stamp = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!stamp.isValid() || locale.language() != QLocale::Russian) return text;
        return stamp.toString(QStringLiteral("dd.MM.yyyy   HH:mm:ss"));
    }
};

class SourceTag final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        auto style = opt;
        initStyleOption(&style, idx);
        style.text.clear();
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &style, p, opt.widget);
        const QString label = idx.data().toString();
        const bool aspia = label == QStringLiteral("Aspia");
        const int width = qMin(opt.rect.width()-12, opt.fontMetrics.horizontalAdvance(label)+20);
        if (width <= 0) return;
        const int height = opt.fontMetrics.height()+6;
        QRect box(opt.rect.left()+6, opt.rect.center().y()-height/2, width, height);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(aspia ? QColor(220, 234, 255) : QColor(236, 240, 246));
        p->drawRoundedRect(box, 6, 6);
        p->setPen(aspia ? QColor(24, 81, 163) : QColor(80, 99, 121));
        p->drawText(box, Qt::AlignCenter, opt.fontMetrics.elidedText(label, Qt::ElideRight, width-6));
        p->restore();
    }
};

QLabel* label(const QString& text, const char* name = "muted") {
    auto* out = new QLabel;
    out->setObjectName(QString::fromLatin1(name));
    out->setTextFormat(Qt::PlainText);
    out->setText(text);
    return out;
}
QVBoxLayout* card(QBoxLayout* parent, int stretch = 0) {
    auto* box = new QFrame;
    box->setObjectName(QStringLiteral("card"));
    auto* body = new QVBoxLayout(box);
    body->setContentsMargins(16, 13, 16, 14);
    body->setSpacing(9);
    parent->addWidget(box, stretch);
    return body;
}
QHBoxLayout* heading(QVBoxLayout* body, const QString& text, Glyph icon) {
    auto* row = new QHBoxLayout;
    auto* pic = new QLabel;
    pic->setPixmap(glyph(icon, 22));
    row->addWidget(pic);
    row->addWidget(label(text, "heading"));
    body->addLayout(row);
    return row;
}
QString taskTime(const std::string& value, const QString& fallback) {
    if (value.empty()) return fallback;
    const auto text = QString::fromStdString(value);
    const auto date = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    return date.isValid() ? date.toString(QStringLiteral("dd.MM.yyyy  HH:mm")) : text;
}
} // namespace

void ShadowCopiesWidget::layoutHost() {
    setObjectName(QStringLiteral("localVss"));
    setAttribute(Qt::WA_StyledBackground);
    QFont base = font();
    if (base.pointSizeF() < 10) base.setPointSize(10);
    setFont(base);
    setStyleSheet(QString::fromLatin1(R"(
        QWidget#localVss { background:#f3f6fa; }
        QLabel,QCheckBox,QTreeWidget { color:#1b334d; }
        QFrame#card { background:white; border:1px solid #dae4ed; border-radius:11px; }
        QFrame#top { background:white; border-bottom:1px solid #dce5ed; }
        QLabel#title { font-size:16pt; font-weight:bold; }
        QLabel#heading { font-size:12pt; font-weight:bold; }
        QLabel#muted { color:#536982; }
        QLabel#badge { color:#076960; background:#e1f6f1; padding:4px 10px; border-radius:7px; }
        QLabel#amount { font-size:13pt; font-weight:bold; color:#08736c; }
        QLabel#logo { background:#def5f1; border-radius:11px; padding:9px; }
        QPushButton { color:#214461; background:white; border:1px solid #bdcede;
            border-radius:6px; padding:7px 13px; min-height:17px; }
        QPushButton#remove { color:#ab453e; border-color:#eccac5; }
        QPushButton:hover { background:#edf7fb; border-color:#90b3cc; }
        QPushButton#remove:hover { background:#fff0eb; }
        QPushButton#primary { background:#087970; color:white; border-color:#087970; font-weight:bold; }
        QPushButton#primary:hover { background:#09675e; }
        QPushButton:pressed { background:#d2edea; }
        QPushButton:focus,QComboBox:focus,QAbstractSpinBox:focus { border-color:#008b81; }
        QPushButton:disabled,QPushButton#primary:disabled,QPushButton#remove:disabled {
            color:#76869a; border-color:#dee5ee; background:#f1f5f9; }
        QComboBox,QAbstractSpinBox { min-height:26px; padding:2px 6px; background:white;
            color:#1b334d; border:1px solid #c0cede; border-radius:5px; }
        QComboBox:disabled,QAbstractSpinBox:disabled,QCheckBox:disabled { color:#8191a4; }
        QCheckBox { spacing:7px; }
        QTreeWidget { border:0; background:white; alternate-background-color:#f8fafd;
            selection-background-color:#dbf3ee; selection-color:#135651; }
        QTreeWidget#history::item { padding:7px 4px; border-bottom:1px solid #edf1f7; }
        QTreeWidget#history::item:hover:!selected { background:#edf6fb; }
        QHeaderView::section { background:#eff4f9; color:#465e79; padding:7px;
            border:0; border-right:1px solid white; }
        QProgressBar { background:#e3ebf2; border:0; border-radius:4px; }
        QProgressBar::chunk { background:#07988b; border-radius:4px; }
    )"));
    auto* main = new QVBoxLayout(this);
    main->setContentsMargins(0, 0, 0, 0);
    main->setSpacing(0);
    main->setSizeConstraint(QLayout::SetMinimumSize);
    auto* top = new QFrame;
    top->setObjectName(QStringLiteral("top"));
    main->addWidget(top);
    auto* bar = new QHBoxLayout(top);
    bar->setContentsMargins(19, 13, 19, 13);
    bar->setSpacing(12);
    auto* mark = label({}, "logo");
    mark->setPixmap(glyph(Glyph::Layers, 30));
    bar->addWidget(mark);
    auto* title = new QVBoxLayout;
    title->setSpacing(2);
    title->addWidget(label(tr("Shadow copies"), "title"));
    drive_name_ = label({});
    drive_name_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title->addWidget(drive_name_);
    bar->addLayout(title, 1);
    drive_status_ = label({}, "muted");
    bar->addWidget(drive_status_);
    refresh_->setIcon(glyph(Glyph::Refresh, 18));
    create_->setIcon(glyph(Glyph::Plus, 18, 0xffffff));
    create_->setObjectName(QStringLiteral("primary"));
    bar->addWidget(refresh_);
    bar->addWidget(create_);

    auto* content = new QHBoxLayout;
    content->setContentsMargins(14, 13, 14, 0);
    content->setSpacing(12);
    main->addLayout(content, 1);
    auto* left = card(content);
    left->parentWidget()->setFixedWidth(qMax(239, fontMetrics().horizontalAdvance(tr("Daily %1").arg(QStringLiteral("00:00"))) + 82));
    left->setContentsMargins(4, 15, 4, 7);
    auto* drives = label(tr("Drives"), "heading");
    drives->setContentsMargins(14, 0, 0, 0);
    left->addWidget(drives);
    volumes_->setObjectName(QStringLiteral("driveList"));
    volumes_->setAccessibleName(tr("Drives"));
    volumes_->setHeaderHidden(true);
    volumes_->setMouseTracking(true);
    volumes_->setVerticalScrollMode(QTreeView::ScrollPerPixel);
    for (int col = 1; col < 8; ++col) volumes_->setColumnHidden(col, true);
    volumes_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    volumes_->setItemDelegate(new DriveRows(volumes_));
    left->addWidget(volumes_, 1);

    auto* details = new QVBoxLayout;
    details->setSpacing(12);
    content->addLayout(details, 1);
    auto* history = card(details, 1);
    auto* tools = heading(history, tr("Snapshot history"), Glyph::Layers);
    summary_->setObjectName(QStringLiteral("badge"));
    tools->addWidget(summary_);
    tools->addStretch();
    browse_->setIcon(glyph(Glyph::Folder, 18));
    tools->addWidget(browse_);
    snapshots_->setObjectName(QStringLiteral("history"));
    snapshots_->setAccessibleName(tr("Snapshot history"));
    snapshots_->setAlternatingRowColors(true);
    snapshots_->setMouseTracking(true);
    snapshots_->setItemDelegateForColumn(1, new SourceTag(snapshots_));
    snapshots_->setItemDelegateForColumn(0, new LocalTime(snapshots_));
    snapshots_->setColumnWidth(0, fontMetrics().horizontalAdvance(QStringLiteral("31.12.2026   00:00:00"))+38);
    snapshots_->setColumnWidth(1, fontMetrics().horizontalAdvance(tr("Unknown"))+48);
    snapshots_->setColumnWidth(2, qMax(fontMetrics().horizontalAdvance(tr("Without application writers")),
        fontMetrics().horizontalAdvance(tr("With application writers")))+42);
    snapshots_->header()->setMinimumSectionSize(92);
    snapshots_->setVerticalScrollMode(QTreeView::ScrollPerPixel);
    snapshots_->setColumnHidden(3, true);
    snapshots_->setMinimumHeight(145);
    history->addWidget(snapshots_, 1);
    auto* id = label({});
    id->setTextInteractionFlags(Qt::TextSelectableByMouse);
    id->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    history->addWidget(id);
    connect(snapshots_, &QTreeWidget::currentItemChanged, this, [this, id]() {
        const auto* row = snapshots_->currentItem();
        id->setText(row ? tr("Snapshot ID") + QStringLiteral("    ") + row->text(3) : QString());
        id->setVisible(row != nullptr);
    });
    id->hide();
    empty_ = label({});
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true);
    empty_->setMinimumHeight(145);
    history->addWidget(empty_, 1);
    connect(snapshots_, &QTreeWidget::itemActivated, this, [this]() { browse_->click(); });

    auto* bottom = new QHBoxLayout;
    bottom->setSpacing(12);
    details->addLayout(bottom);
    auto* space = card(bottom, 2);
    heading(space, tr("Copy storage"), Glyph::Drive)->addStretch();
    storage_ = label({}, "amount");
    storage_->setWordWrap(true);
    space->addWidget(storage_);
    usage_ = new QProgressBar;
    usage_->setAccessibleName(tr("Storage usage"));
    usage_->setTextVisible(false);
    usage_->setFixedHeight(8);
    usage_->setRange(0, 1000);
    space->addWidget(usage_);
    allocated_ = label({});
    allocated_->setWordWrap(true);
    space->addWidget(allocated_);
    space->addStretch();
    auto* change = new QHBoxLayout;
    change->addWidget(label(tr("Limit")));
    limit_->setAccessibleName(tr("Storage limit"));
    change->addWidget(limit_, 1);
    change->addWidget(limit_unit_);
    space->addLayout(change);
    space->addWidget(save_limit_);

    auto* schedule = card(bottom, 3);
    heading(schedule, tr("Aspia schedule"), Glyph::Clock)->addStretch();
    auto* timing = new QHBoxLayout;
    timing->addWidget(enabled_);
    timing->addWidget(time_);
    timing->addWidget(label(tr("Local time")));
    timing->addStretch();
    schedule->addLayout(timing);
    schedule->addWidget(catch_up_);
    schedule_info_->setObjectName(QStringLiteral("muted"));
    schedule_info_->setMinimumHeight(fontMetrics().lineSpacing()*2 + 5);
    schedule->addWidget(schedule_info_);
    schedule->addStretch();
    auto* actions = new QHBoxLayout;
    delete_schedule_->setObjectName(QStringLiteral("remove"));
    actions->addWidget(apply_);
    actions->addWidget(delete_schedule_);
    schedule->addLayout(actions);
    auto* foot = new QHBoxLayout;
    foot->setContentsMargins(18, 9, 18, 11);
    foot->setSpacing(18);
    main->addLayout(foot);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    foot->addWidget(status_, 1);
    auto* hint = label(tr("Storage is shared. Turning off the schedule keeps your copies."));
    hint->setToolTip(tr("Includes existing Windows and other software copies. Storage is shared per volume. Turning off the Aspia schedule keeps existing copies."));
    hint->setWordWrap(true);
    hint->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    foot->addWidget(hint, 2);
    for (auto* button : findChildren<QPushButton*>()) button->setAutoDefault(false);
    updateHost();
}

void ShadowCopiesWidget::updateHost() {
    const auto* v = selectedVolume();
    const auto* item = volumes_->currentItem();
    const bool any = snapshots_->topLevelItemCount() > 0;
    snapshots_->setVisible(any);
    empty_->setVisible(!any);
    summary_->setVisible(v != nullptr);
    usage_->hide();
    usage_->reset();
    schedule_info_->setToolTip({});
    if (!v || !item) {
        for (auto* field : {drive_name_, drive_status_, storage_, allocated_}) {
            field->clear();
            field->setToolTip({});
        }
        empty_->setText(tr("Select a drive to view its copies."));
        return;
    }
    QStringList fields{item->text(0), item->text(1)};
    if (!v->file_system().empty()) fields << QString::fromStdString(v->file_system());
    drive_name_->setText(fields.join(QStringLiteral("   ·   ")));
    drive_name_->setToolTip(item->toolTip(0));
    drive_status_->setText(!v->support_known() ? tr("Creation not verified") :
        v->supported() ? tr("Creation available") : tr("Creation unavailable"));
    drive_status_->setToolTip(item->toolTip(7));
    drive_status_->setStyleSheet(v->support_known() && v->supported()
        ? QStringLiteral("color:#087970;") : QStringLiteral("color:#965324;"));
    empty_->setText(v->snapshots_known() && !v->snapshot_count() && !report_.truncated()
        ? tr("There are no copies on this drive yet.") : tr("Snapshot list is incomplete"));
    if (!v->storage_known()) {
        storage_->setText(tr("Storage unknown"));
        allocated_->clear();
    } else {
        const bool finite = !v->unlimited() && v->maximum_bytes();
        storage_->setText(finite ? tr("%1 of %2").arg(item->text(3), item->text(5)) : item->text(5));
        allocated_->setText(finite ? tr("Allocated by Windows: %1").arg(item->text(4)) :
            tr("Used %1 · Allocated %2").arg(item->text(3), item->text(4)));
        if (finite) {
            const double fraction = double(v->used_bytes()) / double(v->maximum_bytes());
            usage_->setValue(qRound(1000 * qBound(0., fraction, 1.)));
            usage_->setStyleSheet(fraction >= 0.9 ? QStringLiteral("QProgressBar::chunk {background:#d97632;}") : QString());
            usage_->show();
        }
    }
    schedule_info_->setToolTip(schedule_info_->text().toHtmlEscaped());
    if (!v->schedule_known()) {
        QString reason = tr("Schedule not verified. Editing is locked. See details in the tooltip.");
        if (v->native_error()) reason += QStringLiteral(" (0x%1)").arg(v->native_error(), 8, 16, QLatin1Char('0'));
        schedule_info_->setText(reason);
    } else if (v->schedule_present() && v->schedule_enabled()) {
        const auto result = !v->schedule_last_result_known() ? tr("Unknown") :
            v->schedule_last_result() ? QStringLiteral("0x%1").arg(v->schedule_last_result(), 8, 16, QLatin1Char('0')) : tr("Success");
        schedule_info_->setText(tr("Next run   %1\nLast run    %2  ·  %3")
            .arg(taskTime(v->next_run_local(), tr("Unknown")), taskTime(v->last_run_local(), tr("Never")), result));
    }
}
} // namespace qt_base
