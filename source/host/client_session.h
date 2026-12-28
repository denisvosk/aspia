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

#ifndef HOST_CLIENT_SESSION_H
#define HOST_CLIENT_SESSION_H

#include "base/session_id.h"
#include "base/version.h"
#include "base/memory/serializer.h"
#include "base/net/tcp_channel.h"
#include "base/peer/user.h"
#include "proto/common.pb.h"
#include "proto/desktop_extensions.pb.h"
#include "proto/desktop.pb.h"
#include "proto/text_chat.pb.h"
#include "proto/session_audit.pb.h"

#include <functional>

namespace base {
class TcpChannelProxy;
class TaskRunner;
} // namespace base

namespace host {

class DesktopSessionProxy;

class ClientSession : public base::TcpChannel::Listener
{
public:
    virtual ~ClientSession() override;

    class Delegate
    {
    public:
        virtual ~Delegate() = default;

        virtual void onClientSessionConfigured() = 0;
        virtual void onClientSessionFinished() = 0;
        virtual void onClientSessionVideoRecording(
            const std::string& computer_name, const std::string& user_name, bool started) = 0;
        virtual void onClientSessionTextChat(uint32_t id, const proto::TextChat& text_chat) = 0;
        virtual void onClientSessionFileClipboard(const proto::ClipboardEvent& event) = 0;
    };

    enum class State
    {
        CREATED, // Session is created but not yet started.
        STARTED, // Session is started.
        FINISHED // Session is stopped.
    };

    static std::unique_ptr<ClientSession> create(proto::SessionType session_type,
                                                 std::unique_ptr<base::TcpChannel> channel,
                                                 std::shared_ptr<base::TaskRunner> task_runner);

    void start(Delegate* delegate);
    void stop();

    State state() const { return state_; }
    uint32_t id() const { return id_; }

    void setClientVersion(const base::Version& version);
    const base::Version& clientVersion() const { return version_; }

    void setUserName(std::string_view username);
    bool canManageSupport(const base::User& current) const {
        return (authenticated_user_.sessions & proto::SESSION_TYPE_DESKTOP_MANAGE) &&
               (current.sessions & proto::SESSION_TYPE_DESKTOP_MANAGE);
    }
    const std::string& userName() const { return username_; }
    void setAuthenticatedUser(base::User user) { authenticated_user_ = std::move(user); }

    void setComputerName(std::string_view computer_name);
    const std::string& computerName() const;

    void setDisplayName(std::string_view display_name);
    const std::string& displayName() const;

    proto::SessionType sessionType() const { return session_type_; }
    void setAllowedSessionTypes(uint32_t types) { allowed_session_types_ = types; }
    uint32_t allowedSessionTypes() const { return allowed_session_types_; }

    void setSessionId(base::SessionId session_id);
    base::SessionId sessionId() const { return session_id_; }

    base::HostId hostId() const { return channel_->hostId(); }
    void setAuditHostId(base::HostId host_id) { audit_host_id_ = host_id; }
    using AuthorizationCallback = std::function<void(bool)>;
    using AdministrativeAuthorizer = std::function<void(AuthorizationCallback)>;
    void setAdministrativeAuthorizer(AdministrativeAuthorizer authorizer)
    { administrative_authorizer_ = std::move(authorizer); }
    // Requests current Router permission; callback is suppressed after session destruction.
    void authorizeAdministrativeAccess(AuthorizationCallback callback);

    void setAuditCallback(std::function<void(proto::SessionAuditRecord)> callback)
    { audit_callback_ = std::move(callback); }

protected:
    ClientSession(proto::SessionType session_type, std::unique_ptr<base::TcpChannel> channel);

    // Called when the session is ready to send and receive data. When this method is called, the
    // session should start initializing (for example, making a configuration request).
    virtual void onStarted() = 0;
    virtual void onReceived(uint8_t channel_id, const base::ByteArray& buffer) = 0;
    virtual void onWritten(uint8_t channel_id, size_t pending) = 0;

    // Server-authenticated Router identity for local administrative action audit.
    const std::string& routerOperatorName() const { return channel_->routerOperatorName(); }
    std::shared_ptr<base::TcpChannelProxy> channelProxy();
    void sendMessage(uint8_t channel_id, base::ByteArray&& buffer);
    void sendMessage(uint8_t channel_id, const google::protobuf::MessageLite& message);

    // base::TcpChannel::Listener implementation.
    void onTcpConnected() final;
    void onTcpDisconnected(base::NetworkChannel::ErrorCode error_code) final;
    void onTcpMessageReceived(uint8_t channel_id, const base::ByteArray& buffer) final;
    void onTcpMessageWritten(uint8_t channel_id, base::ByteArray&& buffer, size_t pending) final;

    size_t pendingMessages() const;

    Delegate* delegate_ = nullptr;

private:
    void finishAudit(proto::SessionAuditRecord::State state);
    AdministrativeAuthorizer administrative_authorizer_;
    base::User authenticated_user_;
    std::shared_ptr<int> authorization_lifetime_ = std::make_shared<int>(0);
    base::HostId audit_host_id_ = base::kInvalidHostId;
    std::function<void(proto::SessionAuditRecord)> audit_callback_;
    proto::SessionAuditRecord audit_record_;
    std::chrono::steady_clock::time_point audit_started_;
    bool audit_active_ = false;
    base::SessionId session_id_ = base::kInvalidSessionId;
    State state_ = State::CREATED;
    uint32_t id_;
    uint32_t allowed_session_types_ = 0;
    proto::SessionType session_type_;
    base::Version version_;
    std::string username_;
    std::string computer_name_;
    std::string display_name_;

    std::unique_ptr<base::TcpChannel> channel_;
    base::Serializer serializer_;
};

} // namespace host

#endif // HOST_CLIENT_SESSION_H
