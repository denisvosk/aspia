// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/shadow_copies_request.h"
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"
#include "common/shadow_copies_policy.h"
#include "qt_base/application.h"

namespace console {
ShadowCopiesRequest::ShadowCopiesRequest(const client::Config& config,
    const proto::system_info::ShadowCopiesRequest& request, Callback callback, QObject* parent)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Shadow copy request timed out; refresh before retrying")); });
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
ShadowCopiesRequest::~ShadowCopiesRequest() {
    status_->dettach(); window_->dettach(); client_.reset();
}
void ShadowCopiesRequest::begin() {
    if (!common::shadow_copies::valid(request_, false)) { finish({}, tr("Invalid shadow copy request")); return; }
    timer_.start(20000); client_->start();
}
void ShadowCopiesRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_ || sent_) return;
    sent_ = true;
    proto::system_info::SystemInfoRequest request;
    request.set_category("shadow_copies.v1"); *request.mutable_shadow_copies() = request_;
    timer_.start((common::shadow_copies::timeoutSeconds(request_) + 15) * 1000); control->onSystemInfoRequest(request);
}
void ShadowCopiesRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    if (info.ByteSizeLong() > common::shadow_copies::kMaxResponseBytes ||
        !info.has_shadow_copies() || info.footer().category() != "shadow_copies.v1") {
        finish({}, tr("This Host does not support shadow copy management")); return;
    }
    const auto& report = info.shadow_copies();
    finish(report, QString());
}
void ShadowCopiesRequest::finish(const proto::system_info::ShadowCopiesReport& report, const QString& error) {
    if (done_) return;
    done_ = true; timer_.stop(); status_->dettach(); window_->dettach(); client_.reset();
    auto callback = std::move(callback_);
    // The owner may remove the task in callback. Defer deletion first.
    deleteLater();
    auto result = report;
    if (sent_ && !error.isEmpty() && common::shadow_copies::mutation(request_) &&
        result.status() != proto::system_info::ShadowCopiesReport::ACCESS_DENIED) {
        result.set_mutation_outcome_unknown(true);
    }
    if (callback) callback(result, error);
}
void ShadowCopiesRequest::onStopped() { finish({}, tr("Shadow copy session ended")); }
void ShadowCopiesRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void ShadowCopiesRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void ShadowCopiesRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void ShadowCopiesRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void ShadowCopiesRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::ShadowCopiesReport report;
    report.set_status(proto::system_info::ShadowCopiesReport::ACCESS_DENIED);
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void ShadowCopiesRequest::onRouterError(const client::RouterController::Error& error) {
    proto::system_info::ShadowCopiesReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::ShadowCopiesReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}
