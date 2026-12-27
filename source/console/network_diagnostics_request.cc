// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_diagnostics_request.h"
#include "console/network_diagnostics_model.h"
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"

#include "qt_base/application.h"

namespace console {
NetworkDiagnosticsRequest::NetworkDiagnosticsRequest(const client::Config& config,
    const proto::system_info::NetworkDiagnosticsRequest& request, Callback callback, QObject* parent)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Network diagnostic request timed out")); });
    status_ = std::make_shared<client::StatusWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    window_ = std::make_shared<client::SystemInfoWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    auto worker = std::make_unique<client::ClientSystemInfo>(qt_base::Application::ioTaskRunner());
    client::Config read_config = config;
    read_config.session_type = proto::SESSION_TYPE_SYSTEM_INFO;
    auto state = std::make_shared<client::SessionState>(read_config);
    state->setAutoReconnect(false);
    worker->setSessionState(state); worker->setStatusWindow(status_); worker->setSystemInfoWindow(window_);
    client_ = std::make_unique<client::ClientProxy>(qt_base::Application::ioTaskRunner(), std::move(worker));
}
NetworkDiagnosticsRequest::~NetworkDiagnosticsRequest() {
    status_->dettach(); window_->dettach(); client_.reset();
}
void NetworkDiagnosticsRequest::cancel() {
    if(done_) return;
    done_=true;timer_.stop();callback_={};status_->dettach();window_->dettach();client_.reset();deleteLater();
}
void NetworkDiagnosticsRequest::begin() { timer_.start(20000); client_->start(); }
void NetworkDiagnosticsRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_ || sent_) return;
    sent_ = true;
    proto::system_info::SystemInfoRequest request;
    request.set_category("network-diagnostics.v1"); *request.mutable_network_diagnostics() = request_;
    timer_.start(85000); control->onSystemInfoRequest(request);
}
void NetworkDiagnosticsRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    // An explicit permission denial revokes cached observations even if the
    // peer also included malformed or excessive diagnostic fields.
    if(info.has_network_diagnostics()&&info.footer().category()=="network-diagnostics.v1"&&
       info.network_diagnostics().status()==proto::system_info::NetworkDiagnosticsReport::ACCESS_DENIED){
        proto::system_info::NetworkDiagnosticsReport denied;denied.set_status(denied.ACCESS_DENIED);finish(denied,QString());return;
    }
    if (info.ByteSizeLong() > 256 * 1024 ||
        !info.has_network_diagnostics() || info.footer().category() != "network-diagnostics.v1") {
        finish({}, tr("This Host does not support network diagnostics, or returned an invalid response")); return;
    }
    const auto& report = info.network_diagnostics();
    if (!networkDiagnosticReportValid(report)) {
        finish({}, tr("Invalid network diagnostic response")); return;
    }
    finish(report, QString());
}
void NetworkDiagnosticsRequest::finish(const proto::system_info::NetworkDiagnosticsReport& report, const QString& error) {
    if (done_) return;
    done_ = true; timer_.stop(); status_->dettach(); window_->dettach(); client_.reset();
    auto callback = std::move(callback_);
    // The owner may remove the task in callback. Defer deletion first.
    deleteLater();
    if (callback) callback(report, error);
}
void NetworkDiagnosticsRequest::onStopped() { finish({}, tr("Network diagnostic session ended")); }
void NetworkDiagnosticsRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void NetworkDiagnosticsRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void NetworkDiagnosticsRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void NetworkDiagnosticsRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void NetworkDiagnosticsRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::NetworkDiagnosticsReport report;
    report.set_status(proto::system_info::NetworkDiagnosticsReport::ACCESS_DENIED);
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void NetworkDiagnosticsRequest::onRouterError(const client::RouterController::Error& error) {
    proto::system_info::NetworkDiagnosticsReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::NetworkDiagnosticsReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}
