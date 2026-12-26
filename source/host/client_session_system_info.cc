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
    : ClientSession(proto::SESSION_TYPE_SYSTEM_INFO, std::move(channel)), diagnostics_(std::move(runner))
{
    LOG(LS_INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
ClientSessionSystemInfo::~ClientSessionSystemInfo()
{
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
        system_info.mutable_footer()->set_category(request.category());
        auto* reply = system_info.mutable_diagnostics();
        reply->set_channel(request.diagnostics().channel());
        // Recheck the current Host account on every request, including revocation. Router roles
        // and an account named Admin do not grant access. One-time users are never accepted here.
        const auto users = SystemSettings().userList();
        const auto user = users->find(base::utf16FromUtf8(userName()));
        if (!common::diagnostics::canRead(user.flags, user.sessions))
            reply->set_status(Report::ACCESS_DENIED);
        else if (!SystemSettings().diagnosticModules())
            reply->set_status(Report::DISABLED);
        else if (request.diagnostics().channel() > 4 || request.ByteSizeLong() > 4096)
            reply->set_status(Report::UNAVAILABLE);
        else if (request.diagnostics().channel() && !(SystemSettings().diagnosticModules() &
                 common::diagnostics::channelModule(request.diagnostics().channel())))
            reply->set_status(Report::DISABLED);
        else if (std::chrono::steady_clock::now() - last_diagnostic_request_ < std::chrono::seconds(1))
            reply->set_status(Report::BUSY);
        else
        {
            last_diagnostic_request_ = std::chrono::steady_clock::now();
            if (diagnostics_.collect(request.diagnostics(), [this, channel = request.diagnostics().channel()](Report report)
            {
                const auto current = SystemSettings().userList()->find(base::utf16FromUtf8(userName()));
                const auto modules = SystemSettings().diagnosticModules();
                if (!common::diagnostics::canRead(current.flags, current.sessions))
                { report.Clear(); report.set_status(Report::ACCESS_DENIED); }
                else if (!modules || (channel && !(modules & common::diagnostics::channelModule(channel))) ||
                         (!channel && report.status() == Report::SUCCESS && report.enabled_modules() != modules))
                { report.Clear(); report.set_status(Report::DISABLED); }
                else if (report.status() == Report::UNKNOWN)
                { report.set_status(Report::UNAVAILABLE); report.set_note("Diagnostic helper failed or timed out"); }
                report.set_channel(channel);
                proto::system_info::SystemInfo response;
                response.mutable_footer()->set_category("diagnostics.v1");
                response.mutable_diagnostics()->Swap(&report);
                sendMessage(proto::HOST_CHANNEL_ID_SESSION, response);
            })) return;
            reply->set_status(Report::BUSY);
        }
    }
    else createSystemInfo(request, &system_info);

    sendMessage(proto::HOST_CHANNEL_ID_SESSION, system_info);
#endif // defined(OS_WIN)
}

//--------------------------------------------------------------------------------------------------
void ClientSessionSystemInfo::onWritten(uint8_t /* channel_id */, size_t /* pending */)
{
    // Nothing
}

} // namespace host
