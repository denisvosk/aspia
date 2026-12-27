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

#include "host/client_session_system_info.h"
#include "host/monitor_service.h"
#include "base/task_runner.h"

#include "base/logging.h"
#include "base/peer/user_list.h"
#include "base/strings/unicode.h"
#include "host/system_settings.h"
#include "common/diagnostic_policy.h"

#if defined(OS_WIN)
#include "host/system_info.h"
#endif // defined(OS_WIN)

namespace host {

//--------------------------------------------------------------------------------------------------
ClientSessionSystemInfo::ClientSessionSystemInfo(std::unique_ptr<base::TcpChannel> channel, std::shared_ptr<base::TaskRunner> runner)
    : ClientSession(proto::SESSION_TYPE_SYSTEM_INFO, std::move(channel)), diagnostics_(runner), cleanup_(runner), network_resources_(runner), monitor_runner_(std::move(runner))
{
    LOG(LS_INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
ClientSessionSystemInfo::~ClientSessionSystemInfo()
{
    monitor_lifetime_.reset();
    LOG(LS_INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void ClientSessionSystemInfo::onStarted()
{
    LOG(LS_INFO) << "Session started";
}

//--------------------------------------------------------------------------------------------------
void ClientSessionSystemInfo::onReceived(uint8_t /* channel_id */, const base::ByteArray& buffer)
{
#if defined(OS_WIN)
    proto::system_info::SystemInfoRequest request;

    if (!base::parse(buffer, &request))
    {
        LOG(LS_ERROR) << "Unable to parse system info request";
        return;
    }

    proto::system_info::SystemInfo system_info;
    if (request.category() == "diagnostics.v1")
    {
        using Report = proto::system_info::DiagnosticsReport;
        const auto query = request.diagnostics();
        if (query.channel() > 4 || request.ByteSizeLong() > 4096)
        {
            Report report; report.set_status(Report::UNAVAILABLE);
            sendDiagnosticReport(std::move(report), query.channel(), false);
        }
        else if (diagnostic_inflight_ || std::chrono::steady_clock::now() -
                 last_diagnostic_request_ < std::chrono::seconds(1))
        {
            Report report; report.set_status(Report::BUSY);
            // Do not clear the in-flight flag of the existing request.
            proto::system_info::SystemInfo response;
            response.mutable_footer()->set_category("diagnostics.v1");
            report.set_channel(query.channel());
            response.mutable_diagnostics()->Swap(&report);
            sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
        }
        else
        {
            diagnostic_inflight_ = true;
            last_diagnostic_request_ = std::chrono::steady_clock::now();
            authorizeAdministrativeAccess([this, query](bool authorized)
            {
                Report report;
                if (!authorized)
                {
                    report.set_status(Report::ACCESS_DENIED);
                    report.set_note("Current Router administrator authorization required");
                    sendDiagnosticReport(std::move(report), query.channel());
                    return;
                }
                const auto modules = SystemSettings().diagnosticModules();
                if (!modules || (query.channel() &&
                    !(modules & common::diagnostics::channelModule(query.channel()))))
                {
                    report.set_status(Report::DISABLED);
                    sendDiagnosticReport(std::move(report), query.channel());
                    return;
                }
                if (diagnostics_.collect(query, [this, channel = query.channel()](Report report)
                {
                    // Revalidate at delivery, including role revocation while the helper ran.
                    authorizeAdministrativeAccess([this, channel, report = std::move(report)]
                        (bool authorized) mutable
                    {
                        const auto modules = SystemSettings().diagnosticModules();
                        if (!authorized)
                        { report.Clear(); report.set_status(Report::ACCESS_DENIED); }
                        else if (!modules || (channel && !(modules & common::diagnostics::channelModule(channel))) ||
                                 (!channel && report.status() == Report::SUCCESS && report.enabled_modules() != modules))
                        { report.Clear(); report.set_status(Report::DISABLED); }
                        else if (report.status() == Report::UNKNOWN)
                        { report.set_status(Report::UNAVAILABLE); report.set_note("Diagnostic helper failed or timed out"); }
                        sendDiagnosticReport(std::move(report), channel);
                    });
                })) return;
                report.set_status(Report::BUSY);
                sendDiagnosticReport(std::move(report), query.channel());
            });
        }
        return;
    }
    else if (request.category() == "monitoring.v1")
    {
        if (request.ByteSizeLong() <= 4096) onMonitoringRequest(request.monitoring());
        return;
    }
    else if (request.category() == "cleanup.v1")
    {
        if (request.ByteSizeLong() <= 4096) onCleanupRequest(request.cleanup());
        return;
    }
    else if (request.category() == "network-resources.v1")
    {
        if (request.ByteSizeLong() <= 8192) onNetworkResourcesRequest(request.network_resources());
        return;
    }
    else createSystemInfo(request, &system_info);

    sendMessage(proto::HOST_CHANNEL_ID_SESSION, system_info);
#endif // defined(OS_WIN)
}

void ClientSessionSystemInfo::onCleanupRequest(const proto::system_info::CleanupRequest& query)
{
    using Report = proto::system_info::CleanupReport;
    auto send = [this](Report report, bool completed = true) {
        if (completed) cleanup_inflight_ = false;
        proto::system_info::SystemInfo response;
        response.mutable_footer()->set_category("cleanup.v1");
        response.mutable_cleanup()->Swap(&report);
        sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
    };
    if (cleanup_inflight_ || std::chrono::steady_clock::now() - last_cleanup_request_ < std::chrono::seconds(1)) {
        Report report; report.set_status(Report::BUSY); send(std::move(report), false); return;
    }
    cleanup_inflight_ = true;
    last_cleanup_request_ = std::chrono::steady_clock::now();
    authorizeAdministrativeAccess([this, query, send](bool allowed) {
        if (!allowed) { Report report; report.set_status(Report::ACCESS_DENIED); send(std::move(report)); return; }
        if (!query.run()) { send(cleanupReport()); return; }
        if (!SystemSettings().automaticCleanupEnabled()) {
            Report report; report.set_status(Report::DISABLED); send(std::move(report)); return;
        }
        LOG(LS_INFO) << "Administrative fixed-root cleanup requested; Host user=" << userName()
                     << " session=" << id() << " Router user=" << routerOperatorName();
        if (cleanup_.run([this, send](Report report) mutable {
            LOG(LS_INFO) << "Administrative cleanup finished; Host user=" << userName()
                         << " Router user=" << routerOperatorName() << " outcome=" << report.outcome() << " removed_files=" << report.deleted()
                         << " skipped=" << report.skipped() << " error=" << report.windows_error();
            authorizeAdministrativeAccess([send, report = std::move(report)](bool allowed) mutable {
                if (!allowed) { report.Clear(); report.set_status(Report::ACCESS_DENIED); }
                send(std::move(report));
            });
        })) return;
        Report report; report.set_status(Report::BUSY); send(std::move(report));
    });
}

void ClientSessionSystemInfo::onNetworkResourcesRequest(const proto::system_info::NetworkResourcesRequest& query)
{
    using Request = proto::system_info::NetworkResourcesRequest;
    using Report = proto::system_info::NetworkResourcesReport;
    auto send = [this](Report report, bool completed = true) {
        if (completed) network_inflight_ = false;
        proto::system_info::SystemInfo response;
        response.mutable_footer()->set_category("network-resources.v1");
        response.mutable_network_resources()->Swap(&report);
        sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
    };
    if (query.action() != Request::SNAPSHOT && query.action() != Request::CLOSE_FILE) {
        Report report; report.set_status(Report::UNAVAILABLE); send(std::move(report), false); return;
    }
    if (network_inflight_ || std::chrono::steady_clock::now() - last_network_request_ < std::chrono::seconds(1)) {
        Report report; report.set_status(Report::BUSY); send(std::move(report), false); return;
    }
    network_inflight_ = true;
    last_network_request_ = std::chrono::steady_clock::now();
    authorizeAdministrativeAccess([this, query, send](bool allowed) {
        if (!allowed) { Report report; report.set_status(Report::ACCESS_DENIED); send(std::move(report)); return; }
        if (query.action() == Request::CLOSE_FILE)
            LOG(LS_INFO) << "Administrative SMB close requested; Host user=" << userName()
                         << " Router user=" << routerOperatorName() << " session=" << id() << " file_id=" << query.close_file().id();
        if (network_resources_.collect(query, [this, query, send](Report report) mutable {
            if (query.action() == Request::CLOSE_FILE)
                LOG(LS_INFO) << "Administrative SMB close finished; Host user=" << userName()
                             << " Router user=" << routerOperatorName() << " file_id=" << query.close_file().id() << " status=" << report.status();
            authorizeAdministrativeAccess([send, report = std::move(report)](bool allowed) mutable {
                if (!allowed) { report.Clear(); report.set_status(Report::ACCESS_DENIED); }
                send(std::move(report));
            });
        })) return;
        Report report; report.set_status(Report::BUSY); send(std::move(report));
    });
}

void ClientSessionSystemInfo::onMonitoringRequest(const proto::system_info::MonitoringRequest& query)
{
    using Report = proto::system_info::MonitoringReport;
    auto send = [this](Report report) {
        monitoring_inflight_ = false;
        proto::system_info::SystemInfo response;
        response.mutable_footer()->set_category("monitoring.v1");
        response.mutable_monitoring()->Swap(&report);
        sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
    };
    if (monitoring_inflight_ || std::chrono::steady_clock::now() - last_monitor_request_ < std::chrono::seconds(1))
    {
        proto::system_info::SystemInfo response;
        response.mutable_footer()->set_category("monitoring.v1");
        response.mutable_monitoring()->set_status(Report::BUSY);
        sendMessage(proto::HOST_CHANNEL_ID_SESSION, response); return;
    }
    monitoring_inflight_ = true; last_monitor_request_ = std::chrono::steady_clock::now();
    authorizeAdministrativeAccess([this, query, send](bool allowed) {
        if (!allowed) { Report report; report.set_status(Report::ACCESS_DENIED); send(std::move(report)); return; }
        std::weak_ptr<int> lifetime = monitor_lifetime_;
        const auto runner = monitor_runner_;
        if (!MonitorService::instance().request(query, sessionId(), [this, lifetime, runner, send](Report report) mutable {
            runner->postTask([this, lifetime, send, report = std::move(report)]() mutable {
                if (!lifetime.lock()) return;
                authorizeAdministrativeAccess([send, report = std::move(report)](bool allowed) mutable {
                    if (!allowed) { report.Clear(); report.set_status(Report::ACCESS_DENIED); }
                    send(std::move(report));
                });
            });
        })) { Report report; report.set_status(Report::BUSY); send(std::move(report)); }
    });
}

//--------------------------------------------------------------------------------------------------
void ClientSessionSystemInfo::sendDiagnosticReport(proto::system_info::DiagnosticsReport report,
                                                  uint32_t channel, bool completed)
{
    if (completed) diagnostic_inflight_ = false;
    report.set_channel(channel);
    proto::system_info::SystemInfo response;
    response.mutable_footer()->set_category("diagnostics.v1");
    response.mutable_diagnostics()->Swap(&report);
    sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
}

//--------------------------------------------------------------------------------------------------
void ClientSessionSystemInfo::onWritten(uint8_t /* channel_id */, size_t /* pending */)
{
    // Nothing
}

} // namespace host
