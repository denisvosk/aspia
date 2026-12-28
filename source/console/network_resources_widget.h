// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_NETWORK_RESOURCES_WIDGET_H
#define CONSOLE_NETWORK_RESOURCES_WIDGET_H
#include "console/network_resources_model.h"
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
    void refresh(bool force=false);
    void pump();
    void next(const std::shared_ptr<Work>& work);
    void rebuild();
    void showDetails();
    void fileMenu(const QPoint& position);
    void exportCsv();
    void exportAccountsMatrix();
    QVector<InventoryTarget> queryTargets() const;
    QString selectedKey()const;
    const InventoryTarget* target(const QString& key)const;
    QVector<InventoryTarget> targets_, directory_targets_;
    NetworkResourceCache cache_;
    struct View {QString selected,server,search;bool single=false;};
    QCache<QString,View> views_{32};
    QString group_key_;
    QString restore_selected_,restore_server_;
    QPushButton* force_button_=nullptr;
    QLabel* progress_=nullptr;
    QQueue<InventoryTarget> pending_;
    QVector<std::shared_ptr<Work>> running_;
    bool collecting_=false,force_=false;
    QWidget* controls_=nullptr;
    QTabWidget* detail_tabs_=nullptr;
    QTreeWidget* computers_=nullptr;
    QTreeWidget* files_=nullptr;
    QTreeWidget* accounts_=nullptr;
    QCheckBox* show_all_=nullptr;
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
