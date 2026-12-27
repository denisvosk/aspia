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

#include "host/client_session.h"
#include "host/monitor_service.h"

#include "base/logging.h"
#include "base/net/tcp_channel_proxy.h"
#include "base/crypto/random.h"
#include "base/strings/unicode.h"
#include "host/client_session_desktop.h"
#include "host/client_session_file_transfer.h"
#include "host/client_session_system_info.h"
#include "host/client_session_text_chat.h"
#include "host/system_settings.h"
#include "common/diagnostic_policy.h"
#include "common/host_session_policy.h"
#include "base/peer/user_list.h"

namespace host {

//--------------------------------------------------------------------------------------------------
ClientSession::ClientSession(
    proto::SessionType session_type, std::unique_ptr<base::TcpChannel> channel)
    : session_type_(session_type),
      channel_(std::move(channel))
{
    DCHECK(channel_);

    // All sessions are executed in one thread. We can safely use a global counter to get session IDs.
    // Session IDs must start with 1.
    static uint32_t id_counter = 0;
    id_ = ++id_counter;

    LOG(LS_INFO) << "Ctor (id=" << id_ << ")";
}

//--------------------------------------------------------------------------------------------------
ClientSession::~ClientSession()
{
    authorization_lifetime_.reset();
    finishAudit(proto::SessionAuditRecord::INTERRUPTED);
    LOG(LS_INFO) << "Dtor (id=" << id_ << ")";
}

//--------------------------------------------------------------------------------------------------
// static
std::unique_ptr<ClientSession> ClientSession::create(proto::SessionType session_type,
                                                     std::unique_ptr<base::TcpChannel> channel,
                                                     std::shared_ptr<base::TaskRunner> task_runner)
{
    if (!channel)
    {
        LOG(LS_ERROR) << "Invalid network channel";
        return nullptr;
    }

    switch (session_type)
    {
        case proto::SESSION_TYPE_DESKTOP_MANAGE:
        case proto::SESSION_TYPE_DESKTOP_VIEW:
            return std::unique_ptr<ClientSessionDesktop>(
                new ClientSessionDesktop(session_type, std::move(channel), std::move(task_runner)));

        case proto::SESSION_TYPE_FILE_TRANSFER:
            return std::unique_ptr<ClientSessionFileTransfer>(
                new ClientSessionFileTransfer(std::move(channel), std::move(task_runner)));

        case proto::SESSION_TYPE_SYSTEM_INFO:
            return std::unique_ptr<ClientSessionSystemInfo>(
                new ClientSessionSystemInfo(std::move(channel), std::move(task_runner)));

        case proto::SESSION_TYPE_TEXT_CHAT:
            return std::unique_ptr<ClientSessionTextChat>(
                new ClientSessionTextChat(std::move(channel)));

        default:
            LOG(LS_ERROR) << "Unknown session type: " << session_type;
            return nullptr;
    }
}

//--------------------------------------------------------------------------------------------------
void ClientSession::start(Delegate* delegate)
{
    LOG(LS_INFO) << "Starting client session";
    state_ = State::STARTED;

    delegate_ = delegate;
    DCHECK(delegate_);

    { // Local monitoring includes accepted direct sessions with an unknown Router role.
        audit_started_ = std::chrono::steady_clock::now();
        audit_record_.set_event_id(base::Random::string(16));
        audit_record_.set_host_id(audit_host_id_);
        audit_record_.set_audit_grant_token(channel_->auditGrantToken());
        // Local history may use this authenticated Host-only Router snapshot. When sent to
        // Router, the store independently verifies it through the grant and ignores these claims.
        audit_record_.set_router_user_name(channel_->routerOperatorName());
        audit_record_.set_router_client_address(channel_->routerOperatorAddress());
        audit_record_.set_router_operator_role(
            static_cast<proto::RouterOperatorRole>(channel_->routerOperatorRole()));
        audit_record_.set_router_identity_verified(!channel_->routerOperatorName().empty());
        audit_record_.set_user_name(username_);
        audit_record_.set_client_computer(computer_name_);
        audit_record_.set_peer_address(base::utf8FromUtf16(channel_->peerAddress()));
        audit_record_.set_session_type(static_cast<uint32_t>(session_type_));
        audit_record_.set_started_at(static_cast<int64_t>(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())));
        audit_record_.set_state(proto::SessionAuditRecord::ACTIVE);
        audit_active_ = true;
        MonitorService::instance().recordRemote(audit_record_, sessionId());
        if (audit_callback_ && audit_host_id_ != base::kInvalidHostId) audit_callback_(audit_record_);
    }

    channel_->setListener(this);
    channel_->setKeepAlive(true);
    channel_->resume();

    onStarted();
}

//--------------------------------------------------------------------------------------------------
void ClientSession::stop()
{
    LOG(LS_INFO) << "Stop client session";

    state_ = State::FINISHED;
    finishAudit(proto::SessionAuditRecord::FINISHED);
    delegate_->onClientSessionFinished();
}

