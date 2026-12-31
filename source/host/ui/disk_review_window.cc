// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/ui/disk_review_window.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QGuiApplication>
#include <QLabel>
#include <QListWidget>
#include <QListView>
#include <QStyledItemDelegate>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

namespace host {
using namespace disk_review;
namespace {
bool folderKind(Kind kind) {
    return kind == Kind::Temp || kind == Kind::Cache || kind == Kind::SimilarFolder || kind == Kind::Photos;
}
QLabel* textLabel(const QString& text, int extra = 0, bool bold = false, bool muted = false) {
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setText(text);
    QFont font = QApplication::font();
    font.setPointSizeF(qMax(10., font.pointSizeF()) + extra);
    font.setBold(bold);
    label->setFont(font);
    if (muted) label->setStyleSheet(QStringLiteral("color:#52657a"));
    return label;
}
QPushButton* button(const QString& text) {
    auto* b = new QPushButton(text);
    b->setAutoDefault(false);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}
enum class Symbol { Drive, Folder, File, Copy, Done, Refresh };
QPixmap glyph(Symbol type, int size, const QString& extension = {}) {
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(size / 32., size / 32.);
    const QColor teal(11, 117, 111);
    p.setPen(Qt::NoPen);
    if (type == Symbol::Drive) {
        p.setBrush(QColor(220, 244, 241));
        p.drawRoundedRect(0, 0, 32, 32, 8, 8);
        p.setBrush(teal);
        p.drawRoundedRect(5, 15, 22, 9, 2, 2);
        p.setBrush(QColor(32, 161, 150));
        p.drawPolygon(QPolygon({QPoint(5, 16), QPoint(9, 8), QPoint(23, 8), QPoint(27, 16)}));
        p.setBrush(Qt::white);
        p.drawEllipse(21, 18, 3, 3);
        p.drawRoundedRect(8, 19, 9, 1, 1, 1);
    } else if (type == Symbol::Folder) {
        p.setBrush(QColor(222, 147, 30));
        p.drawRoundedRect(1, 6, 14, 8, 2, 2);
        p.drawRoundedRect(1, 9, 30, 17, 2, 2);
        p.setBrush(QColor(255, 199, 80));
        p.drawRoundedRect(1, 12, 30, 15, 2, 2);
    } else if (type == Symbol::File) {
        QColor ink(46, 99, 174);
        if (extension == QStringLiteral("PDF")) ink = QColor(184, 67, 63);
        else if (extension == QStringLiteral("ZIP") || extension == QStringLiteral("RAR") ||
                 extension == QStringLiteral("7Z")) ink = QColor(137, 82, 181);
        else if (extension == QStringLiteral("MP4") || extension == QStringLiteral("MKV")) ink = teal;
        p.setBrush(ink.lighter(180));
        p.drawRoundedRect(5, 1, 22, 30, 3, 3);
        p.setBrush(ink);
        p.drawRoundedRect(2, 13, 28, 13, 3, 3);
        p.setPen(Qt::white);
        QFont small = p.font(); small.setPixelSize(8); small.setBold(true); p.setFont(small);
        p.drawText(QRect(2, 13, 28, 13), Qt::AlignCenter, extension.isEmpty() ? QStringLiteral("···") : extension.left(4));
    } else {
        p.setPen(QPen(type == Symbol::Refresh ? Qt::white : teal, 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (type == Symbol::Copy) {
            p.drawRoundedRect(11, 11, 16, 17, 3, 3);
            p.drawPolyline(QPolygon({QPoint(6, 21), QPoint(5, 21), QPoint(5, 5), QPoint(20, 5), QPoint(20, 6)}));
        } else if (type == Symbol::Done) {
            p.drawPolyline(QPolygon({QPoint(5, 16), QPoint(13, 24), QPoint(27, 8)}));
        } else {
            p.drawArc(5, 5, 22, 22, 40 * 16, 286 * 16);
            p.drawPolyline(QPolygon({QPoint(25, 3), QPoint(25, 11), QPoint(17, 11)}));
        }
    }
    return pm;
}
// A short title fits even on the compact toolbar. The popup gives each
// volume a second line for its capacity and a separate usage bar.
class DriveDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& o, const QModelIndex& idx) const final {
        return {340, idx.data(Qt::UserRole).isValid() ? o.fontMetrics.height() * 2 + 24
                                                     : o.fontMetrics.height() + 18};
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& o, const QModelIndex& idx) const final {
        const auto capacity = idx.data(Qt::UserRole);
        const auto title = idx.data(Qt::DisplayRole).toString();
        painter->save();
        painter->setClipRect(o.rect);
        painter->fillRect(o.rect, o.state & QStyle::State_Selected ? QColor(221, 244, 239) : Qt::white);
        const auto inner = o.rect.adjusted(12, 6, -12, -6);
        if (!capacity.isValid()) {
            painter->setPen(QColor(8, 110, 102));
            painter->drawText(inner, Qt::AlignCenter, title);
        } else {
            const int height = o.fontMetrics.height();
            const int left = inner.left() + 42;
            const int width = qMax(0, inner.width() - 42);
            painter->drawPixmap(inner.left(), inner.center().y() - 16, glyph(Symbol::Drive, 32));
            QFont bold = o.font; bold.setBold(true);
            painter->setFont(bold);
            painter->setPen(QColor(24, 54, 75));
            painter->drawText(QRect(left, inner.top(), width, height), Qt::AlignVCenter | Qt::AlignLeft,
                painter->fontMetrics().elidedText(title, Qt::ElideRight, width));
            painter->setFont(o.font);
            painter->setPen(QColor(82, 100, 122));
            painter->drawText(QRect(left, inner.top() + height + 1, width, height), Qt::AlignVCenter | Qt::AlignLeft,
                o.fontMetrics.elidedText(capacity.toString(), Qt::ElideRight, width));
            const double used = idx.data(Qt::UserRole + 1).toDouble();
            const QRect track(left, inner.bottom() - 5, width, 5);
            painter->fillRect(track, QColor(219, 228, 237));
            painter->fillRect(QRect(track.topLeft(), QSize(qRound(used * width), 5)),
                used > .90 ? QColor(215, 99, 71) : QColor(15, 147, 134));
        }
        painter->restore();
    }
};
// Keep full names accessible while allowing long paths to shrink. Paint
// plain text so file names containing HTML or ampersands are literal.
class FileName final : public QWidget {
public:
    FileName(const QString& name, const QString& directory, const QString& path, QPushButton* open)
        : name_(name), directory_(directory), open_(open) {
        setToolTip(QStringLiteral("<qt>%1</qt>").arg(path.toHtmlEscaped()));
        setAccessibleName(path);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setMinimumWidth(75);
    }
    QSize sizeHint() const final { return {100, fontMetrics().height() * 2 + 6}; }
    void mouseDoubleClickEvent(QMouseEvent* event) final {
        if (event->button() == Qt::LeftButton) open_->click();
    }
    void paintEvent(QPaintEvent*) final {
        QPainter painter(this);
        QFont title = font(); title.setBold(true);
        painter.setFont(title);
        painter.setPen(QColor(26, 47, 68));
        const int half = height() / 2;
        painter.drawText(0, 0, width(), half, Qt::AlignLeft | Qt::AlignVCenter,
            painter.fontMetrics().elidedText(name_, Qt::ElideMiddle, width()));
        painter.setFont(font());
        painter.setPen(QColor(85, 104, 126));
        painter.drawText(0, half + 1, width(), half, Qt::AlignLeft | Qt::AlignVCenter,
            painter.fontMetrics().elidedText(directory_, Qt::ElideMiddle, width()));
    }
private:
    QString name_, directory_;
    QPushButton* open_;
};
}
QString DiskReviewWindow::bytes(uint64_t n) {
    double size = static_cast<double>(n);
    int unit = 0;
    while (size >= 1024 && unit < 4) { size /= 1024; ++unit; }
    const QString units[] = {tr("B"), tr("KB"), tr("MB"), tr("GB"), tr("TB")};
    return QLocale().toString(size, 'f', unit && size < 100 ? 1 : 0) +
        QLatin1Char(' ') + units[unit];
}
QString DiskReviewWindow::label(Kind kind) {
    switch (kind) {
        case Kind::Duplicate: return tr("Identical files");
        case Kind::SimilarFolder: return tr("Similar folders");
        case Kind::Large: return tr("Large files");
        case Kind::Video: return tr("Videos");
        case Kind::Photos: return tr("Photo folders");
        case Kind::Archive: return tr("Archives and images");
        case Kind::OldArchive: return tr("Old archives");
        case Kind::Installer: return tr("Installers");
        case Kind::Old: return tr("Over 3 years old");
        case Kind::Temp: return tr("Temporary files");
        case Kind::Cache: return tr("Browser cache");
        case Kind::SameSize: return tr("Same size only");
    }
    return {};
}
QString DiskReviewWindow::spaceText(const Volume& v) {
    return tr("%1 free of %2").arg(bytes(v.available), bytes(v.total));
}

Locations DiskReviewWindow::locations(const Group& group) {
    Locations paths;
    for (const auto& file : group.rows) {
        if (folderKind(group.kind)) paths.try_emplace(file.path);
        else {
            const auto split = file.path.rfind(L'\\');
            if (split != std::wstring::npos)
                paths[file.path.substr(0, split == 2 ? 3 : split)].push_back(file.path);
        }
    }
    return paths;
}
DiskReviewWindow::DiskReviewWindow(QWidget* owner, bool reminders) : QDialog(owner) {
    setWindowTitle(tr("Free up disk space"));
    setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);
    auto ui = font();
    ui.setPointSizeF(qMax(10., ui.pointSizeF()));
    setFont(ui);
    setStyleSheet(QStringLiteral(
        "QDialog {background:#f3f6fa;} QLabel, QCheckBox {color:#1b3249;}"
        "QFrame#top, QFrame#bottom, QWidget#side {background:white;}"
        "QFrame#top {border-bottom:1px solid #dfe6ee;} QFrame#bottom {border-top:1px solid #dfe6ee;}"
        "QWidget#side {border-right:1px solid #dfe6ee;}"
        "QListWidget {background:white; border:0;outline:none; color:#344960;}"
        "QListWidget::item {border-radius:7px; padding:6px 9px; margin:2px 6px;}"
        "QListWidget::item:hover {background:#f0f5f9;}"
        "QListWidget::item:selected {color:#09605c; background:#daf3ee;}"
        "QListWidget::item:focus {border:1px solid #139083;}"
        "QPushButton {color:#20445a; background:white; border:1px solid #c6d3e0; border-radius:6px; padding:6px 10px;}"
        "QPushButton:hover {background:#e8f4f4; border-color:#68aaa8;}"
        "QPushButton:pressed {background:#d5eceb;}"
        "QPushButton#primary {background:#087970; color:white; border-color:#087970; font-weight:bold; padding:9px 16px;}"
        "QPushButton#primary:hover {background:#08655e;}"
        "QPushButton#primary:disabled {background:#91b5b4; border-color:#91b5b4;}"
        "QPushButton#copy {padding:5px; background:transparent; border-color:transparent;}"
        "QPushButton#copy:hover {background:#e1f4ef;}"
        "QPushButton:focus, QPushButton#copy:focus {border:1px solid #247abd;}"
        "QScrollArea {border:0;} QProgressBar {background:#e4ebf1;border:0;border-radius:4px;}"
        "QProgressBar::chunk {background:#0f9386;border-radius:4px;}"
        "QComboBox {padding:5px 8px;}"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
    auto* top = new QFrame; top->setObjectName(QStringLiteral("top"));
    auto* bar = new QHBoxLayout(top);
    bar->setContentsMargins(20, 14, 20, 14); bar->setSpacing(14);
    auto* icon = new QLabel;
    icon->setPixmap(glyph(Symbol::Drive, 46));
    bar->addWidget(icon);
    auto* meter = new QVBoxLayout;
    auto* line = new QHBoxLayout;
    picker_ = new QComboBox;
    picker_->setObjectName(QStringLiteral("drivePicker"));
    picker_->setAccessibleName(tr("Choose a drive"));
    picker_->setCursor(Qt::PointingHandCursor);
    picker_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    picker_->setMinimumWidth(146);
    picker_->setMaximumWidth(360);
    picker_->setFocusPolicy(Qt::StrongFocus);
    picker_->setStyleSheet(QStringLiteral(
        "QComboBox#drivePicker {color:#135b59; font-weight:bold; padding:4px 8px;}"
        "QListView {background:white; border:1px solid #c1d0d9; outline:none;}"));
    auto* view = new QListView;
    view->setMinimumWidth(qMax(350, fontMetrics().averageCharWidth() * 44));
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    picker_->setView(view);
    picker_->setItemDelegate(new DriveDelegate(picker_));
    picker_->setMaxVisibleItems(7);
    free_ = textLabel({}, 0, false, true);
    line->addWidget(picker_, 1); line->addSpacing(10);
    line->addWidget(free_, 0, Qt::AlignRight);
    meter->addLayout(line);
    capacity_ = new QProgressBar; capacity_->setRange(0, 1000);
    capacity_->setFixedHeight(8); capacity_->setTextVisible(false);
    meter->addWidget(capacity_);
    bar->addLayout(meter, 1);
    bar->addSpacing(8);
    refresh_ = button(tr("Check again")); refresh_->setObjectName(QStringLiteral("primary"));
    refresh_->setIcon(glyph(Symbol::Refresh, 18));
    bar->addWidget(refresh_);
    layout->addWidget(top);
    auto* body = new QHBoxLayout; body->setSpacing(0);
    layout->addLayout(body, 1);
    sidebar_ = new QWidget; sidebar_->setObjectName(QStringLiteral("side"));
    auto* side = new QVBoxLayout(sidebar_);
    side->setContentsMargins(4, 15, 4, 8);
    auto* cap = textLabel(tr("Categories"), 1, true); cap->setIndent(15);
    side->addWidget(cap);
    categories_ = new QListWidget;
    categories_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    categories_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    categories_->setCursor(Qt::PointingHandCursor);
    categories_->setAccessibleName(tr("Categories"));
    side->addWidget(categories_, 1);
    auto* note = textLabel(tr("A file may appear in several categories."), 0, false, true);
    note->setWordWrap(true); note->setMargin(11);
    side->addWidget(note);
    sidebar_->setFixedWidth(260);
    body->addWidget(sidebar_);
    auto* right = new QVBoxLayout;
    right->setContentsMargins(18, 14, 16, 10); right->setSpacing(10);
    body->addLayout(right, 1);
    compact_ = new QComboBox; compact_->setObjectName(QStringLiteral("categoryPicker"));
    compact_->setAccessibleName(tr("Categories"));
    compact_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    compact_->hide();
    right->addWidget(compact_);
    auto* titles = new QHBoxLayout;
    heading_ = textLabel({}, 4, true);
    heading_->setWordWrap(true);
    titles->addWidget(heading_, 1);
    total_ = textLabel({}, 1, true);
    total_->setStyleSheet(QStringLiteral("color:#08665f;"));
    titles->addWidget(total_);
    right->addLayout(titles);
    hint_ = textLabel({}, 0, false, true); hint_->setWordWrap(true);
    right->addWidget(hint_);
    list_ = new QScrollArea; list_->setWidgetResizable(true);
    list_->setStyleSheet(QStringLiteral("QScrollArea, QScrollArea > QWidget > QWidget {background:#f3f6fa;}"));
    list_->setFrameShape(QFrame::NoFrame);
    right->addWidget(list_, 1);
    auto* bottom = new QFrame; bottom->setObjectName(QStringLiteral("bottom"));
    auto* footer = new QHBoxLayout(bottom);
    footer->setContentsMargins(18, 10, 18, 10); footer->setSpacing(18);
    auto* enabled = new QCheckBox(tr("Remind me about the Windows drive"));
    enabled->setChecked(reminders); footer->addWidget(enabled);
    status_ = textLabel({}, 0, false, true);
    status_->setWordWrap(true); status_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    footer->addWidget(status_, 1);
    auto* close = button(tr("Close")); close->setMinimumWidth(90);
    footer->addWidget(close); layout->addWidget(bottom);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(enabled, &QCheckBox::toggled, this, [this](bool on) { if (remindersChanged) remindersChanged(on); });
    connect(refresh_, &QPushButton::clicked, this, [this] { if (rescan) rescan(); });
    connect(picker_, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        if (index >= 0 && size_t(index) < drives_.size()) {
            const auto v = drives_[size_t(index)];
            if (!current_.sameMedia(v) && selectDrive) selectDrive(v);
        } else {
            updatePicker();
            if (reloadDrives) reloadDrives();
        }
    });
    connect(categories_, &QListWidget::currentRowChanged, this, [this](int index) {
        const QSignalBlocker block(compact_); compact_->setCurrentIndex(index); showCategory(index);
    });
    connect(compact_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int row) { categories_->setCurrentRow(row); });
    const auto* screen = owner ? QGuiApplication::screenAt(owner->mapToGlobal(owner->rect().center())) : nullptr;
    if (!screen) screen = QGuiApplication::primaryScreen();
    const auto available = screen ? screen->availableGeometry().size() : QSize(1200, 850);
    resize(QSize(1140, 740).boundedTo(available - QSize(36, 76)));
}
void DiskReviewWindow::resizeEvent(QResizeEvent* event) {
    QDialog::resizeEvent(event);
    const bool wide = width() >= sidebar_->width() + qMax(640, fontMetrics().averageCharWidth() * 79);
    sidebar_->setVisible(wide);
    compact_->setVisible(!wide && compact_->count() > 0);
}
void DiskReviewWindow::setDrives(std::vector<Volume> drives) {
    drives_ = std::move(drives);
    updatePicker();
}
void DiskReviewWindow::updatePicker() {
    if (picker_->view()->isVisible()) picker_->hidePopup();
    const QSignalBlocker block(picker_);
    picker_->clear();
    int index = -1;
    for (const auto& v : drives_) {
        QString name = tr("Drive %1:").arg(QChar(ushort(v.letter)));
        const auto label = QString::fromStdWString(v.label).simplified();
        if (!label.isEmpty()) name += QStringLiteral("  ·  ") + label;
        else if (v.system) name += QStringLiteral("  ·  ") + tr("System");
        else if (v.removable) name += QStringLiteral("  ·  ") + tr("Removable");
        picker_->addItem(name, spaceText(v));
        const int row = picker_->count() - 1;
        const double used = v.total ? 1. - double((std::min)(v.available, v.total)) / double(v.total) : 0.;
        picker_->setItemData(row, used, Qt::UserRole + 1);
        picker_->setItemData(row, name.toHtmlEscaped(), Qt::ToolTipRole);
        if (current_.sameMedia(v)) index = row;
    }
    if (index < 0) {
        index = picker_->count();
        picker_->addItem(current_.letter ? tr("Drive %1: unavailable").arg(QChar(ushort(current_.letter))) :
                                      tr("Choose a drive"));
    }
    picker_->addItem(tr("Refresh drive list"));
    picker_->setCurrentIndex(index);
    picker_->setToolTip(tr("Choose a drive to start checking it."));
}
void DiskReviewWindow::drive(const Volume& v) {
    if (current_.letter != v.letter) selected_ = Kind::Duplicate;
    current_ = v;
    if (v.total) {
        const auto it = std::find_if(drives_.begin(), drives_.end(), [&v](const auto& d) { return d.letter == v.letter; });
        if (it == drives_.end()) drives_.push_back(v);
        else *it = v;
    }
    updatePicker();
    free_->setText(v.total ? spaceText(v) : QString());
    capacity_->setVisible(v.total != 0);
    if (!v.total) return;
    const auto used = 1. - double((std::min)(v.available, v.total)) / double(v.total);
    capacity_->setValue(qRound(used * 1000));
    capacity_->setStyleSheet(v.below(10) ? QStringLiteral("QProgressBar::chunk {background:#d76347;}") : QString());
}
void DiskReviewWindow::clearResults() {
    const QSignalBlocker block(categories_), comboBlock(compact_);
    categories_->clear(); compact_->clear(); compact_->hide();
    results_ = {};
    list_->setWidget(new QWidget);
    total_->clear();
}
void DiskReviewWindow::unavailable(wchar_t letter) {
    clearResults();
    Volume missing; missing.letter = letter;
    drives_.erase(std::remove_if(drives_.begin(), drives_.end(),
        [letter](const auto& v) { return v.letter == letter; }), drives_.end());
    drive(missing);
    refresh_->setEnabled(true);
    refresh_->setText(tr("Refresh drive list"));
    heading_->setText(tr("Drive unavailable"));
    hint_->setText(tr("Check the connection and permissions. Select a drive again to start a new check."));
    status_->clear(); status_->setToolTip(QString());
}
void DiskReviewWindow::searching(const Volume& volume) {
    drive(volume);
    clearResults();
    refresh_->setText(tr("Checking…"));
    refresh_->setEnabled(false);
    heading_->setText(tr("Checking drive %1:").arg(QChar(ushort(volume.letter))));
    hint_->setText(tr("Only accessible folders on the selected drive are checked. No files are deleted."));
    status_->setStyleSheet(QStringLiteral("color:#52657a"));
    status_->setToolTip(QString());
    status_->setText(tr("Choose another drive or close the window to stop this check."));
}
void DiskReviewWindow::display(LocalReview results, const Volume& volume, qint64 elapsed) {
    drive(volume);
    refresh_->setText(tr("Check again"));
    refresh_->setEnabled(true);
    results_ = std::move(results);
    int index = 0, widthNeeded = 240;
    {
        const QSignalBlocker block(categories_), comboBlock(compact_);
        categories_->clear(); compact_->clear();
        for (const auto& pair : results_.sizes) {
            const auto title = label(pair.first);
            const auto size = bytes(pair.second);
            auto* item = new QListWidgetItem(title + QLatin1Char('\n') + size, categories_);
            item->setData(Qt::UserRole, int(pair.first));
            item->setToolTip(tr("%1 — %2").arg(title, size));
            compact_->addItem(item->toolTip(), int(pair.first));
            widthNeeded = qMax(widthNeeded, categories_->fontMetrics().horizontalAdvance(title) + 52 +
                style()->pixelMetric(QStyle::PM_ScrollBarExtent));
            if (pair.first == selected_) index = categories_->count() - 1;
        }
    }
    sidebar_->setFixedWidth(widthNeeded);
    const bool wide = width() >= widthNeeded + qMax(640, fontMetrics().averageCharWidth() * 79);
    sidebar_->setVisible(wide);
    compact_->setVisible(!wide && compact_->count() > 0);
    if (categories_->count()) categories_->setCurrentRow(index);
    else showCategory(-1);
    QString text = tr("Checked in %1 s. Skipped: %2.")
        .arg(QLocale().toString(elapsed / 1000.0, 'f', 1)).arg(results_.skipped);
    if (results_.limited) text += QLatin1Char(' ') + tr("Partial results.");
    status_->setToolTip(results_.limited ? tr("Partial review: some results or comparisons were omitted.") : QString());
    status_->setText(text);
    status_->setStyleSheet(results_.limited ? QStringLiteral("color:#8e5015") : QStringLiteral("color:#52657a"));
}
void DiskReviewWindow::showCategory(int index) {
    auto* page = new QWidget;
    auto* stack = new QVBoxLayout(page);
    stack->setContentsMargins(0, 0, 4, 0); stack->setSpacing(13);
    if (index < 0 || !categories_->item(index)) {
        heading_->setText(tr("No matches"));
        total_->clear(); hint_->setText(tr("Nothing to suggest in the folders checked."));
        list_->setWidget(page);
        return;
    }
    const auto kind = static_cast<Kind>(categories_->item(index)->data(Qt::UserRole).toInt());
    selected_ = kind;
    heading_->setText(label(kind));
    const auto total = bytes(results_.sizes.at(kind));
    total_->setText((kind == Kind::Duplicate ? tr("Potential saving: %1") : tr("Total: %1")).arg(total));
    QString tip;
    switch (kind) {
        case Kind::Duplicate:
            tip = tr("Files in each group matched byte for byte. Keep at least one copy. The total excludes one copy per group.");
            break;
        case Kind::SimilarFolder:
            tip = tr("Only file names, relative paths and sizes match. Check the contents before deciding.");
            break;
        case Kind::SameSize:
            tip = tr("These files have the same size. Their contents were not confirmed to match.");
            break;
        case Kind::Temp: case Kind::Cache:
            tip = tr("Only files older than 7 days are counted. The folder can contain newer files too. Do not remove the whole folder.");
            break;
        case Kind::Photos:
            tip = tr("Only photos in each folder are counted. Other files may be present.");
            break;
        default:
            tip = tr("Review these files in Explorer. A large or old file can still be important.");
            break;
    }
    hint_->setText(tip);
    const bool grouped = kind == Kind::Duplicate || kind == Kind::SimilarFolder || kind == Kind::SameSize;
    const QString colors[] = {QStringLiteral("#daf3ed"), QStringLiteral("#e2ecfe"),
                              QStringLiteral("#efe6ff"), QStringLiteral("#ffeed6")};
    const QString borders[] = {QStringLiteral("#9dd7cc"), QStringLiteral("#b4cef1"),
                               QStringLiteral("#cdbbe8"), QStringLiteral("#f1ca98")};
    int number = 0;
    QVBoxLayout* rows = nullptr;
    for (const auto& group : results_.groups) {
        if (group.kind != kind || group.rows.empty()) continue;
        if (grouped || !rows) {
            auto* card = new QFrame; card->setObjectName(QStringLiteral("card"));
            const int accent = number % 4;
            card->setStyleSheet(QStringLiteral(
                "QFrame#card {background:white;border:1px solid %1; border-radius:9px;}"
                "QFrame#group {background:%2; border-top-left-radius:8px; border-top-right-radius:8px;}"
                "QFrame#group QPushButton {border-color:%1; padding:4px 10px;}"
                "QFrame#item:hover {background:#f5f9fb;}")
                .arg(grouped ? borders[accent] : QStringLiteral("#dae3ec"), colors[accent]));
            rows = new QVBoxLayout(card); rows->setContentsMargins(1, 1, 1, 1); rows->setSpacing(0);
            stack->addWidget(card);
            if (grouped) {
                auto* header = new QFrame; header->setObjectName(QStringLiteral("group"));
                auto* line = new QHBoxLayout(header);
                line->setContentsMargins(14, 7, 12, 7);
                const auto groupName = tr("Group %1").arg(++number);
                const auto count = folderKind(kind) ? tr("Folders: %1") : tr("Files: %1");
                line->addWidget(textLabel(groupName, 0, true));
                line->addSpacing(7);
                line->addWidget(textLabel(count.arg(int(group.rows.size())), 0, false, true));
                line->addStretch();
                if (kind == Kind::Duplicate) {
                    uint64_t saved = 0;
                    for (size_t i = 1; i < group.rows.size(); ++i) saved += group.rows[i].bytes;
                    line->addWidget(textLabel(tr("Extra copies: %1").arg(bytes(saved)), 0, true));
                    line->addSpacing(7);
                }
                const auto paths = locations(group);
                auto* open = button(paths.size() == 1 ? tr("Show together") :
                    tr("Open folders (%1)").arg(int(paths.size())));
                connect(open, &QPushButton::clicked, this, [this, paths] { if (reveal) reveal(paths); });
                line->addWidget(open); rows->addWidget(header);
            }
        }
        for (const auto& file : group.rows) addRow(rows, kind, file);
    }
    stack->addStretch();
    list_->setWidget(page);
    list_->verticalScrollBar()->setValue(0);
}
void DiskReviewWindow::addRow(QVBoxLayout* rows, Kind kind, const Entry& file) {
    if (rows->count()) {
        auto* separator = new QFrame;
        separator->setFixedHeight(1);
        separator->setStyleSheet(QStringLiteral("background:#e8eef4;"));
        rows->addWidget(separator);
    }
    auto* row = new QFrame; row->setObjectName(QStringLiteral("item"));
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(13, 9, 12, 9); line->setSpacing(12);
    const auto path = QString::fromStdWString(file.path);
    const auto split = path.lastIndexOf(QLatin1Char('\\'));
    const auto name = path.mid(split + 1);
    const auto folder = folderKind(kind);
    auto* icon = new QLabel;
    const auto ext = name.contains(QLatin1Char('.')) ? name.section(QLatin1Char('.'), -1).toUpper() : QString();
    icon->setPixmap(glyph(folder ? Symbol::Folder : Symbol::File, 32, ext));
    line->addWidget(icon);
    auto* open = button(folder ? tr("Open folder") : tr("Show in folder"));
    line->addWidget(new FileName(name, path.left(split == 2 ? 3 : split), path, open), 1);
    auto* stats = new QVBoxLayout; stats->setSpacing(1);
    stats->addWidget(textLabel(bytes(file.bytes), 0, true), 0, Qt::AlignRight);
    const auto detail = folder ? tr("Files: %1").arg(file.count) : file.modified > 0 ?
        QDateTime::fromSecsSinceEpoch(file.modified).date().toString(QStringLiteral("dd.MM.yyyy")) : QString();
    if (!detail.isEmpty()) stats->addWidget(textLabel(detail, 0, false, true), 0, Qt::AlignRight);
    line->addLayout(stats);
    auto* copy = button({}); copy->setObjectName(QStringLiteral("copy"));
    copy->setIcon(glyph(Symbol::Copy, 21)); copy->setIconSize(QSize(21, 21));
    copy->setToolTip(tr("Copy path")); copy->setAccessibleName(tr("Copy path"));
    connect(copy, &QPushButton::clicked, copy, [copy, path] {
        QApplication::clipboard()->setText(path);
        copy->setIcon(glyph(Symbol::Done, 21));
        QTimer::singleShot(1300, copy, [copy] { copy->setIcon(glyph(Symbol::Copy, 21)); });
    });
    connect(open, &QPushButton::clicked, this, [this, kind, file] { if (reveal) reveal(locations({kind, {file}})); });
    line->addWidget(copy); line->addWidget(open);
    rows->addWidget(row);
}
}
