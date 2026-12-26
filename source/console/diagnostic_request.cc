// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/diagnostic_request.h"
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"
#include "common/diagnostic_policy.h"
#include "qt_base/application.h"

namespace console {
DiagnosticRequest::DiagnosticRequest(const client::Config& config,
    const proto::system_info::DiagnosticsRequest& request, Callback callback, QObject* parent)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Diagnostic request timed out")); });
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
DiagnosticRequest::~DiagnosticRequest() {
    status_->dettach(); window_->dettach(); client_.reset();
}
void DiagnosticRequest::begin() { timer_.start(20000); client_->start(); }
void DiagnosticRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_) return;
    proto::system_info::SystemInfoRequest request;
    request.set_category("diagnostics.v1"); *request.mutable_diagnostics() = request_;
    timer_.start(45000); control->onSystemInfoRequest(request);
}
void DiagnosticRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    if (info.ByteSizeLong() > common::diagnostics::kMaxResponseBytes ||
        !info.has_diagnostics() || info.footer().category() != "diagnostics.v1") {
        finish({}, tr("This Host does not support diagnostics, or returned an invalid response")); return;
    }
    const auto& report = info.diagnostics();
    if (report.events_size() > 100 || report.checks_size() > 100 ||
        (report.status() == proto::system_info::DiagnosticsReport::SUCCESS && report.channel() != request_.channel())) {
        finish({}, tr("Invalid diagnostic response")); return;
    }
    finish(report, QString());
}
void DiagnosticRequest::finish(const proto::system_info::DiagnosticsReport& report, const QString& error) {
    if (done_) return;
    done_ = true; timer_.stop(); status_->dettach(); window_->dettach(); client_.reset();
    auto callback = std::move(callback_);
    // The owner may remove the task in callback. Defer deletion first.
    deleteLater();
    if (callback) callback(report, error);
}
void DiagnosticRequest::onStopped() { finish({}, tr("Diagnostic session ended")); }
void DiagnosticRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void DiagnosticRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void DiagnosticRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void DiagnosticRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void DiagnosticRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::DiagnosticsReport report;
    report.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    report.set_channel(request_.channel());
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void DiagnosticRequest::onRouterError(const client::RouterController::Error& error) {
    proto::system_info::DiagnosticsReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::DiagnosticsReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}