//--------------------------------------------------------------------------------------------------
void ClientSession::finishAudit(proto::SessionAuditRecord::State state)
{
    if (!audit_active_)
        return;
    audit_active_ = false;
    audit_record_.set_state(state);
    audit_record_.set_duration_seconds(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - audit_started_).count()));
    if (state == proto::SessionAuditRecord::FINISHED)
        audit_record_.set_ended_at(static_cast<int64_t>(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())));
    MonitorService::instance().recordRemote(audit_record_, sessionId());
    if (audit_callback_ && audit_host_id_ != base::kInvalidHostId) audit_callback_(audit_record_);
}

//--------------------------------------------------------------------------------------------------
void ClientSession::authorizeAdministrativeAccess(AuthorizationCallback callback)
{
    if (!callback) return;
    const auto user = SystemSettings().userList()->find(base::utf16FromUtf8(userName()));
    if (state_ != State::STARTED || !administrative_authorizer_ ||
        !common::currentHostAdministrativeUserAllowed(authenticated_user_, user, true))
    { callback(false); return; }
    const std::weak_ptr<int> lifetime = authorization_lifetime_;
    administrative_authorizer_([this, lifetime, callback = std::move(callback)](bool allowed)
    {
        if (!lifetime.lock()) return;
        const auto current = SystemSettings().userList()->find(base::utf16FromUtf8(userName()));
        callback(state_ == State::STARTED &&
            common::currentHostAdministrativeUserAllowed(authenticated_user_, current, allowed));
    });
}

//--------------------------------------------------------------------------------------------------
void ClientSession::setClientVersion(const base::Version& version)
{
    version_ = version;
}

//--------------------------------------------------------------------------------------------------
void ClientSession::setUserName(std::string_view username)
{
    username_ = username;
}

//--------------------------------------------------------------------------------------------------
void ClientSession::setComputerName(std::string_view computer_name)
{
    computer_name_ = computer_name;
}

//--------------------------------------------------------------------------------------------------
const std::string& ClientSession::computerName() const
{
    return computer_name_;
}

//--------------------------------------------------------------------------------------------------
void ClientSession::setDisplayName(std::string_view display_name)
{
    display_name_ = display_name;
}

//--------------------------------------------------------------------------------------------------
const std::string& ClientSession::displayName() const
{
    return display_name_;
}

//--------------------------------------------------------------------------------------------------
void ClientSession::setSessionId(base::SessionId session_id)
{
    session_id_ = session_id;
}

//--------------------------------------------------------------------------------------------------
std::shared_ptr<base::TcpChannelProxy> ClientSession::channelProxy()
{
    return channel_->channelProxy();
}

//--------------------------------------------------------------------------------------------------
void ClientSession::sendMessage(uint8_t channel_id, base::ByteArray&& buffer)
{
    channel_->send(channel_id, std::move(buffer));
}

//--------------------------------------------------------------------------------------------------
void ClientSession::sendMessage(uint8_t channel_id, const google::protobuf::MessageLite& message)
{
    channel_->send(channel_id, serializer_.serialize(message));
}

//--------------------------------------------------------------------------------------------------
void ClientSession::onTcpConnected()
{
    NOTREACHED();
}

//--------------------------------------------------------------------------------------------------
void ClientSession::onTcpDisconnected(base::NetworkChannel::ErrorCode error_code)
{
    LOG(LS_ERROR) << "Client disconnected with error: "
                  << base::NetworkChannel::errorToString(error_code);

    state_ = State::FINISHED;
    finishAudit(proto::SessionAuditRecord::FINISHED);
    delegate_->onClientSessionFinished();
}

//--------------------------------------------------------------------------------------------------
void ClientSession::onTcpMessageReceived(uint8_t channel_id, const base::ByteArray& buffer)
{
    if (channel_id == proto::HOST_CHANNEL_ID_SESSION)
    {
        onReceived(channel_id, buffer);
    }
    else if (channel_id == proto::HOST_CHANNEL_ID_SERVICE)
    {
        // TODO
    }
    else
    {
        LOG(LS_ERROR) << "Unhandled incoming message from channel: " << channel_id;
    }
}

//--------------------------------------------------------------------------------------------------
void ClientSession::onTcpMessageWritten(uint8_t channel_id, base::ByteArray&& buffer, size_t pending)
{
    serializer_.addBuffer(std::move(buffer));

    if (channel_id == proto::HOST_CHANNEL_ID_SESSION)
    {
        onWritten(channel_id, pending);
    }
    else if (channel_id == proto::HOST_CHANNEL_ID_SERVICE)
    {
        // TODO
    }
    else
    {
        LOG(LS_ERROR) << "Unhandled outgoing message from channel: " << channel_id;
    }
}

//--------------------------------------------------------------------------------------------------
size_t ClientSession::pendingMessages() const
{
    return channel_->pendingMessages();
}

} // namespace host
