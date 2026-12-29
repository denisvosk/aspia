// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef QT_BASE_FROZEN_TREE_COLUMN_H
#define QT_BASE_FROZEN_TREE_COLUMN_H
#include <QTreeWidget>
#include <QTreeView>
#include <QHeaderView>
#include <QScrollBar>
#include <QEvent>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QStyledItemDelegate>
#include <QTimer>
#include <functional>

namespace qt_base {
// Use with FrozenTreeColumn below: the overlay shares the selection model, so
// Qt also asks the underlying tree to reveal column zero on a name click.
class FrozenColumnTree : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) final
    {
        if (hint != EnsureVisible || index.column() != 0)
        {
            QTreeWidget::scrollTo(index, hint);
            return;
        }

        // FrozenTreeColumn already shows the name. A shared selection change should
        // only reveal the row vertically, without scrolling away from the metrics.
        const QRect row = visualRect(index);
        if (!row.isEmpty() && row.top() >= 0 && row.bottom() < viewport()->height())
            return;

        const int horizontal = horizontalScrollBar()->value();
        QTreeWidget::scrollTo(index, hint);
        horizontalScrollBar()->setValue(horizontal);
    }
};

// A second view of the same model pins the name column without duplicating data or selection.
// Intended for the flat computer lists. The owner still owns every item and every column setting.
class FrozenTreeColumn final : public QObject {
public:
    using DragHandler = std::function<void(QTreeWidgetItem*, Qt::DropActions)>;
    explicit FrozenTreeColumn(QTreeWidget* owner) : QObject(owner), owner_(owner), frozen_(new View(owner)) {
        frozen_->setModel(owner_->model());
        frozen_->setSelectionModel(owner_->selectionModel());
        frozen_->setItemDelegate(new RowHeightDelegate(owner_, frozen_));
        frozen_->setFocusPolicy(Qt::StrongFocus);
        frozen_->setFrameShape(QFrame::NoFrame);
        frozen_->setRootIsDecorated(false);
        frozen_->setUniformRowHeights(owner_->uniformRowHeights());
        frozen_->setSelectionMode(owner_->selectionMode());
        frozen_->setSelectionBehavior(owner_->selectionBehavior());
        frozen_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        frozen_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        frozen_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        frozen_->setVerticalScrollMode(owner_->verticalScrollMode());
        frozen_->setContextMenuPolicy(Qt::CustomContextMenu);
        frozen_->header()->setStretchLastSection(false);
        frozen_->header()->setSectionsClickable(true);
        frozen_->header()->setContextMenuPolicy(Qt::CustomContextMenu);
        frozen_->setStyleSheet(QStringLiteral("QTreeView { border-right: 1px solid palette(mid); }"));
        owner_->installEventFilter(this); owner_->viewport()->installEventFilter(this); owner_->header()->installEventFilter(this);
        connect(owner_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
            // Keep the view's own scroll/repaint signal delivery enabled.
            const QScopedValueRollback<bool> guard(updating_, true);
            frozen_->verticalScrollBar()->setValue(value);
        });
        connect(frozen_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
            if (!updating_) owner_->verticalScrollBar()->setValue(value);
        });
        connect(owner_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this]() { scheduleGeometry(); });
        connect(owner_->header(), &QHeaderView::sectionResized, this, [this](int column, int, int width) {
            if (column == 0) { const QSignalBlocker blocker(frozen_->header()); frozen_->setColumnWidth(0, width); }
            updateGeometry();
        });
        connect(frozen_->header(), &QHeaderView::sectionResized, this, [this](int column, int, int width) {
            if (!column && width != owner_->columnWidth(0)) owner_->setColumnWidth(0, width);
        });
        connect(owner_->header(), &QHeaderView::geometriesChanged, this, [this]() { updateGeometry(); });
        connect(owner_->model(), &QAbstractItemModel::columnsInserted, this, [this]() { updateGeometry(); });
        // Hidden columns can change the owner's row height (status icons, fonts,
        // custom delegates). Recalculate once after a batch of model changes.
        connect(owner_->model(), &QAbstractItemModel::dataChanged, this, [this]() { scheduleGeometry(); });
        connect(owner_->model(), &QAbstractItemModel::rowsInserted, this, [this]() { scheduleGeometry(); });
        connect(owner_->model(), &QAbstractItemModel::rowsRemoved, this, [this]() { scheduleGeometry(); });
        connect(owner_->model(), &QAbstractItemModel::modelReset, this, [this]() { scheduleGeometry(); });
        connect(owner_->model(), &QAbstractItemModel::layoutChanged, this, [this]() { scheduleGeometry(); });
        connect(owner_, &QAbstractItemView::iconSizeChanged, this, [this]() { scheduleGeometry(); });
        connect(owner_->header(), &QHeaderView::sortIndicatorChanged, this, [this](int column, Qt::SortOrder order) {
            frozen_->header()->setSortIndicatorShown(column == 0);
            if (!column) frozen_->header()->setSortIndicator(0, order);
        });
        connect(frozen_->header(), &QHeaderView::sectionClicked, this, [this](int) {
            const auto order = owner_->header()->sortIndicatorSection() == 0 && owner_->header()->sortIndicatorOrder() == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
            owner_->sortItems(0, order);
        });
        connect(frozen_, &QTreeView::clicked, this, [this](const QModelIndex& index) { emit owner_->itemClicked(item(index), 0); });
        connect(frozen_, &QTreeView::doubleClicked, this, [this](const QModelIndex& index) { emit owner_->itemDoubleClicked(item(index), 0); });
        connect(frozen_, &QTreeView::activated, this, [this](const QModelIndex& index) { emit owner_->itemActivated(item(index), 0); });
        connect(frozen_, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
            emit owner_->customContextMenuRequested(owner_->viewport()->mapFromGlobal(frozen_->viewport()->mapToGlobal(point)));
        });
        connect(frozen_->header(), &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
            emit owner_->header()->customContextMenuRequested(owner_->header()->mapFromGlobal(frozen_->header()->mapToGlobal(point)));
        });
        updateGeometry(); frozen_->show();
    }
    void setDragHandler(DragHandler handler) {
        frozen_->setDragEnabled(bool(handler));
        frozen_->drag = [this, handler = std::move(handler)](const QModelIndex& index, Qt::DropActions actions) {
            if (handler) handler(item(index), actions);
        };
    }
