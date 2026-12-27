// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_HOST_UPDATE_REQUEST_H
#define CONSOLE_HOST_UPDATE_REQUEST_H
#include "client/status_window.h"
#include "client/system_info_window.h"
#include "client/client_config.h"
#include "proto/system_info.pb.h"
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>
namespace client { class ClientProxy; class StatusWindowProxy; class SystemInfoWindowProxy; }
namespace console {
struct InventoryTarget;
// One authenticated administrative request. All callbacks and deletion occur on the UI thread.
class HostUpdateRequest final : public QObject, public client::StatusWindow, public client::SystemInfoWindow {
    Q_OBJECT
public:
    using Callback = std::function<void(const proto::system_info::HostUpdateReport&, const QString&)>;
    HostUpdateRequest(const client::Config&, const proto::system_info::HostUpdateRequest&, Callback, QObject*);
    ~HostUpdateRequest() final;
    void begin();
    void start(std::shared_ptr<client::SystemInfoControlProxy>) final;
    void setSystemInfo(const proto::system_info::SystemInfo&) final;
    void onStarted() final {}
    void onStopped() final;
    void onRouterConnecting() final {}
    void onRouterConnected() final {}
    void onHostConnecting() final {}
    void onHostConnected() final {}
    void onHostDisconnected(base::TcpChannel::ErrorCode) final;
    void onWaitForRouter() final {}
    void onWaitForRouterTimeout() final;
    void onWaitForHost() final {}
    void onWaitForHostTimeout() final;
    void onVersionMismatch() final;
    void onAccessDenied(base::ClientAuthenticator::ErrorCode) final;
    void onRouterError(const client::RouterController::Error&) final;
private:
    void finish(const proto::system_info::HostUpdateReport&, const QString&);
    proto::system_info::HostUpdateRequest request_;
    Callback callback_;
    QTimer timer_;
    bool done_ = false;
    bool sent_ = false;
    std::shared_ptr<client::StatusWindowProxy> status_;
    std::shared_ptr<client::SystemInfoWindowProxy> window_;
    std::unique_ptr<client::ClientProxy> client_;
};
void showHostUpdateDialog(const InventoryTarget&, QWidget* parent);
}
#endif
