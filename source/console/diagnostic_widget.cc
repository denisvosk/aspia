// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_widget.h"
#include "console/diagnostic_request.h"
#include "console/shadow_copies_pane.h"
#include "console/disk_review_dialog.h"
#include "console/host_preferences_dialog.h"
#include "console/cleanup_request.h"
#include "console/monitoring_request.h"
#include "console/traffic_log.h"
#include "console/capacity_delegate.h"
#include "console/computer_visual.h"
#include "console/clock_display.h"
#include <QRegularExpression>
#include "console/diagnostic_report.h"
#include "common/diagnostic_policy.h"
#include "qt_base/frozen_tree_column.h"
#include <QCheckBox>
#include <QCollator>
#include <QCryptographicHash>
#include <QComboBox>
#include <QTabWidget>
#include <QMenu>
#include <QSettings>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QMap>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFile>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QSpinBox>
#include <QSplitter>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace console {
namespace {
constexpr qint64 kGroupBudget = 32 * 1024 * 1024;
constexpr qint64 kCacheBudget = 128 * 1024 * 1024;
constexpr int kHostBudget = 4 * 1024 * 1024;
enum { Name, Address, Online, Attention, Cpu, Cores, Threads, Ram, Os, Architecture,
    Disk, Size, Free, Antivirus, ActionHint, EventCount, Collected, ClockOffset, Outcome, Marked, Preferences, Kes, Uptime, ColumnCount };
constexpr int kSortValueRole = Qt::UserRole + 1;
class DiagnosticComputerItem final : public QTreeWidgetItem {
public:
    DiagnosticComputerItem(QTreeWidget* tree, const QStringList& values)
        : QTreeWidgetItem(tree, values) {}
    bool operator<(const QTreeWidgetItem& other) const override {
        const int column = treeWidget() ? treeWidget()->sortColumn() : Name;
        QCollator collator; collator.setCaseSensitivity(Qt::CaseInsensitive); collator.setNumericMode(true);
        const auto left = data(column, kSortValueRole), right = other.data(column, kSortValueRole);
        if (column == Marked) {
            if (checkState(Marked) != other.checkState(Marked))
                return checkState(Marked) < other.checkState(Marked);
        } else if (column == Online || column == Attention || column == Cores || column == Threads || column == Ram ||
            column == Size || column == Free || column == ActionHint || column == Uptime ||
            column == EventCount || column == Collected || column == ClockOffset) {
            if (left.isValid() != right.isValid()) return left.isValid();
            if (left.toULongLong() != right.toULongLong()) return left.toULongLong() < right.toULongLong();
        } else {
            const int order = collator.compare(text(column), other.text(column));
            if (order) return order < 0;
        }
        int order = collator.compare(text(Name), other.text(Name));
        if (order) return order < 0;
        order = collator.compare(text(Address), other.text(Address));
        if (order) return order < 0;
        return data(Name, Qt::UserRole).toString() < other.data(Name, Qt::UserRole).toString();
    }
};
QString diskName(const QJsonObject& check) {
    const QString key = check.value(QStringLiteral("key")).toString();
    if (key.startsWith(QStringLiteral("disk:"))) return key.mid(5).left(2);
    const auto match = QRegularExpression(QStringLiteral("^([A-Za-z]:)"))
        .match(check.value(QStringLiteral("detail")).toString());
    return match.hasMatch() ? match.captured(1) : QCoreApplication::translate("DiagnosticWidget", "System");
}
quint64 checkBytes(const QJsonObject& check, const char* key) {
    const auto value = check.value(QString::fromLatin1(key));
    return value.isString() ? value.toString().toULongLong() : static_cast<quint64>(qMax(0.0, value.toDouble()));
}
QString timestamp(qint64 value) {
    return value > 0 ? QDateTime::fromSecsSinceEpoch(value).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QString();
}
bool sameRouter(const std::optional<client::RouterConfig>& a, const std::optional<client::RouterConfig>& b) {
    if (a.has_value() != b.has_value()) return false;
    if (!a) return true;
    const auto& ar = *a;
    const auto& br = *b;
    return ar.address == br.address && ar.port == br.port && ar.username == br.username && ar.password == br.password;
}
bool sameConnection(const client::Config& a, const client::Config& b) {
    return a.address_or_id == b.address_or_id && a.port == b.port && a.username == b.username &&
        a.password == b.password && sameRouter(a.router_config, b.router_config);
}
}
DiagnosticWidget::DiagnosticWidget(QWidget* parent, const QString& bookScope) : QWidget(parent) {
    markPrefix_ = QStringLiteral("Diagnostics/marks/") +
        QString::fromLatin1(QCryptographicHash::hash(bookScope.toUtf8(), QCryptographicHash::Sha256).toHex()) +
        QLatin1Char('/');
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0);
    controls_widget_ = new QWidget(this);
    auto* controls = new QHBoxLayout(controls_widget_);
    controls->setContentsMargins(4, 2, 4, 2); controls->setSpacing(5);
    selected_button_ = new QPushButton(tr("Check selected"), this);
    group_button_ = new QPushButton(tr("Check this list"), this);
    stop_button_ = new QPushButton(tr("Stop"), this); stop_button_->setEnabled(false);
    controls->addWidget(selected_button_); controls->addWidget(group_button_); controls->addWidget(stop_button_);
    automatic_ = new QCheckBox(tr("Automatic checks"), this); controls->addWidget(automatic_);
    interval_ = new QSpinBox(this); interval_->setRange(1, 1440); interval_->setValue(15);
    interval_->setSuffix(tr(" min")); controls->addWidget(interval_); controls->addStretch();
    auto* json = new QPushButton(tr("Export JSON"), this);
    auto* html = new QPushButton(tr("Export HTML"), this);
    log_button_ = new QPushButton(tr("Host log (JSON)"), this);
    log_button_->setToolTip(tr("Save traffic and load measurements for one selected computer."));
    auto* protect = new QPushButton(tr("Settings password…"),this);
    protect->setFixedHeight(28);
    protect->setToolTip(tr("Set or replace the local settings password for the checked computers or selected rows."));
    controls->addWidget(protect);
    connect(protect,&QPushButton::clicked,this,[this]{
        QVector<InventoryTarget> marked, selected;
        for (int i=0; i<computers_->topLevelItemCount(); ++i) {
            const auto* row = computers_->topLevelItem(i);
            if (row->isHidden()) continue;
            const auto key = row->data(Name,Qt::UserRole).toString();
            for (const auto& target : targets_) {
                if (target.key!=key) continue;
                if (row->checkState(Marked)==Qt::Checked) marked.push_back(target);
                if (row->isSelected()) selected.push_back(target);
                break;
            }
        }
        protectMarkedHosts(marked,selected,this);
    });
    programs_button_ = new QPushButton(tr("Program versions"), this);
    programs_button_->setFixedHeight(28);
    auto* programMenu = new QMenu(programs_button_);
    programMenu->addAction(tr("Selected computers…"), this, [this] { exportPrograms(true); });
    programMenu->addAction(tr("This list…"), this, [this] { exportPrograms(false); });
    programs_button_->setMenu(programMenu);
    programs_button_->setToolTip(tr("Read installed programs and save a local HTML report. Includes computer names and software versions."));
    controls->addWidget(programs_button_);
    controls->addWidget(log_button_);
    controls->addWidget(json); controls->addWidget(html);
    for (auto* button : {selected_button_, group_button_, stop_button_, log_button_, json, html}) button->setFixedHeight(28);
    interval_->setFixedHeight(28);
    status_ = new QLabel(this); status_->hide();
    auto* split = new QSplitter(Qt::Vertical, this); layout->addWidget(split);
    computers_ = new qt_base::FrozenColumnTree(split);
    computers_->setHeaderLabels({tr("Computer"), tr("Address / ID"), tr("Online"), tr("Attention"),
        tr("Processor"), tr("Cores"), tr("Threads"), tr("RAM"), tr("Windows"), tr("Architecture"),
        tr("Disk"), tr("Size"), tr("Free"), tr("Antivirus"), tr("Action"), tr("Events"), tr("Collected"), tr("Clock offset"), tr("Collection status")});
    computers_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    computers_->setRootIsDecorated(false); computers_->setUniformRowHeights(true);
    computers_->setIconSize(QSize(kComputerIconSize, kComputerIconSize));
    computers_->setSortingEnabled(true);
    computers_->sortItems(Name, Qt::AscendingOrder);
    const int widths[] = {220, 85, 85, 65, 200, 60, 65, 100, 190, 90, 55, 95, 95, 110, 162, 110, 155, 192, 240};
    for (int i = 0; i < Marked; ++i) computers_->setColumnWidth(i, widths[i]);
    computers_->headerItem()->setToolTip(ClockOffset,tr("Host minus Router at sampling time. If unavailable, the reference is Console receipt time."));
    computers_->setColumnHidden(Threads, true);
    computers_->header()->setStretchLastSection(true);
    computers_->header()->setSectionsMovable(true);
    computers_->header()->setContextMenuPolicy(Qt::CustomContextMenu);
    QSettings settings;
    // Keep saved order, widths and sort of the original columns on first upgrade.
    auto* header = computers_->header();
    header->restoreState(settings.value(QStringLiteral("Diagnostics/columns-v5")).toByteArray());
    computers_->setColumnCount(Preferences + 1);
    computers_->headerItem()->setText(Marked, QCoreApplication::translate("AddressBookTab", "Marked"));
    computers_->headerItem()->setText(Preferences, tr("Host settings"));
    if (!header->restoreState(settings.value(QStringLiteral("Diagnostics/columns-v7")).toByteArray())) {
        header->moveSection(header->visualIndex(Marked), 2);
        header->moveSection(header->visualIndex(Preferences), 3);
        computers_->setColumnWidth(Marked, 68);
        computers_->setColumnWidth(Preferences, 116);
    }
    computers_->setColumnCount(ColumnCount);
    computers_->headerItem()->setText(Kes, tr("KES"));
    computers_->headerItem()->setToolTip(Kes, tr("KES notices"));
    computers_->headerItem()->setText(Uptime, tr("Windows uptime"));
    if (!header->restoreState(settings.value(QStringLiteral("Diagnostics/columns-v8")).toByteArray())) {
        header->moveSection(header->visualIndex(Kes), header->visualIndex(Antivirus) + 1);
        header->moveSection(header->visualIndex(Uptime), header->visualIndex(ActionHint) + 1);
        computers_->setColumnWidth(Kes, qMax(124, computers_->fontMetrics().horizontalAdvance(tr("Previous data")) + 28));
        computers_->setColumnWidth(Uptime, 158);
    }
    connect(computers_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* row, int column) {
        if (column != Marked) return;
        const auto key = row->data(Name, Qt::UserRole).toString();
        if (key.isEmpty()) return;
        QSettings prefs;
        if (row->checkState(Marked) == Qt::Checked) prefs.setValue(markPrefix_ + key, true);
        else prefs.remove(markPrefix_ + key);
    });
    new qt_base::FrozenTreeColumn(computers_);
    connect(computers_->header(), &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        QMenu menu(this);
        for (int i = 1; i < computers_->columnCount(); ++i) {
            auto* action = menu.addAction(computers_->headerItem()->text(i)); action->setCheckable(true);
            action->setChecked(!computers_->isColumnHidden(i));
            connect(action, &QAction::toggled, this, [this, i](bool show) { computers_->setColumnHidden(i, !show); });
        }
        menu.exec(computers_->header()->mapToGlobal(point));
    });
    auto* lower = new QWidget(split); auto* lower_layout = new QVBoxLayout(lower);
    lower_layout->setContentsMargins(0, 4, 0, 0);
    coverage_ = new QLabel(lower); coverage_->hide();
    auto* tabs = new QTabWidget(lower); lower_layout->addWidget(tabs);
    auto* event_page = new QWidget(tabs); auto* event_layout = new QVBoxLayout(event_page);
    event_layout->setContentsMargins(4, 4, 4, 4);
    auto* filters = new QHBoxLayout;
    grouped_ = new QCheckBox(tr("Group recurring events"), event_page); grouped_->setChecked(true); filters->addWidget(grouped_);
    source_filter_ = new QComboBox(event_page); source_filter_->addItem(tr("All sources"), 0);
    for (int i = 1; i <= 4; ++i) source_filter_->addItem(diagnosticChannel(i), i);
    filters->addWidget(source_filter_);
    level_filter_ = new QComboBox(event_page); level_filter_->addItem(tr("All levels"), 0);
    for (int i = 1; i <= 4; ++i) level_filter_->addItem(diagnosticEventLevel(i), i);
    filters->addWidget(level_filter_);
    search_ = new QLineEdit(event_page); search_->setPlaceholderText(tr("Filter events: provider, ID or message")); filters->addWidget(search_, 1);
    event_layout->addLayout(filters);
    auto* event_options = new QHBoxLayout;
    event_options->addWidget(new QLabel(tr("History, days:"), event_page));
    days_ = new QSpinBox(event_page); days_->setRange(1, 35); days_->setValue(7); event_options->addWidget(days_);
    history_ = new QCheckBox(tr("Read older event pages"), event_page); event_options->addWidget(history_);
    event_options->addStretch();
    // The main toolbar stays one row high; event options belong to this tab.
    filters->insertLayout(0, event_options);
    source_filter_->setMaximumWidth(150); level_filter_->setMaximumWidth(130);
    for (auto* widget : {static_cast<QWidget*>(source_filter_), static_cast<QWidget*>(level_filter_), static_cast<QWidget*>(search_), static_cast<QWidget*>(days_)}) widget->setFixedHeight(26);
    auto* event_split = new QSplitter(Qt::Vertical, event_page); event_layout->addWidget(event_split);
    events_ = new QTreeWidget(event_split); events_->setHeaderLabels({tr("Problem / occurrence"), tr("Provider"), tr("ID"),
        tr("Level"), tr("Count"), tr("First seen"), tr("Last seen"), tr("Source")});
    events_->setUniformRowHeights(true); events_->setColumnWidth(0, 360); events_->setColumnWidth(1, 150);
    events_->setColumnWidth(2, 70); events_->setColumnWidth(3, 100); events_->setColumnWidth(4, 60);
    events_->setColumnWidth(5, 155); events_->setColumnWidth(6, 155); events_->setSortingEnabled(false);
    auto* event_detail = new QWidget(event_split); auto* detail_layout = new QVBoxLayout(event_detail);
    detail_layout->setContentsMargins(0, 4, 0, 0);
    explanation_ = new QLabel(event_detail); explanation_->setWordWrap(true); explanation_->setTextFormat(Qt::RichText);
    explanation_->setOpenExternalLinks(true); explanation_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    detail_layout->addWidget(explanation_);
    details_ = new QPlainTextEdit(event_detail); details_->setReadOnly(true); details_->setMinimumHeight(70); detail_layout->addWidget(details_);
    show_xml_ = new QCheckBox(tr("Technical details (XML)"), event_detail); detail_layout->addWidget(show_xml_);
    xml_ = new QPlainTextEdit(event_detail); xml_->setReadOnly(true); xml_->setVisible(false); detail_layout->addWidget(xml_);
    connect(show_xml_, &QCheckBox::toggled, xml_, &QWidget::setVisible);
    event_split->setStretchFactor(0, 3); event_split->setStretchFactor(1, 2);
    tabs->addTab(event_page, tr("Events"));
    checks_ = new QTreeWidget(tabs);
    checks_->setHeaderLabels({tr("Disk"), tr("Volume label"), tr("Media"), tr("Used"), tr("Size"), tr("Free")});
    checks_->setRootIsDecorated(false); checks_->setUniformRowHeights(true);
    checks_->setColumnWidth(0, 75); checks_->setColumnWidth(1, 200); checks_->setColumnWidth(2, 130);
    checks_->setColumnWidth(3, 180); checks_->setColumnWidth(4, 130); checks_->setColumnWidth(5, 130);
    checks_->header()->setStretchLastSection(false); checks_->setItemDelegateForColumn(3, new CapacityDelegate(checks_));
    QFont readable = font(); readable.setPointSizeF(qMax(10.0, readable.pointSizeF()));
    checks_->setFont(readable);
    auto* disks = new QWidget(tabs);
    auto* disk_layout = new QVBoxLayout(disks);
    disk_layout->setContentsMargins(0, 0, 0, 0);
    auto* review = new QPushButton(tr("Review files on selected computer..."), disks);
    disk_layout->addWidget(review, 0, Qt::AlignLeft);
    disk_layout->addWidget(checks_);
    tabs->addTab(disks, tr("Disks"));
    connect(review, &QPushButton::clicked, this, [this] {
        auto* row = computers_->currentItem();
        if (!row) return;
        const auto key = row->data(Name, Qt::UserRole).toString();
        for (const auto& target : targets_) {
            if (target.key != key) continue;
            if (target.config.username.empty() || target.config.password.empty()) {
                QMessageBox::information(this, tr("Disks"), tr("Host credentials are missing in the address book"));
                return;
            }
            (new DiskReviewDialog(this, target.config, target.name))->open();
            return;
        }
    });
    protection_ = new QTreeWidget(tabs);
    protection_->setHeaderLabels({tr("Check"), tr("State / value"), tr("Details")});
    protection_->setRootIsDecorated(false); protection_->setFont(readable);
    protection_->setWordWrap(true);
    protection_->setColumnWidth(0, 210); protection_->setColumnWidth(1, 230);
    connect(protection_->header(), &QHeaderView::sectionResized, this, [this](int column) {
        if (column == 2) fitProtectionDetails();
    });
    tabs->addTab(protection_, tr("Protection and cleanup"));
    detail_tabs_ = tabs;
    shadows_ = new ShadowCopiesPane(tabs);
    tabs->addTab(shadows_, tr("Shadow copies"));
    collection_details_ = new QPlainTextEdit(tabs); collection_details_->setReadOnly(true);
    tabs->addTab(collection_details_, tr("Collection details"));
    split->setStretchFactor(0, 2); split->setStretchFactor(1, 3);
    split->setSizes({260, 440});
    connect(group_button_, &QPushButton::clicked, this, [this]() { emit refreshRequested(); collect(false); });
    connect(selected_button_, &QPushButton::clicked, this, [this]() { collect(true); });
    connect(stop_button_, &QPushButton::clicked, this, &DiagnosticWidget::stop);
    connect(log_button_, &QPushButton::clicked, this, [this]() { exportHostLog(selectedLogKey()); });
    connect(computers_, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (log_request_) stop();
    });
    connect(json, &QPushButton::clicked, this, [this]() { exportReport(false); });
    connect(html, &QPushButton::clicked, this, [this]() { exportReport(true); });
    connect(computers_, &QTreeWidget::currentItemChanged, this, [this]() {
        showDetails();
        if (auto* row = computers_->currentItem()) emit endpointSelected(row->data(0, Qt::UserRole).toString());
    });
    computers_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(computers_, &QWidget::customContextMenuRequested, this, &DiagnosticWidget::computerContextMenu);
    connect(computers_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* row, int column) {
        if (row && column != Marked && column != Preferences) emit connectRequested(row->data(0, Qt::UserRole).toString());
    });
    connect(search_, &QLineEdit::textChanged, this, [this]() { showDetails(); });
    connect(grouped_, &QCheckBox::toggled, this, [this]() { showDetails(); });
    connect(source_filter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { showDetails(); });
    connect(level_filter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { showDetails(); });
    for (auto* view : {computers_, events_, checks_, protection_}) {
        view->setFont(readable);
        view->setAlternatingRowColors(true);
        auto headerFont = readable;
        headerFont.setWeight(QFont::DemiBold);
        view->header()->setFont(headerFont);
        view->header()->setMinimumHeight(33);
        view->setStyleSheet(QStringLiteral(
            "QTreeWidget{background:white;color:#243849;alternate-background-color:#f4f8fc;"
            "border:1px solid #d5e0e9;selection-color:#143853;selection-background-color:#cfe6fb;}"
            "QTreeWidget::item{padding:5px 3px;}"
            "QHeaderView::section{background:#e2ecf4;color:#24445b;padding:6px;border:0;"
            "border-right:1px solid #cddce8;font-weight:600;}"));
    }
    details_->setFont(readable);
    collection_details_->setFont(readable);
    explanation_->setFont(readable);
    events_->setColumnWidth(3, 153);
    detail_tabs_->setStyleSheet(QStringLiteral(
        "QTabBar::tab{padding:7px 12px;font-size:10pt;}"
        "QTabBar::tab:selected{color:#106b64;font-weight:600;border-bottom:3px solid #16877e;}"));
    connect(events_, &QTreeWidget::currentItemChanged, this, [this]() { showEventDetails(); });
    refresh_.setSingleShot(false);
    connect(&refresh_, &QTimer::timeout, this, [this]() {
        if (!collecting_) { const bool previous = history_->isChecked(); history_->setChecked(false); collect(false); history_->setChecked(previous); }
    });
    const auto update_timer = [this]() {
        refresh_.stop(); if (automatic_->isChecked()) refresh_.start(interval_->value() * 60000);
    };
    connect(automatic_, &QCheckBox::toggled, this, update_timer);
    connect(interval_, QOverload<int>::of(&QSpinBox::valueChanged), this, update_timer);
}
DiagnosticWidget::~DiagnosticWidget() {
    QSettings settings; settings.setValue(QStringLiteral("Diagnostics/columns-v8"), computers_->header()->saveState());
    group_button_ = nullptr; selected_button_ = nullptr; stop_button_ = nullptr;
    stop();
}
void DiagnosticWidget::setTargets(QVector<InventoryTarget> targets) {
    if (!targets.isEmpty()) {
        const auto& router = targets.front().config.router_config;
        if (router_auth_initialized_ && !sameRouter(router_auth_, router)) {
            stop(); results_.clear(); result_auth_.clear(); result_sizes_.clear(); cache_bytes_ = 0;
            emit resultChanged(QString());
        }
        router_auth_ = router; router_auth_initialized_ = true;
    }
    bool same = targets_.size() == targets.size();
    for (int i = 0; same && i < targets.size(); ++i)
        same = targets_[i].key == targets[i].key && targets_[i].name == targets[i].name &&
            targets_[i].group == targets[i].group && sameConnection(targets_[i].config, targets[i].config);
    if (!same) stop();
    for (const auto& target : targets) {
        const auto cached = result_auth_.constFind(target.key);
        if (cached != result_auth_.cend() && !sameConnection(cached.value(), target.config)) {
            cache_bytes_ -= result_sizes_.take(target.key); results_.remove(target.key); result_auth_.remove(target.key);
            emit resultChanged(target.key);
        }
        const auto old = std::find_if(targets_.cbegin(), targets_.cend(), [&target](const InventoryTarget& candidate) {
            return candidate.key == target.key;
        });
        if (old != targets_.cend() && !sameConnection(old->config, target.config)) {
            cache_bytes_ -= result_sizes_.take(target.key); results_.remove(target.key); result_auth_.remove(target.key);
            emit resultChanged(target.key);
        }
    }
    targets_ = std::move(targets); rebuild();
}
bool DiagnosticWidget::showShadowCopies(const QString& key) {
    if (key.isEmpty()) return false;
    selectEndpoint(key);
    auto* row = computers_->currentItem();
    if (!row || row->data(Name, Qt::UserRole).toString() != key) return false;
    syncShadows();
    detail_tabs_->setCurrentWidget(shadows_);
    return true;
}
void DiagnosticWidget::syncShadows() {
    const auto* row = computers_->currentItem();
    const auto& old = shadows_->target();
    if (row) {
        const auto key = row->data(Name, Qt::UserRole).toString();
        for (const auto& target : targets_) {
            if (target.key != key) continue;
            const int online = online_.value(key, target.online_state);
            if (old && old->key == key && old->name == target.name && old->address == target.address &&
                (old->online_state == 0) == (online == 0) && sameConnection(old->config, target.config)) return;
            auto current = target;
            current.online_state = online;
            shadows_->setTarget(&current);
            return;
        }
    }
    if (old) shadows_->setTarget(nullptr);
}
void DiagnosticWidget::selectEndpoint(const QString& key) {
    for (int i = 0; i < computers_->topLevelItemCount(); ++i) {
        auto* row = computers_->topLevelItem(i);
        if (row->data(0, Qt::UserRole).toString() == key) {
            // Ignore selection echoed by the other tabs, including Ctrl/Shift selections.
            if (computers_->currentItem() == row) return;
            computers_->setCurrentItem(row, Name);
            computers_->scrollToItem(row);
            break;
        }
    }
}
// An explicit read-only export uses the standard Applications category. It never
// contributes to the automatic diagnostics, history, or persistent caches.
void DiagnosticWidget::exportPrograms(bool selectedOnly) {
    if (collecting_ || log_request_) return;
    QSet<QString> selected;
    for (auto* item : computers_->selectedItems())
        if (!item->isHidden()) selected.insert(item->data(Name, Qt::UserRole).toString());
    if (targets_.isEmpty() || (selectedOnly && selected.isEmpty())) {
        QMessageBox::information(this, tr("Program versions"), tr("Select computers to check."));
        return;
    }
    QPointer<DiagnosticWidget> guard(this);
    const auto epoch = log_epoch_;
    const auto path = QFileDialog::getSaveFileName(this, tr("Save computer names and software versions"),
        QStringLiteral("Aspia-Programs-%1.html").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))),
        tr("HTML report (*.html)"));
    if (!guard || epoch != log_epoch_ || path.isEmpty() || collecting_ || log_request_) return;
    QSet<QString> added;
    for (const auto& t : targets_) {
        if (added.contains(t.key) || (selectedOnly && !selected.contains(t.key))) continue;
        added.insert(t.key);
        pending_.enqueue(t);
    }
    if (pending_.isEmpty()) return;
    programs_path_ = path;
    programs_rows_ = {};
    received_bytes_ = 0;
    collecting_ = true;
    for (auto* b : {programs_button_, group_button_, selected_button_, log_button_}) b->setEnabled(false);
    stop_button_->setEnabled(true);
    pumpPrograms();
}

