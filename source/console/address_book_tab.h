//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#ifndef CONSOLE_ADDRESS_BOOK_TAB_H
#define CONSOLE_ADDRESS_BOOK_TAB_H

#include "base/macros_magic.h"
#include "client/router_config.h"
#include "client/online_checker/online_checker.h"
#include "proto/address_book.pb.h"
#include "console/inventory_report.h"
#include "ui_address_book_tab.h"

#include <optional>
#include <QElapsedTimer>
#include <QTimer>
#include <QSet>
#include <memory>

class QTabWidget;
class QLabel;

namespace console {

class ComputerItem;
class DiagnosticWidget;
class MonitoringController;
class MonitoringWidget;
class NetworkResourcesWidget;
class NetworkDiagnosticsWidget;

class AddressBookTab final
    : public QWidget,
      public client::OnlineChecker::Delegate
{
    Q_OBJECT

public:
    ~AddressBookTab() final;

    static AddressBookTab* createNew(QWidget* parent);
    static AddressBookTab* openFromFile(const QString& file_path, QWidget* parent);

    QString addressBookName() const;
    QString addressBookGuid() const;
    const QString& filePath() const { return file_path_; }
    ComputerItem* currentComputer() const;
    std::string displayName() const;
    proto::address_book::ComputerGroup* currentComputerGroup() const;
    proto::address_book::ComputerGroup* rootComputerGroup();
    void setChanged(bool changed);
    bool isChanged() const { return is_changed_; }

    AddressBookTab* duplicateTab() const;

    bool save();
    bool saveAs();
    void reloadAll();

    bool isRouterEnabled() const;
    std::optional<client::RouterConfig> routerConfig() const;

    void retranslateUi();

    // All tools share the group tree; only the right-hand page changes.
    QTabWidget* toolTabs();
    DiagnosticWidget* diagnosticsWidget() const { return diagnostics_; }
    QVector<QWidget*> toolControls();
    int activeToolIndex() const;
    MonitoringController* monitoringController() const { return monitoring_; }
    QVector<InventoryTarget> currentInventoryTargets();
    ComputerTree* computerTree() const { return ui.tree_computer; }
    void refreshToolTargets();

public slots:
    void addComputerGroup();
    void addComputer();
    void copyComputer();
    void modifyAddressBook();
    void modifyComputerGroup();
    void modifyComputer();
    void removeComputerGroup();
    void removeComputer();
    void startOnlineChecker();
    void stopOnlineChecker();
    void showDiagnostics();
    void showStatistics();
    void showNetworkResources();
    void showNetworkDiagnostics();
    void requestHostUpdate(const QString& key);
    void requestShadowCopies(const QString& key);

signals:
    void sig_addressBookChanged(bool changed);
    void sig_targetsChanged(const QVector<console::InventoryTarget>& targets);
    void sig_endpointSelected(const QString& key);
    void sig_computerGroupActivated(bool activated, bool is_root);
    void sig_computerActivated(bool activated);
    void sig_computerGroupContextMenu(const QPoint& point, bool is_root);
    void sig_computerContextMenu(ComputerItem* comouter_item, const QPoint& point);
    void sig_computerDoubleClicked(const proto::address_book::Computer& computer);
    void sig_updateStateForComputers(bool started);

protected:
    // ConsoleTab implementation.
    void showEvent(QShowEvent* event) final;
    void keyPressEvent(QKeyEvent* event) final;

    // client::OnlineChecker::Delegate implementation.
    void onOnlineCheckerResult(int computer_id, bool online) final;
    void onOnlineCheckerFinished() final;
    void onOnlineCheckerDetails(int computer_id, const proto::HostStatus& details) final;

private slots:
    void onGroupItemClicked(QTreeWidgetItem* item, int column);
    void onGroupContextMenu(const QPoint& point);
    void onGroupItemCollapsed(QTreeWidgetItem* item);
    void onGroupItemExpanded(QTreeWidgetItem* item);
    void onGroupItemDropped();
    void onComputerItemClicked(QTreeWidgetItem* item, int column);
    void onComputerContextMenu(const QPoint& point);
    void onComputerItemDoubleClicked(QTreeWidgetItem* item, int column);

private:
    AddressBookTab(const QString& file_path,
                   proto::address_book::File&& file,
                   proto::address_book::Data&& data,
                   std::string&& key,
                   QWidget* parent);

    QByteArray saveState();
    quint32 hiddenLiveColumns() const;
    void showLiveColumns(bool visible);
    quint32 live_hidden_ = 0;
    bool live_visible_ = false;
    void restoreState(const QByteArray& state);
    void updateComputerList(ComputerGroupItem* computer_group);
    bool saveToFile(const QString& file_path);
    ComputerGroupItem* rootComputerGroupItem();

    static QString parentName(ComputerGroupItem* item);
    static void showOpenError(QWidget* parent, const QString& message);
    static void showSaveError(QWidget* parent, const QString& message);

    void updateDiagnosticIcons();
    void connectEndpoint(const QString& key);
    void openTool(QWidget* widget, const QString& title);
    void updateEndpointIdentity(const QString& key, const QString& name, const QStringList& addresses, int online);
    void ensureDiagnostics();
    void updateHealthToolTip();
    void updateMonitoring(const QString& key = QString());
    Ui::AddressBookTab ui;
    QTabWidget* diagnostic_tabs_ = nullptr;
    DiagnosticWidget* diagnostics_ = nullptr;
    MonitoringController* monitoring_ = nullptr;
    MonitoringWidget* statistics_ = nullptr;
    NetworkResourcesWidget* network_resources_ = nullptr;
    NetworkDiagnosticsWidget* network_diagnostics_ = nullptr;
    QHash<QString, InventoryTarget> endpoint_identity_;
    QWidget* monitoring_controls_ = nullptr;
    QLabel* wan_summary_ = nullptr;
    // Endpoint-scoped evidence survives group switches until a newer online result
    // or an authenticated monitoring response proves that the endpoint is back.
    QSet<QString> monitoring_offline_;

    QString file_path_;
    std::string key_;

    proto::address_book::File file_;
    proto::address_book::Data data_;

    bool is_changed_ = false;

    struct Presence {
        QElapsedTimer age;
        QString checked_at;
        bool online = false;
        QString name;
        QString version;
        QStringList addresses;
        uint32_t desktop = 0;
        bool fresh() const { return age.isValid() && age.elapsed() < 30000; }
    };
    QString presenceKey(ComputerItem* item) const;
    void showPresence(ComputerItem* item, const Presence& presence);
    void showUnconfirmed(ComputerItem* item);
    void checkGroup(bool force);
    QHash<QString, Presence> presence_;
    QSet<int> awaiting_status_;
    QTimer group_timer_;
    quint64 check_generation_ = 0;
    std::unique_ptr<client::OnlineChecker> online_checker_;

    DISALLOW_COPY_AND_ASSIGN(AddressBookTab);
};

} // namespace console

#endif // CONSOLE_ADDRESS_BOOK_TAB_H
