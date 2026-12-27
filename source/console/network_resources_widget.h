// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_RESOURCES_WIDGET_H
#define CONSOLE_NETWORK_RESOURCES_WIDGET_H
#include "console/inventory_report.h"
#include <QWidget>
#include <QHash>
#include <QPointer>
#include <QQueue>
#include <QSet>
class QTreeWidget;
class QLineEdit;
class QComboBox;
class QCheckBox;
class QTabWidget;
class QLabel;
class QPushButton;
namespace console {
class NetworkResourcesRequest;
class NetworkResourcesWidget final:public QWidget {
    Q_OBJECT
public:
    explicit NetworkResourcesWidget(QWidget* parent=nullptr);
    ~NetworkResourcesWidget() final;
    QWidget* controlsWidget() const {return controls_;}
    void setTargets(QVector<InventoryTarget> targets);
    void setDirectoryTargets(QVector<InventoryTarget> targets);
    void selectEndpoint(const QString& key);
    void setEndpointIdentity(const QString& key,const QString& name,const QStringList& addresses);
    void setEndpointStatus(const QString& key,int state);
    void stop();
signals:
    void endpointSelected(const QString& key);
    void connectRequested(const QString& key);
private:
    struct Work {InventoryTarget target;uint32_t cursor=0;int pages=0;
        proto::system_info::NetworkResourcesReport report;QPointer<NetworkResourcesRequest> request;};
    struct CloseWork {InventoryTarget server;proto::system_info::NetworkOpenFile file;};
    void refresh();
    void pump();
    void next(const std::shared_ptr<Work>& work);
    void rebuild();
    void showDetails();
    void fileMenu(const QPoint& position);
    void closeSelectedFiles();
    void nextClose();
    void finishClose();
    bool canClose(const CloseWork& work)const;
    void exportCsv();
    void exportAccountsMatrix();
    void chooseServers();
    QVector<InventoryTarget> queryTargets() const;
    QString selectedKey()const;
    const InventoryTarget* target(const QString& key)const;
    QVector<InventoryTarget> targets_, directory_targets_;
    QSet<QString> selected_servers_;
    QHash<QString,proto::system_info::NetworkResourcesReport> reports_;
    QHash<QString,QString> errors_;
    QQueue<InventoryTarget> pending_;
    QVector<std::shared_ptr<Work>> running_;
    QPointer<NetworkResourcesRequest> close_request_;
    QQueue<CloseWork> pending_closes_;
    QSet<QString> closed_servers_;
    QString close_summary_;
    QStringList close_errors_;
    int closed_count_=0,close_failed_=0;
    bool closing_=false;
    bool collecting_=false;
    QWidget* controls_=nullptr;
    QTabWidget* detail_tabs_=nullptr;
    QTreeWidget* computers_=nullptr;
    QTreeWidget* files_=nullptr;
    QTreeWidget* accounts_=nullptr;
    QLineEdit* search_=nullptr;
    QComboBox* server_filter_=nullptr;
    QPushButton* group_scope_=nullptr;
    QPushButton* selected_scope_=nullptr;
    QPushButton* refresh_=nullptr;
    QPushButton* stop_=nullptr;
    QLabel* details_=nullptr;
};
}
#endif
