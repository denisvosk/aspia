// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/network_resources_request.h"
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"

#include "qt_base/application.h"

namespace console {
NetworkResourcesRequest::NetworkResourcesRequest(const client::Config& config,
    const proto::system_info::NetworkResourcesRequest& request, Callback callback, QObject* parent)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Network resource request timed out")); });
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
NetworkResourcesRequest::~NetworkResourcesRequest() {
    status_->dettach(); window_->dettach(); client_.reset();
}
void NetworkResourcesRequest::begin() { timer_.start(20000); client_->start(); }
void NetworkResourcesRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_ || sent_) return;
    sent_ = true;
    proto::system_info::SystemInfoRequest request;
    request.set_category("network-resources.v1"); *request.mutable_network_resources() = request_;
    timer_.start(45000); control->onSystemInfoRequest(request);
}
void NetworkResourcesRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    if (info.ByteSizeLong() > 512 * 1024 ||
        !info.has_network_resources() || info.footer().category() != "network-resources.v1") {
        finish({}, tr("This Host does not support network resources, or returned an invalid response")); return;
    }
    const auto& report = info.network_resources();
    if (report.files_size() > 128 || report.accounts_size() > 512) {
        finish({}, tr("Invalid network resource response")); return;
    }
    finish(report, QString());
}
void NetworkResourcesRequest::finish(const proto::system_info::NetworkResourcesReport& report, const QString& error) {
    if (done_) return;
    done_ = true; timer_.stop(); status_->dettach(); window_->dettach(); client_.reset();
    auto callback = std::move(callback_);
    // The owner may remove the task in callback. Defer deletion first.
    deleteLater();
    if (callback) callback(report, error);
}
void NetworkResourcesRequest::onStopped() { finish({}, tr("Network resource session ended")); }
void NetworkResourcesRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void NetworkResourcesRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void NetworkResourcesRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void NetworkResourcesRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void NetworkResourcesRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::NetworkResourcesReport report;
    report.set_status(proto::system_info::NetworkResourcesReport::ACCESS_DENIED);
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void NetworkResourcesRequest::onRouterError(const client::RouterController::Error& error) {
    proto::system_info::NetworkResourcesReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::NetworkResourcesReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}
