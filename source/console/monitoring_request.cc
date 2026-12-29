// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "console/monitoring_request.h"
#include "common/monitor_clock.h"
#include "common/program_name.h"
#include "console/live_network.h"
#include <QDateTime>
#include <algorithm>
#include "client/client_system_info.h"
#include "client/client_proxy.h"
#include "client/client_session_state.h"
#include "client/status_window_proxy.h"
#include "client/system_info_window_proxy.h"
#include "client/system_info_control_proxy.h"
#include "console/monitoring_model.h"
#include "qt_base/application.h"

namespace console {
MonitoringRequest::MonitoringRequest(const client::Config& config,
    const proto::system_info::MonitoringRequest& request, Callback callback, QObject* parent,
    const std::shared_ptr<base::TransferTotals>& totals)
    : QObject(parent), request_(request), callback_(std::move(callback)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this]() { finish({}, tr("Monitoring request timed out")); });
    status_ = std::make_shared<client::StatusWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    window_ = std::make_shared<client::SystemInfoWindowProxy>(qt_base::Application::uiTaskRunner(), this);
    auto worker = std::make_unique<client::ClientSystemInfo>(qt_base::Application::ioTaskRunner());
    worker->setTransferTotals(totals);
    client::Config read_config = config;
    read_config.session_type = proto::SESSION_TYPE_SYSTEM_INFO;
    auto state = std::make_shared<client::SessionState>(read_config);
    state->setAutoReconnect(false);
    worker->setSessionState(state); worker->setStatusWindow(status_); worker->setSystemInfoWindow(window_);
    client_ = std::make_unique<client::ClientProxy>(qt_base::Application::ioTaskRunner(), std::move(worker));
}
MonitoringRequest::~MonitoringRequest() {
    close();
}
void MonitoringRequest::begin() { timer_.start(20000); client_->start(); }
void MonitoringRequest::start(std::shared_ptr<client::SystemInfoControlProxy> control) {
    if (done_) return;
    control_ = std::move(control);
    readNext(request_);
}
void MonitoringRequest::readNext(const proto::system_info::MonitoringRequest& query) {
    if(done_ || waiting_ || !control_)return;
    request_=query; waiting_=true;
    proto::system_info::SystemInfoRequest request;
    request.set_category("monitoring.v1"); *request.mutable_monitoring()=query;
    if (query.history()) {
        const auto window=QDateTime::currentSecsSinceEpoch()-query.from_utc();
        request.mutable_monitoring()->set_lookback_seconds(static_cast<uint32_t>(
            std::clamp<qint64>(window,1,common::monitor_clock::kRetention)));
    }
    timer_.start(20000);control_->onSystemInfoRequest(request);
}
void MonitoringRequest::setSystemInfo(const proto::system_info::SystemInfo& info) {
    if(done_ || !waiting_)return;
    if(info.ByteSizeLong()>272*1024 || !info.has_monitoring() || info.footer().category()!="monitoring.v1") {
        finish({},tr("This Host does not support monitoring, or returned an invalid response"));return;
    }
    const auto& report=info.monitoring();
    if((report.has_storage() && !request_.meter_log()) ||
       report.meter_samples_size()>360 || report.meter_host_version().size()>64 ||
       (!request_.meter_log() && report.meter_samples_size()) ||
       report.current().meter().tool_traffic_size()>6 ||
       report.records_size()>256 || report.journal_id().size()>128 || report.current().sessions_size()>64 ||
       report.current().network_size()>64 || report.current().active_remote_size()>128 ||
       report.current().duration_ms()>120000 || report.current().time_utc()<0 ||
       report.current().time_utc()>common::monitor_clock::kMaxUtc ||
       (report.current().router_time_utc() && !common::monitor_clock::valid(report.current().router_time_utc())) ||
       (report.current().host_time_utc() && !common::monitor_clock::valid(report.current().host_time_utc()))) {
        finish({},tr("Invalid monitoring response"));return;
    }
    if((report.has_live_network() && (!request_.want_live_network() || !live::valid(report))) ||
       (report.has_program_usage() && !live::validUsage(report.program_usage(),request_.program_days(),request_.program_recent()))){
        finish({},tr("Invalid monitoring response"));return;
    }
    if(report.has_catalog()){
        const auto& catalog=report.catalog();
        if((!request_.want_catalog() && !request_.has_watch()) || request_.meter_log() ||
           catalog.images_size()>384 || catalog.ByteSizeLong()>64*1024 ||
           (catalog.images_size() && (!request_.want_catalog() || !catalog.enabled()))){
            finish({},tr("Invalid monitoring response"));return;
        }
        for(const auto& row:catalog.images()){
            if(!row.pid() || !row.creation() || row.tool()>6 || row.kind()>3 ||
               row.path().empty() || row.path().size()>1536 || row.version().size()>48 || row.original_exe().size()>768 ||
               (!row.original_exe().empty() && !common::program_name::valid(QString::fromStdString(row.original_exe()))) ||
               (!row.sha256().empty() && row.sha256().size()!=32)){
                finish({},tr("Invalid monitoring response"));return;
            }
        }
    }
    auto valid_tracks=[this](const proto::system_info::MonitoringSnapshot& s){
        if(s.tracks_size()>32 || (s.tracks_size() && !request_.want_tracks()))return false;
        for(const auto& t:s.tracks()){
            if(!t.active_5s() || t.active_5s()>4095 || t.tool()>6 ||
               (t.sha256().empty() ? !t.tool() : t.sha256().size()!=32))return false;
        }
        return true;
    };
    if(!valid_tracks(report.current())){finish({},tr("Invalid monitoring response"));return;}
    for(const auto& remote:report.current().active_remote())if(remote.connection_id().size()>256) {
        finish({},tr("Invalid monitoring response"));return;
    }
    for(const auto& sample:report.meter_samples()){
        if(!common::monitor_clock::valid(sample.time_utc()) || sample.duration_ms()>7500 ||
           !sample.has_meter() || sample.meter().tool_traffic_size()>6 ||
           sample.sessions_size() || sample.network_size() || sample.active_remote_size()){
            finish({},tr("Invalid monitoring response"));return;
        }
    }
    quint64 previous=0;
    for(const auto& record:report.records()) {
        if(!valid_tracks(record.sample()) || !record.seq() || record.seq()<=previous || record.ByteSizeLong()>48*1024 ||
           !common::monitor_clock::valid(record.time_utc()) ||
           (record.sample().router_time_utc() && !common::monitor_clock::valid(record.sample().router_time_utc())) ||
           (record.host_time_utc() && !common::monitor_clock::valid(record.host_time_utc())) ||
           (record.event().kind()==proto::system_info::MonitoringEvent::CLOCK_CHANGE &&
            (!common::monitor_clock::valid(record.event().previous_clock_utc()) ||
             !common::monitor_clock::valid(record.event().observed_clock_utc()) ||
             record.event().clock_step_seconds() < -common::monitor_clock::kMaxUtc ||
             record.event().clock_step_seconds() > common::monitor_clock::kMaxUtc)) ||
           record.sample().meter().tool_traffic_size()>6 || record.sample().sessions_size()>64 || record.sample().network_size()>64 ||
           record.sample().duration_ms()>120000 || record.event().connection_id().size()>256) {
            finish({},tr("Invalid monitoring history"));return;
        }
        previous=record.seq();
    }
    if(previous>report.next_seq()) {finish({},tr("Invalid monitoring cursor"));return;}
    finish(report,QString());
}
void MonitoringRequest::close() {
    done_=true;timer_.stop();control_.reset();status_->dettach();window_->dettach();client_.reset();
}
void MonitoringRequest::finish(const proto::system_info::MonitoringReport& report,const QString& error) {
    if(done_)return;
    waiting_=false;timer_.stop();
    if(!error.isEmpty())close();
    const auto callback=callback_;
    if(callback)callback(report,error);
}
void MonitoringRequest::onStopped() { finish({}, tr("Monitoring session ended")); }
void MonitoringRequest::onHostDisconnected(base::TcpChannel::ErrorCode code) {
    finish({}, tr("Host disconnected (code %1)").arg(static_cast<int>(code)));
}
void MonitoringRequest::onWaitForRouterTimeout() { finish({}, tr("Router connection timed out")); }
void MonitoringRequest::onWaitForHostTimeout() { finish({}, tr("Host is unavailable")); }
void MonitoringRequest::onVersionMismatch() { finish({}, tr("Incompatible Host version")); }
void MonitoringRequest::onAccessDenied(base::ClientAuthenticator::ErrorCode code) {
    proto::system_info::MonitoringReport report;
    report.set_status(proto::system_info::MonitoringReport::ACCESS_DENIED);
    finish(report, tr("Authentication or session permission denied (code %1)").arg(static_cast<int>(code)));
}
void MonitoringRequest::onRouterError(const client::RouterController::Error& error) {
    if(error.type==client::RouterController::ErrorType::ROUTER &&
       error.code.router==client::RouterController::ErrorCode::PEER_NOT_FOUND){
        finish({},tr("Host is unavailable"));return;
    }
    proto::system_info::MonitoringReport report;
    if (error.type == client::RouterController::ErrorType::AUTHENTICATION ||
        (error.type == client::RouterController::ErrorType::ROUTER &&
         error.code.router == client::RouterController::ErrorCode::ACCESS_DENIED))
        report.set_status(proto::system_info::MonitoringReport::ACCESS_DENIED);
    finish(report, tr("Router connection failed"));
}
}