protected:
    bool eventFilter(QObject* object, QEvent* event) final {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::LayoutRequest ||
            event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) updateGeometry();
        return QObject::eventFilter(object, event);
    }
private:
    class RowHeightDelegate final : public QStyledItemDelegate {
    public:
        RowHeightDelegate(QTreeWidget* owner, QObject* parent) : QStyledItemDelegate(parent), owner_(owner) {}
        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            owner_->itemDelegate(index)->paint(painter, option, index);
        }
        QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            // Base-class teardown can still emit header geometry signals after
            // the QTreeWidget implementation and its delegate have been destroyed.
            if (!qobject_cast<QTreeWidget*>(owner_) || !owner_->isVisible())
                return QStyledItemDelegate::sizeHint(option, index);
            QSize size = owner_->itemDelegate(index)->sizeHint(option, index);
            // The name-only view cannot infer heights from the other columns.
            // Use the owner's laid-out row, including its uniform-height policy.
            const int height = owner_->visualRect(index).height();
            if (height > 0) size.setHeight(height);
            return size;
        }
    private:
        QTreeWidget* owner_;
    };
    class View final : public QTreeView {
    public:
        explicit View(QWidget* parent) : QTreeView(parent) {}
        std::function<void(const QModelIndex&, Qt::DropActions)> drag;
    protected:
        void startDrag(Qt::DropActions actions) final { if (drag) drag(currentIndex(), actions); }
    };
    QTreeWidgetItem* item(const QModelIndex& index) const {
        if (!index.isValid()) return nullptr;
        QList<int> rows;
        for (auto current = index; current.isValid(); current = current.parent()) rows.prepend(current.row());
        auto* result = owner_->invisibleRootItem();
        for (int row : rows) { if (!result) return nullptr; result = result->child(row); }
        return result;
    }
    void scheduleGeometry() {
        if (geometry_pending_) return;
        geometry_pending_ = true;
        QTimer::singleShot(0, this, [this]() {
            updateGeometry();
            geometry_pending_ = false;
        });
    }
    void updateGeometry() {
        if (updating_ || !qobject_cast<QTreeWidget*>(owner_) || !owner_->isVisible()) return;
        updating_ = true;
        frozen_->setFont(owner_->font());
        frozen_->setPalette(owner_->palette());
        frozen_->setIconSize(owner_->iconSize());
        frozen_->setUniformRowHeights(owner_->uniformRowHeights());
        frozen_->setVerticalScrollMode(owner_->verticalScrollMode());
        frozen_->header()->setFont(owner_->header()->font());
        for (int i = 1; i < owner_->columnCount(); ++i) frozen_->setColumnHidden(i, true);
        if (owner_->header()->visualIndex(0) != 0) owner_->header()->moveSection(owner_->header()->visualIndex(0), 0);
        owner_->header()->setFirstSectionMovable(false);
        owner_->setColumnHidden(0, false);
        frozen_->setColumnWidth(0, owner_->columnWidth(0));
        const int frame = owner_->frameWidth();
        const int header = owner_->isHeaderHidden() ? 0 : owner_->header()->height();
        frozen_->setHeaderHidden(!header);
        frozen_->header()->setFixedHeight(header);
        frozen_->setGeometry(frame, frame, owner_->columnWidth(0), owner_->viewport()->height() + header);
        frozen_->doItemsLayout();
        frozen_->verticalScrollBar()->setValue(owner_->verticalScrollBar()->value());
        frozen_->raise();
        updating_ = false;
    }
    QTreeWidget* owner_;
    View* frozen_;
    bool updating_ = false;
    bool geometry_pending_ = false;
};
}
#endif