void DiagnosticWidget::programResult(const InventoryTarget& target,
                                     const proto::system_info::Applications& apps, QString error) {
    QJsonArray entries;
    if (error.isEmpty()) {
        received_bytes_ += static_cast<qint64>(apps.ByteSizeLong());
        if (received_bytes_ > kGroupBudget) error = tr("Collection limit reached");
        else {
            for (const auto& app : apps.application()) {
                const auto name = QString::fromStdString(app.name()).trimmed();
                if (name.isEmpty()) continue;
                entries.append(QJsonArray{name, QString::fromStdString(app.version()).trimmed(),
                                          QString::fromStdString(app.publisher()).trimmed()});
            }
            if (entries.isEmpty()) error = tr("Empty application list");
        }
    }
    // Never serialize the address book configuration, installation paths or credentials.
    QString name = target.name;
    if (!target.address.isEmpty() && target.address != name)
        name = name.isEmpty() ? target.address : QStringLiteral("%1 [%2]").arg(name, target.address);
    programs_rows_.append(QJsonObject{
        {QStringLiteral("name"), name}, {QStringLiteral("apps"), entries}, {QStringLiteral("error"), error},
        {QStringLiteral("time"), QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yyyy HH:mm:ss"))}});
}

bool DiagnosticWidget::writePrograms() const {
    QFile page(QStringLiteral(":/reports/programs.html"));
    if (!page.open(QIODevice::ReadOnly)) return false;
    const auto html = page.readAll();
    const QByteArray marker("<div id=\"report\" hidden>");
    const int pos = html.indexOf(marker);
    if (pos < 0 || html.count(marker) != 1) return false;
    // Keep host-provided strings outside script and markup. The viewer only
    // renders decoded fields as text nodes.
    const auto data = QJsonDocument(programs_rows_).toJson(QJsonDocument::Compact).toBase64();
    const auto split = pos + marker.size();
    QSaveFile out(programs_path_);
    return out.open(QIODevice::WriteOnly) && out.write(html.constData(), split) == split &&
        out.write(data) == data.size() &&
        out.write(html.constData() + split, html.size() - split) == html.size() - split && out.commit();
}

void DiagnosticWidget::pumpPrograms() {
    if (!collecting_ || programs_path_.isEmpty()) return;
    while (running_.size() < 2 && !pending_.isEmpty()) {
        auto work = std::make_shared<Work>();
        work->target = pending_.dequeue();
        const auto& t = work->target;
        QString error;
        if (online_.value(t.key, t.online_state) == 0) error = tr("Offline");
        else if (t.config.username.empty() || t.config.password.empty())
            error = tr("Host credentials are missing in the address book");
        else if (received_bytes_ >= kGroupBudget) error = tr("Collection limit reached");
        if (!error.isEmpty()) {
            programResult(t, {}, error);
            continue;
        }
        running_.append(work);
        work->request = new DiagnosticRequest(t.config,
            [this, work](const proto::system_info::Applications& apps, const QString& reason) {
                if (programs_path_.isEmpty() || !running_.removeOne(work)) return;
                programResult(work->target, apps, reason);
                QTimer::singleShot(0, this, &DiagnosticWidget::pumpPrograms);
            }, this);
        work->request->begin();
    }
    const int done = programs_rows_.size();
    programs_button_->setText(tr("Programs %1 / %2").arg(done).arg(done + running_.size() + pending_.size()));
    if (!pending_.isEmpty() || !running_.isEmpty()) return;
    const auto path = programs_path_;
    const bool saved = writePrograms();
    stop();
    if (!saved) {
        QMessageBox::warning(this, tr("Program versions"), tr("Could not save the software report."));
        return;
    }
    auto* result = new QMessageBox(QMessageBox::Information, tr("Program versions"), {}, QMessageBox::Ok, this);
    result->setAttribute(Qt::WA_DeleteOnClose);
    result->setTextFormat(Qt::PlainText);
    result->setText(tr("Report saved. Open it in your browser.\n%1").arg(path));
    result->open();
}

void DiagnosticWidget::collect(bool selected_only) {
    if (collecting_ || log_request_) return;
    QSet<QString> selected, queued;
    for (auto* row : computers_->selectedItems()) selected.insert(row->data(0, Qt::UserRole).toString());
    for (const auto& target : targets_) {
        if (queued.contains(target.key) || (selected_only && !selected.contains(target.key))) continue;
        queued.insert(target.key); pending_.enqueue(target);
    }
    if (pending_.isEmpty()) return;
    collecting_ = true; received_bytes_ = 0; log_button_->setEnabled(false); programs_button_->setEnabled(false);
    history_mode_ = history_->isChecked(); days_value_ = days_->value();
    group_button_->setEnabled(false); selected_button_->setEnabled(false); stop_button_->setEnabled(true);
    pump();
}
void DiagnosticWidget::stop() {
    ++log_epoch_;
    programs_rows_ = {};
    programs_path_.clear();
    if (group_button_) {
        programs_button_->setText(tr("Program versions"));
        programs_button_->setEnabled(true);
    }
    if (log_request_) {
        auto* request = log_request_;
        log_request_ = nullptr;
        request->close();
        request->deleteLater();
    }
    if (group_button_) { log_button_->setText(tr("Host log (JSON)")); log_button_->setEnabled(true); }
    collecting_ = false;
    const int not_finished = pending_.size() + running_.size();
    pending_.clear();
    for (const auto& work : running_) if (work->request) delete work->request.data();
    running_.clear();
    if (group_button_) { group_button_->setEnabled(true); selected_button_->setEnabled(true); stop_button_->setEnabled(false); }
    if (not_finished && group_button_) rebuild();
    if (not_finished && group_button_) status_->setText(tr("Stopped. %1 computers were not completed; previous observations remain dated as before.").arg(not_finished));
}
void DiagnosticWidget::pump() {
    if (!collecting_ || !programs_path_.isEmpty()) return;
    while (running_.size() < 2 && !pending_.isEmpty() && received_bytes_ < kGroupBudget) {
        auto work = std::make_shared<Work>(); work->target = pending_.dequeue(); work->history = history_mode_;
        proto::system_info::DiagnosticsRequest request; request.set_channel(0); request.set_days(days_value_); request.set_limit(50);
        work->requests.enqueue(request); running_.append(work);
        requestNext(work);
    }
    if (received_bytes_ >= kGroupBudget && !pending_.isEmpty()) {
        status_->setText(tr("The 32 MiB collection budget was reached. %1 computers remain unqueried; narrow the list or period.").arg(pending_.size()));
        pending_.clear();
    } else status_->setText(tr("Running: %1; waiting: %2. Read-only requests, at most two computers at once.").arg(running_.size()).arg(pending_.size()));
    if (running_.isEmpty() && pending_.isEmpty()) {
        programs_button_->setEnabled(true);
        log_button_->setEnabled(true);
        collecting_ = false; group_button_->setEnabled(true); selected_button_->setEnabled(true); stop_button_->setEnabled(false);
    }
}
void DiagnosticWidget::requestNext(const std::shared_ptr<Work>& work) {
    if (!collecting_ || !running_.contains(work)) return;
    if (work->target.config.username.empty() || work->target.config.password.empty()) {
        work->failures.append(tr("Host credentials are missing in the address book")); finish(work); return;
    }
    if (work->requests.isEmpty()) { finish(work); return; }
    const auto request = work->requests.dequeue();
    QElapsedTimer started;
    started.start();
    work->request = new DiagnosticRequest(work->target.config, request,
        [this, work, request, started](const proto::system_info::DiagnosticsReport& report, const QString& error) {
        if (!collecting_ || !running_.contains(work)) return;
        work->request = nullptr;
        using R = proto::system_info::DiagnosticsReport;
        if (!error.isEmpty()) {
            if (report.status() == R::ACCESS_DENIED) work->pages.append(diagnosticPage(report));
            work->failures.append(error); finish(work); return;
        }
        if (report.status() == R::BUSY && work->busy_retries++ < 2) {
            work->requests.prepend(request);
            QTimer::singleShot(1500, this, [this, work]() { requestNext(work); }); return;
        }
        work->busy_retries = 0;
        auto page = diagnosticPage(report);
        // Keep the receipt with the page, so displaying cached observations
        // does not turn the age of a previous diagnostic into a clock warning.
        if (!report.channel() && report.status()==R::SUCCESS && common::monitor_clock::valid(report.collected_at())) {
            page.insert(QStringLiteral("received_at_utc"),QString::number(QDateTime::currentSecsSinceEpoch()));
            if (common::monitor_clock::valid(report.host_time_utc())) {
                page.insert(QStringLiteral("host_time_utc"),QString::number(qint64(report.host_time_utc())));
                if (common::monitor_clock::valid(report.router_time_utc()))
                    page.insert(QStringLiteral("router_time_utc"),QString::number(qint64(report.router_time_utc())));
            }
        }
        const int bytes = QJsonDocument(page).toJson(QJsonDocument::Compact).size();
        received_bytes_ += bytes;
        if (work->bytes + bytes > kHostBudget || received_bytes_ > kGroupBudget) {
            work->failures.append(tr("Collection size limit reached; history is incomplete")); finish(work); return;
        }
        work->bytes += bytes; work->pages.append(page);
        if (report.status() != R::SUCCESS) {
            work->failures.append(diagnosticChannel(request.channel()) + QStringLiteral(": ") + diagnosticStatus(report.status()));
            if (report.status() == R::ACCESS_DENIED || report.status() == R::DISABLED || !request.channel()) { finish(work); return; }
        }
        if (request.channel() == 0 && report.status() == R::SUCCESS) {
            QSet<uint32_t> queued_channels;
            for (uint32_t channel : report.event_channels()) {
                if (channel < 1 || channel > 4 || !(report.enabled_modules() & common::diagnostics::channelModule(channel))) continue;
                if (queued_channels.contains(channel)) continue;
                queued_channels.insert(channel);
                auto next = request; next.set_channel(channel); work->requests.enqueue(next);
            }
        } else if (report.more() && work->history && report.status() == R::SUCCESS) {
            if (++work->page_count < 20 && report.next_before_record() &&
                (!request.before_record() || report.next_before_record() < request.before_record())) {
                auto next = request; next.set_before_record(report.next_before_record()); work->requests.prepend(next);
            } else work->failures.append(tr("Page limit or invalid cursor: history is incomplete"));
        }
        if (work->requests.isEmpty()) { finish(work); return; }
        // Display the snapshot without waiting for all event channels. Keep
        // the committed report separate until this attempt finishes.
        if (!request.channel()) rebuild();
        // Space request starts, not the end of one and the start of the next.
        const int remaining = int(qMax<qint64>(0, 1100 - started.elapsed()));
        QTimer::singleShot(remaining, this, [this, work]() { requestNext(work); });
    }, this);
    work->request->begin();
}
void DiagnosticWidget::finish(const std::shared_ptr<Work>& work) {
    QJsonObject result;
    result.insert(QStringLiteral("name"), work->target.name); result.insert(QStringLiteral("group"), work->target.group);
    result.insert(QStringLiteral("address"), work->target.address);
    result.insert(QStringLiteral("attempted_at_utc"), QString::number(QDateTime::currentSecsSinceEpoch()));
    result.insert(QStringLiteral("result"), work->failures.isEmpty() ? tr("Received; review source coverage and dates") : work->failures.join(QStringLiteral("; ")));
    bool permission_denied = false;
    for (const auto& page : work->pages) {
        if (page.toObject().value(QStringLiteral("status")).toInt() ==
            proto::system_info::DiagnosticsReport::ACCESS_DENIED) permission_denied = true;
    }
    result.insert(QStringLiteral("permission_denied"), permission_denied);
    result.insert(QStringLiteral("pages"), work->pages);
    result = diagnosticMergeAttempt(results_.value(work->target.key), result);
    if (result.value(QStringLiteral("showing_previous_observations")).toBool()) {
        const QString message = result.value(QStringLiteral("result")).toString() +
            QStringLiteral("; ") + tr("Showing previous observations");
        result.insert(QStringLiteral("result"), message);
    }
    const int new_size = QJsonDocument(result).toJson(QJsonDocument::Compact).size();
    cache_bytes_ -= result_sizes_.take(work->target.key);
    results_.remove(work->target.key);
    while (cache_bytes_ + new_size > kCacheBudget && !results_.isEmpty()) {
        auto oldest = results_.cbegin();
        for (auto i = results_.cbegin(); i != results_.cend(); ++i)
            if (i.value().value(QStringLiteral("attempted_at_utc")).toString().toLongLong() <
                oldest.value().value(QStringLiteral("attempted_at_utc")).toString().toLongLong()) oldest = i;
        const QString key = oldest.key(); cache_bytes_ -= result_sizes_.take(key); results_.remove(key); result_auth_.remove(key);
        emit resultChanged(key);
    }
    results_.insert(work->target.key, result);
    result_auth_.insert(work->target.key, work->target.config);
    result_sizes_.insert(work->target.key, new_size); cache_bytes_ += new_size;
    running_.removeAll(work);
    rebuild(); emit resultChanged(work->target.key);
    // Avoid recursion when many records have missing credentials.
    QTimer::singleShot(0, this, [this]() { pump(); });
}
QJsonObject DiagnosticWidget::displayResult(const QString& key) const {
    for (const auto& work : running_) {
        if (work->target.key != key || work->pages.isEmpty()) continue;
        QJsonObject preview;
        preview.insert(QStringLiteral("pages"), work->pages);
        preview.insert(QStringLiteral("reading_events"), true);
        preview.insert(QStringLiteral("result"), tr("Reading Windows events…"));
        return preview;
    }
    return results_.value(key);
}
void DiagnosticWidget::rebuild() {
    const int column = computers_->currentColumn();
    const QString current = computers_->currentItem() ? computers_->currentItem()->data(0, Qt::UserRole).toString() : QString();
    QSet<QString> selected;
    for (auto* row : computers_->selectedItems()) selected.insert(row->data(0, Qt::UserRole).toString());
    const QSignalBlocker blocker(computers_);
    const bool sorting = computers_->isSortingEnabled();
    const int sort_column = computers_->header()->sortIndicatorSection();
    const auto sort_order = computers_->header()->sortIndicatorOrder();
    const int vertical = computers_->verticalScrollBar()->value();
    const int horizontal = computers_->horizontalScrollBar()->value();
    computers_->setSortingEnabled(false);
    computers_->setUpdatesEnabled(false); computers_->clear();
    QTreeWidgetItem* restored_current = nullptr;
    const QSettings prefs;
    for (const auto& target : targets_) {
        const auto result = displayResult(target.key);
        const bool reading = result.value(QStringLiteral("reading_events")).toBool();
        const auto inventory = diagnosticInventory(result);
        const auto disk = diagnosticCheck(result, QStringLiteral("system_disk"));
        const auto antivirus = diagnosticCheck(result, QStringLiteral("antivirus"));
        const auto action = diagnosticAction(result);
        QString coverage = result.isEmpty() ? tr("Not checked") : result.value(QStringLiteral("result")).toString();
        if (result.value(QStringLiteral("showing_previous_observations")).toBool()) coverage = tr("Previous observations; latest request failed");
        else if (!result.isEmpty() && diagnosticIncomplete(result)) coverage = tr("Partial data; see collection details");
        if (result.value(QStringLiteral("permission_denied")).toBool()) coverage = tr("Router administrator access required");
        if (reading) coverage = tr("Reading Windows events…");
        const auto bytes_total = checkBytes(disk, "total");
        const auto online = online_.value(target.key, target.online_state);
        auto* row = new DiagnosticComputerItem(computers_, {target.name, target.address,
            online > 0 ? tr("Online") : online == 0 ? tr("Offline") : tr("Unknown"), QString(),
            diagnosticInventoryValue(inventory, QStringLiteral("cpu_model")),
            diagnosticInventoryValue(inventory, QStringLiteral("cpu_cores")),
            diagnosticInventoryValue(inventory, QStringLiteral("cpu_threads")),
            diagnosticInventoryValue(inventory, QStringLiteral("ram_bytes")),
            diagnosticInventoryValue(inventory, QStringLiteral("os_name")),
            diagnosticInventoryValue(inventory, QStringLiteral("os_arch")),
            bytes_total ? diskName(disk) : tr("No data"), bytes_total ? displayBytes(bytes_total) : tr("No data"),
            bytes_total ? displayBytes(checkBytes(disk, "value")) : tr("No data"),
            diagnosticCheckValue(antivirus), action.text,
            reading ? QStringLiteral("…") : result.isEmpty() ? tr("No data") : tr("%1 / %2").arg(diagnosticGroupCount(result)).arg(diagnosticEvents(result).size()),
            timestamp(diagnosticCollectedAt(result)), tr("No data"), cleanup_results_.value(target.key, coverage)});
        row->setData(0, Qt::UserRole, target.key); row->setSelected(selected.contains(target.key));
        row->setCheckState(Marked, prefs.value(markPrefix_ + target.key, false).toBool()
                                     ? Qt::Checked : Qt::Unchecked);
        row->setIcon(Name, computerPresenceIcon(online));
        row->setData(Online, kSortValueRole, online + 1);
        auto* options = new QPushButton(tr("Settings…"), computers_);
        options->setEnabled(online > 0);
        options->setFocusPolicy(Qt::NoFocus);
        connect(options, &QPushButton::clicked, this, [this, key = target.key] {
            for (const auto& current : targets_) {
                if (current.key != key || online_.value(key, current.online_state) <= 0) continue;
                openHostPreferences(current, this);
                return;
            }
        });
        computers_->setItemWidget(row, Preferences, options);
        for (const auto& field : {qMakePair(Cores, QStringLiteral("cpu_cores")), qMakePair(Threads, QStringLiteral("cpu_threads"))}) {
            const auto count = static_cast<quint64>(inventory.value(field.second).toDouble());
            if (count) row->setData(field.first, kSortValueRole, QVariant::fromValue<qulonglong>(count));
        }
        const auto ram = inventory.value(QStringLiteral("ram_bytes")).toString().toULongLong();
        if (ram) row->setData(Ram, kSortValueRole, QVariant::fromValue<qulonglong>(ram));
        row->setToolTip(Cpu, row->text(Cpu).toHtmlEscaped());
        row->setToolTip(Os, QString(row->text(Os) + QLatin1Char(' ') + inventory.value(QStringLiteral("os_version")).toString()).toHtmlEscaped());
        if (ram) row->setToolTip(Ram, inventory.value(QStringLiteral("ram_source")).toString() == QStringLiteral("usable_physical_memory") ?
            tr("Usable memory; installed capacity is unavailable.") : tr("Installed memory"));
        if (bytes_total) {
            row->setData(Size, kSortValueRole, QVariant::fromValue<qulonglong>(bytes_total));
            row->setData(Free, kSortValueRole, QVariant::fromValue<qulonglong>(checkBytes(disk, "value")));
        }
        if (!reading && !result.isEmpty()) row->setData(EventCount, kSortValueRole, diagnosticEvents(result).size());
        const auto collected = diagnosticCollectedAt(result);
        if (collected > 0) row->setData(Collected, kSortValueRole, collected);
        for (const auto& item : result.value(QStringLiteral("pages")).toArray()) {
            const auto page=item.toObject();
            const auto received=page.value(QStringLiteral("received_at_utc")).toString().toLongLong();
            auto host=page.value(QStringLiteral("host_time_utc")).toString().toLongLong();
            if (!host) host=page.value(QStringLiteral("collected_at_utc")).toString().toLongLong();
            if (!common::monitor_clock::valid(received) || !common::monitor_clock::valid(host)) continue;
            const auto router=page.value(QStringLiteral("router_time_utc")).toString().toLongLong();
            const bool by_router=common::monitor_clock::valid(router);
            const auto offset=host-(by_router?router:received);
            row->setText(ClockOffset,clockDifference(offset)+QStringLiteral(" · ")+clockSource(by_router));
            row->setData(ClockOffset,kSortValueRole,qAbs(offset));
            row->setToolTip(ClockOffset,clockComparison(host,received,router));
            if (common::monitor_clock::warning(offset)) row->setForeground(ClockOffset,QColor(190,44,30));
            break;
        }
        const int severity = diagnosticSeverity(result);
        if (!result.isEmpty()) row->setData(Attention, kSortValueRole, severity);
        if (severity >= 2) {
            row->setIcon(Attention, style()->standardIcon(severity == 3 ? QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxWarning));
            row->setToolTip(Attention, diagnosticAttentionText(result));
        }
        row->setToolTip(Free, diagnosticCheckDetail(disk)); row->setToolTip(Antivirus, diagnosticCheckDetail(antivirus));
        const auto uptime = diagnosticCheck(result, QStringLiteral("system_uptime"));
        if (!uptime.isEmpty()) {
            row->setText(Uptime, diagnosticCheckValue(uptime));
            row->setData(Uptime, kSortValueRole, checkBytes(uptime, "value"));
            row->setToolTip(Uptime, diagnosticCheckDetail(uptime));
        } else row->setText(Uptime, tr("No data"));
        const auto modules = diagnosticCheck(result, QStringLiteral("kes_update"));
        const auto restart = diagnosticCheck(result, QStringLiteral("kes_restart"));
        const bool old = result.value(QStringLiteral("showing_previous_observations")).toBool();
        row->setText(Kes, old ? tr("Previous data") : diagnosticKesSummary(modules, restart));
        row->setToolTip(Kes, action.detail);
        if (!old && (diagnosticKesReview(modules) || diagnosticKesReview(restart)))
            row->setForeground(Kes, QColor(QStringLiteral("#995000")));
        if (old) {
            row->setText(Uptime, tr("Previous data"));
            row->setData(Uptime, kSortValueRole, QVariant());
        }
        row->setData(ActionHint, kSortValueRole, action.severity);
        row->setToolTip(ActionHint, action.detail);
        if (action.severity >= 2) {
            row->setForeground(ActionHint, QColor(action.severity == 3 ? QStringLiteral("#b51c1c") : QStringLiteral("#995000")));
            row->setIcon(ActionHint, style()->standardIcon(action.severity == 3 ?
                QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxWarning));
        }
        row->setToolTip(Outcome, diagnosticDetails(result));
        if (disk.value(QStringLiteral("state")).toInt() >= 2 && disk.value(QStringLiteral("state")).toInt() <= 3)
            row->setForeground(Free, QColor(QStringLiteral("#c82f2b")));
        if (result.value(QStringLiteral("showing_previous_observations")).toBool()) row->setForeground(Collected, QColor(QStringLiteral("#746654")));
        if (target.key == current) restored_current = row;
    }
    computers_->header()->setSortIndicator(sort_column, sort_order);
    computers_->setSortingEnabled(sorting);
    if (restored_current) computers_->setCurrentItem(restored_current,
        column >= 0 && !computers_->isColumnHidden(column) ? column : Name, QItemSelectionModel::NoUpdate);
    else if (computers_->topLevelItemCount()) computers_->setCurrentItem(computers_->topLevelItem(0), Name,
        computers_->selectedItems().isEmpty() ? QItemSelectionModel::ClearAndSelect : QItemSelectionModel::NoUpdate);
    computers_->verticalScrollBar()->setValue(restored_current ? vertical : 0);
    computers_->horizontalScrollBar()->setValue(horizontal);
    computers_->setUpdatesEnabled(true); showDetails();
}
void DiagnosticWidget::fitProtectionDetails() {
    // QTreeWidget elides wrapped text unless the row also reserves its height.
    const auto metrics = protection_->fontMetrics();
    const int width = qMax(100, protection_->columnWidth(2) - 16);
    for (int i = 0; i < protection_->topLevelItemCount(); ++i) {
        auto* row = protection_->topLevelItem(i);
        if (!row->data(0, Qt::UserRole).toBool()) continue;
        const auto bounds = metrics.boundingRect(QRect(0, 0, width, 1000), Qt::TextWordWrap, row->text(2));
        row->setSizeHint(0, QSize(150, qMin(metrics.lineSpacing() * 8, bounds.height()) + 8));
    }
}
void DiagnosticWidget::showDetails() {
    syncShadows();
    const QSignalBlocker event_blocker(events_);
    events_->clear(); checks_->clear(); protection_->clear(); details_->clear(); xml_->clear(); explanation_->clear();
    collection_details_->clear(); coverage_->clear();
    auto* selected = computers_->currentItem(); if (!selected) return;
    const auto result = displayResult(selected->data(0, Qt::UserRole).toString());
    const auto inventory = diagnosticInventory(result);
    collection_details_->setPlainText(diagnosticDetails(result));
    coverage_->setText(result.value(QStringLiteral("reading_events")).toBool() ? tr("Reading Windows events…") :
        result.isEmpty() ? tr("Select computers and start a diagnostic check.") :
        tr("Received %1 events in %2 groups. %3").arg(diagnosticEvents(result).size()).arg(diagnosticGroupCount(result))
        .arg(diagnosticIncomplete(result) ? tr("Coverage is incomplete or observations are old; see collection details.") : tr("Only events retained by Windows for the requested period are available.")));
    auto accent = [](QTreeWidgetItem* row, int column, int severity) {
        auto font = row->treeWidget()->font();
        font.setWeight(QFont::DemiBold);
        row->setFont(column, font);
        const auto color = severity == 3 ? "#982e27" : severity == 2 ? "#86580d" : "#126550";
        const auto fill = severity == 3 ? "#fde7e5" : severity == 2 ? "#fff0ce" : "#ddf4eb";
        row->setForeground(column, QColor(QString::fromLatin1(color)));
        row->setBackground(column, QColor(QString::fromLatin1(fill)));
    };
    auto eventAccent = [&](QTreeWidgetItem* row, int level) {
        if (level == 1 || level == 2) accent(row, 3, 3);
        else if (level == 3) accent(row, 3, 2);
    };
    for (const auto& check : diagnosticChecks(result)) {
        const QString key = check.value(QStringLiteral("key")).toString();
        const bool warning = check.value(QStringLiteral("state")).toInt() >= 2 && check.value(QStringLiteral("state")).toInt() <= 3;
        if (key == QStringLiteral("system_disk") || key.startsWith(QStringLiteral("disk:"))) {
            const auto total = checkBytes(check, "total"), free = checkBytes(check, "value");
            const auto volume = diagnosticVolume(inventory, key);
            auto* row = new QTreeWidgetItem(checks_, {diskName(check), diagnosticVolumeLabel(volume),
                diagnosticVolumeMedia(inventory, volume), QString(),
                total ? displayBytes(total) : tr("No data"), total ? displayBytes(free) : tr("No data")});
            if (total) row->setData(3, CapacityDelegate::UsedRole, 1.0 - double(free) / double(total));
            row->setData(3, CapacityDelegate::WarningRole, warning);
            row->setSizeHint(0, QSize(100, 34));
            row->setToolTip(1, row->text(1).toHtmlEscaped());
            if (total || warning) accent(row, 5, warning ? 3 : 1);
            row->setToolTip(0, key == QStringLiteral("system_disk") ? tr("System disk") : QString());
        } else {
            auto* row = new QTreeWidgetItem(protection_, {diagnosticCheckName(key), diagnosticCheckValue(check), diagnosticCheckDetail(check)});
            row->setToolTip(2, row->text(2).toHtmlEscaped());
            const int state = check.value(QStringLiteral("state")).toInt();
            if (warning || diagnosticKesReview(check)) accent(row, 1, state == 3 ? 3 : 2);
            else if (state == 1) accent(row, 1, 1);
            if (key == QStringLiteral("kes_update") || key == QStringLiteral("kes_restart"))
                row->setData(0, Qt::UserRole, true);
        }
    }
    fitProtectionDetails();
    const QString filter = search_->text();
    const int channel_filter = source_filter_->currentData().toInt();
    const int level_filter = level_filter_->currentData().toInt();
    QMap<QString, QVector<QJsonObject>> groups;
    QVector<QJsonObject> chronological;
    for (const auto& event : diagnosticEvents(result)) {
        const int level = event.value(QStringLiteral("level")).toInt();
        if (channel_filter && event.value(QStringLiteral("channel")).toInt() != channel_filter) continue;
        if (level_filter && level != level_filter) continue;
        const QString haystack = event.value(QStringLiteral("provider")).toString() + QLatin1Char(' ') +
            QString::number(event.value(QStringLiteral("event_id")).toInt()) + QLatin1Char(' ') + event.value(QStringLiteral("message")).toString();
        if (!filter.isEmpty() && !haystack.contains(filter, Qt::CaseInsensitive)) continue;
        chronological.append(event); groups[diagnosticEventGroupKey(event)].append(event);
    }
    const auto add_event = [this, &eventAccent](QTreeWidgetItem* parent, const QJsonObject& event) {
        const QString time = timestamp(event.value(QStringLiteral("time_utc")).toString().toLongLong());
        const QStringList values = {time + QStringLiteral("  ") + diagnosticEventTitle(event), event.value(QStringLiteral("provider")).toString(),
            QString::number(event.value(QStringLiteral("event_id")).toInt()), diagnosticEventLevel(event.value(QStringLiteral("level")).toInt()),
            QStringLiteral("1"), time, time, diagnosticChannel(event.value(QStringLiteral("channel")).toInt())};
        auto* row = parent ? new QTreeWidgetItem(parent, values) : new QTreeWidgetItem(events_, values);
        row->setData(0, Qt::UserRole, event); row->setToolTip(0, event.value(QStringLiteral("message")).toString().toHtmlEscaped());
        const int level = event.value(QStringLiteral("level")).toInt();
        eventAccent(row, level);
    };
    events_->setRootIsDecorated(grouped_->isChecked());
    if (grouped_->isChecked()) {
        QVector<QVector<QJsonObject>> sorted_groups;
        for (const auto& group : groups) sorted_groups.append(group);
        std::sort(sorted_groups.begin(), sorted_groups.end(), [](const QVector<QJsonObject>& a, const QVector<QJsonObject>& b) {
            return a.front().value(QStringLiteral("time_utc")).toString().toLongLong() > b.front().value(QStringLiteral("time_utc")).toString().toLongLong();
        });
        for (const auto& group : sorted_groups) {
            const auto& event = group.front();
            auto* row = new QTreeWidgetItem(events_, {diagnosticEventTitle(event), event.value(QStringLiteral("provider")).toString(),
                QString::number(event.value(QStringLiteral("event_id")).toInt()), diagnosticEventLevel(event.value(QStringLiteral("level")).toInt()),
                QString::number(group.size()), timestamp(group.back().value(QStringLiteral("time_utc")).toString().toLongLong()),
                timestamp(event.value(QStringLiteral("time_utc")).toString().toLongLong()), diagnosticChannel(event.value(QStringLiteral("channel")).toInt())});
            row->setData(0, Qt::UserRole, event); row->setToolTip(0, tr("Expand to see the individual occurrences."));
            eventAccent(row, event.value(QStringLiteral("level")).toInt());
            auto title = events_->font(); title.setWeight(QFont::DemiBold); row->setFont(0, title);
            for (const auto& occurrence : group) add_event(row, occurrence);
        }
    } else for (const auto& event : chronological) add_event(nullptr, event);
    if (events_->topLevelItemCount()) events_->setCurrentItem(events_->topLevelItem(0));
    showEventDetails();
}
void DiagnosticWidget::showEventDetails() {
    details_->clear(); xml_->clear(); explanation_->clear();
    auto* row = events_->currentItem(); if (!row) return;
    const auto event = row->data(0, Qt::UserRole).toJsonObject();
    QString explanation = diagnosticAdvice(event).toHtmlEscaped();
    const QString source = diagnosticAdviceSource(event);
    if (!source.isEmpty()) explanation += QStringLiteral(" <a href=\"%1\">%2</a>").arg(source.toHtmlEscaped(), tr("Explanation source").toHtmlEscaped());
    explanation_->setText(explanation);
    QString text = event.value(QStringLiteral("message")).toString();
    if (text.isEmpty()) text = tr("Windows did not provide a formatted message. Technical details remain available below.");
    if (event.value(QStringLiteral("truncated")).toBool()) text += QLatin1Char('\n') + tr("Event text was truncated by the collection limit.");
    details_->setPlainText(text); xml_->setPlainText(diagnosticPrettyXml(event.value(QStringLiteral("xml")).toString()));
}

void DiagnosticWidget::pause() {
    shadows_->setTarget(nullptr);
    automatic_->setChecked(false); refresh_.stop(); stop();
}
void DiagnosticWidget::setEndpointStatus(const QString& key, int online) {
    online_[key] = online;
    const bool sorting = computers_->isSortingEnabled();
    computers_->setSortingEnabled(false);
    for (int i = 0; i < computers_->topLevelItemCount(); ++i) {
        auto* row = computers_->topLevelItem(i);
        if (row->data(0, Qt::UserRole).toString() != key) continue;
        row->setText(Online, online > 0 ? tr("Online") : online == 0 ? tr("Offline") : tr("Unknown"));
        if (auto* options = computers_->itemWidget(row, Preferences)) options->setEnabled(online > 0);
        row->setIcon(Name, computerPresenceIcon(online));
        row->setData(Online, kSortValueRole, online + 1);
    }
    computers_->setSortingEnabled(sorting);
    syncShadows();
}
void DiagnosticWidget::computerContextMenu(const QPoint& point) {
    auto* row = computers_->itemAt(point); if (!row) return;
    const auto key = row->data(0, Qt::UserRole).toString();
    QMenu menu(this);
    auto* connect_action = menu.addAction(tr("Connect"));
    auto* shadow_action = menu.addAction(tr("Shadow copies..."));
    auto* log_action = menu.addAction(tr("Host log (JSON)"));
    const auto epoch = log_epoch_;
    log_action->setEnabled(!collecting_ && !log_request_ && selectedLogKey() == key);
    auto* update_action = menu.addAction(tr("Update Host..."));
    auto* clean_action = menu.addAction(tr("Clean temporary files..."));
    clean_action->setEnabled(!cleanup_running_.contains(key));
    const auto* action = menu.exec(computers_->viewport()->mapToGlobal(point));
    if (action == connect_action) emit connectRequested(key);
    else if (action == log_action && epoch == log_epoch_ && selectedLogKey() == key) exportHostLog(key);
    else if (action == update_action) emit updateHostRequested(key);
    else if (action == shadow_action) showShadowCopies(key);
    else if (action == clean_action)
        for (const auto& target : targets_) if (target.key == key) { requestCleanup(target); break; }
}
void DiagnosticWidget::requestCleanup(const InventoryTarget& target) {
    if (cleanup_running_.contains(target.key)) return;
    if (QMessageBox::question(this, tr("Remote cleanup"),
        tr("Clean ETLLogs and Windows Temp on %1? Only eligible files older than 7 days will be removed.").arg(target.name),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    cleanup_running_.insert(target.key); cleanup_results_[target.key] = tr("Cleaning..."); rebuild();
    proto::system_info::CleanupRequest query; query.set_run(true);
    auto* request = new CleanupRequest(target.config, query, [this, key = target.key](
        const proto::system_info::CleanupReport& report, const QString& error) {
        using R = proto::system_info::CleanupReport;
        cleanup_running_.remove(key);
        QString result = error;
        if (result.isEmpty()) {
            switch (report.status()) {
                case R::SUCCESS:
                    result = report.outcome() == 1 ? tr("Cleanup started") :
                        tr("Removed %1 files, %2; skipped %3").arg(report.deleted()).arg(displayBytes(report.removed_bytes())).arg(report.skipped());
                    if (report.outcome() == 3) result += tr(" (partial)");
                    if (report.outcome() == 4) result = tr("Cleanup failed (Windows error %1)").arg(report.windows_error());
                    break;
                case R::DISABLED: result = tr("Cleanup is disabled in Host settings"); break;
                case R::ACCESS_DENIED: result = tr("Router administrator access required"); break;
                case R::BUSY: result = tr("Cleanup is already running or temporarily busy"); break;
                default: result = tr("Cleanup is unavailable"); break;
            }
        }
        cleanup_results_[key] = result; rebuild();
    }, this);
    request->begin();
}

QString DiagnosticWidget::selectedLogKey() const {
    const auto rows = computers_->selectedItems();
    return rows.size() == 1 ? rows.front()->data(Name, Qt::UserRole).toString() : QString();
}
void DiagnosticWidget::exportHostLog(const QString& key) {
    if (collecting_ || log_request_) return;
    if (key.isEmpty()) {
        QMessageBox::information(this, tr("Host log (JSON)"), tr("Select one computer."));
        return;
    }
    // A native save dialog can run a nested event loop. Never use a row pointer
    // or credentials held across a change of group, selection or authorization.
    const auto epoch = ++log_epoch_;
    const QPointer<DiagnosticWidget> guard(this);
    const auto path = QFileDialog::getSaveFileName(this, tr("Host log (JSON)"),
        QStringLiteral("aspia-host-log-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")) + QStringLiteral(".json"),
        tr("JSON (*.json)"));
    if (!guard || path.isEmpty() || epoch != log_epoch_ || collecting_ || selectedLogKey() != key) return;
    const auto target = std::find_if(targets_.cbegin(), targets_.cend(),
        [&key](const InventoryTarget& t) { return t.key == key; });
    if (target == targets_.cend()) return;
    using Report = proto::system_info::MonitoringReport;
    proto::system_info::MonitoringRequest query;
    query.set_meter_log(true);
    query.set_history(false);
    query.set_limit(256);
    log_request_ = new MonitoringRequest(target->config, query,
        [this, epoch, key, path](const Report& report, const QString& error) {
            if (epoch != log_epoch_ || !log_request_) return;
            stop();
            if (selectedLogKey() != key) return;
            QString failure = error;
            if (failure.isEmpty()) {
                if (report.status() == Report::ACCESS_DENIED) failure = tr("Router administrator access required");
                else if (report.status() == Report::BUSY) failure = tr("Host is busy. Try again later.");
                else if (report.status() != Report::SUCCESS || !report.current().has_meter() ||
                         report.meter_samples_size() > 360 || report.records_size() > 256 || report.more())
                    failure = tr("Host log unavailable. Check the Host version and connection.");
            }
            if (!failure.isEmpty()) {
                QMessageBox::warning(this, tr("Host log (JSON)"), failure);
                return;
            }
            const auto data = trafficLogJson(report);
            QSaveFile file(path);
            if (data.isEmpty() || !file.open(QIODevice::WriteOnly) ||
                file.write(data) != data.size() || !file.commit())
                QMessageBox::warning(this, tr("Export failed"), file.errorString());
        }, this);
    group_button_->setEnabled(false); selected_button_->setEnabled(false); stop_button_->setEnabled(true);
    log_button_->setText(tr("Reading Host log…")); log_button_->setEnabled(false); programs_button_->setEnabled(false);
    log_request_->begin();
}
void DiagnosticWidget::exportReport(bool html) {
    QJsonArray computers; QSet<QString> seen;
    for (const auto& target : targets_) {
        if (seen.contains(target.key)) continue; seen.insert(target.key);
        auto result = results_.value(target.key);
        result.insert(QStringLiteral("name"), target.name); result.insert(QStringLiteral("group"), target.group); result.insert(QStringLiteral("address"), target.address);
        if (!result.contains(QStringLiteral("result"))) result.insert(QStringLiteral("result"), tr("Not checked"));
        computers.append(result);
    }
    QJsonObject report; report.insert(QStringLiteral("schema"), QStringLiteral("aspia-diagnostics/1"));
    report.insert(QStringLiteral("exported_at_utc"), QString::number(QDateTime::currentSecsSinceEpoch()));
    report.insert(QStringLiteral("computers"), computers);
    const auto path = QFileDialog::getSaveFileName(this, tr("Export diagnostic observations"),
        html ? QStringLiteral("aspia-diagnostics.html") : QStringLiteral("aspia-diagnostics.json"),
        html ? tr("HTML (*.html)") : tr("JSON (*.json)"));
    if (path.isEmpty()) return;
    const QByteArray data = html ? diagnosticHtml(report).toUtf8() : QJsonDocument(report).toJson(QJsonDocument::Compact);
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly) || output.write(data) != data.size() || !output.commit())
        QMessageBox::warning(this, tr("Export failed"), output.errorString());
}
}
