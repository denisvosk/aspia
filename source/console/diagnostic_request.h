// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CONSOLE_DIAGNOSTIC_REQUEST_H
#define CONSOLE_DIAGNOSTIC_REQUEST_H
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
// One authenticated request. Settings use a separate category and explicit callback.
class DiagnosticRequest final : public QObject, public client::StatusWindow, public client::SystemInfoWindow {
    Q_OBJECT
public:
    using Callback = std::function<void(const proto::system_info::DiagnosticsReport&, const QString&)>;
    using ApplicationsCallback = std::function<void(const proto::system_info::Applications&, const QString&)>;
    DiagnosticRequest(const client::Config&, ApplicationsCallback, QObject*);
    using PreferencesCallback = std::function<void(const proto::system_info::HostPreferencesReport&, const QString&)>;
    DiagnosticRequest(const client::Config&, const proto::system_info::HostPreferencesRequest&, PreferencesCallback, QObject*);
    DiagnosticRequest(const client::Config&, const proto::system_info::DiagnosticsRequest&, Callback, QObject*);
    ~DiagnosticRequest() final;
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
    void finish(const proto::system_info::DiagnosticsReport&, const QString&);
    proto::system_info::DiagnosticsRequest request_;
    Callback callback_;
    ApplicationsCallback applicationsCallback_;
    proto::system_info::Applications applications_;
    proto::system_info::HostPreferencesRequest preferences_;
    proto::system_info::HostPreferencesReport response_;
    PreferencesCallback preferencesCallback_;
    QTimer timer_;
    bool done_ = false;
    std::shared_ptr<client::StatusWindowProxy> status_;
    std::shared_ptr<client::SystemInfoWindowProxy> window_;
    std::unique_ptr<client::ClientProxy> client_;
};
}
#endif
