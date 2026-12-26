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

#ifndef ROUTER_SESSION_HOST_H
#define ROUTER_SESSION_HOST_H

#include "base/peer/host_id.h"
#include "proto/router_peer.pb.h"
#include "router/session.h"
#include "common/router_authorization.h"
#include <map>
#include <chrono>

namespace router {

class ServerProxy;

class SessionHost final : public Session
{
public:
    SessionHost();
    ~SessionHost() final;

    using HostIdList = std::vector<base::HostId>;

    const HostIdList& hostIdList() const { return host_id_list_; }
    bool hasHostId(base::HostId host_id) const;
    proto::HostStatus hostStatus(base::HostId host_id) const;

    void sendConnectionOffer(const proto::ConnectionOffer& offer);
    std::string issueAdministrativeGrant(base::HostId host_id, const base::User& authenticated);
    void revokeAdministrativeGrants(int64_t account_id) { administrative_grants_.revoke(account_id); }

protected:
    // Session implementation.
    void onSessionReady() final;
    void onSessionMessageReceived(uint8_t channel_id, const base::ByteArray& buffer) final;
    void onSessionMessageWritten(uint8_t channel_id, size_t pending) final;

private:
    void readHostIdRequest(const proto::HostIdRequest& host_id_request);
    void readResetHostId(const proto::ResetHostId& reset_host_id);
    void readSessionAudit(const proto::SessionAuditRecord& record);
    void readAdministrativeAuthorization(const proto::AdministrativeAuthorizationRequest& request);
    common::RouterAuthorizationGrants administrative_grants_;

    HostIdList host_id_list_;
    struct LiveStatus
    {
        proto::HostStatus details;
        std::chrono::steady_clock::time_point received;
    };
    std::map<base::HostId, LiveStatus> live_status_;

    DISALLOW_COPY_AND_ASSIGN(SessionHost);
};

} // namespace router

#endif // ROUTER_SESSION_HOST_H
