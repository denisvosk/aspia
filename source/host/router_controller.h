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

#ifndef HOST_ROUTER_CONTROLLER_H
#define HOST_ROUTER_CONTROLLER_H

#include "base/waitable_timer.h"
#include "base/net/tcp_channel.h"
#include "base/peer/host_id.h"
#include "base/peer/relay_peer_manager.h"
#include "proto/host_internal.pb.h"
#include "proto/router_peer.pb.h"
#include "common/session_audit_store.h"
#include "host/inventory_collector.h"

#include <queue>
#include <map>
#include <set>
#include <optional>
#include <functional>

namespace base {
class ClientAuthenticator;
} // namespace base

namespace host {

class RouterController final
    : public base::TcpChannel::Listener,
      public base::RelayPeerManager::Delegate
{
public:
    explicit RouterController(std::shared_ptr<base::TaskRunner> task_runner);
    ~RouterController() final;

    struct RouterInfo
    {
        std::u16string address;
        uint16_t port = 0;
        base::ByteArray public_key;
    };

    class Delegate
    {
    public:
        virtual ~Delegate() = default;

        virtual void onRouterStateChanged(const proto::internal::RouterState& router_state) = 0;
        virtual void onHostIdAssigned(const std::string& username, base::HostId host_id) = 0;
        virtual void onClientConnected(std::unique_ptr<base::TcpChannel> channel) = 0;
        virtual proto::HostStatus hostStatus(base::HostId host_id) const = 0;
    };

    void start(const RouterInfo& router_info, Delegate* delegate);

    void hostIdRequest(const std::string& session_name);
    void resetHostId(base::HostId host_id);
    void recordAudit(proto::SessionAuditRecord record);
    using AuthorizationCallback = std::function<void(bool)>;
    void authorizeAdministrativeAccess(base::HostId host_id, const std::string& token, AuthorizationCallback callback);

    const std::u16string& address() const { return router_info_.address; }
    uint16_t port() const { return router_info_.port; }
    const base::ByteArray& publicKey() const { return router_info_.public_key; }
    const std::string& auditIdentity() const { return audit_identity_; }

protected:
    // base::TcpChannel::Listener implementation.
    void onTcpConnected() final;
    void onTcpDisconnected(base::NetworkChannel::ErrorCode error_code) final;
    void onTcpMessageReceived(uint8_t channel_id, const base::ByteArray& buffer) final;
    void onTcpMessageWritten(uint8_t channel_id, base::ByteArray&& buffer, size_t pending) final;

    // base::RelayPeerManager::Delegate implementation.
    void onNewPeerConnected(std::unique_ptr<base::TcpChannel> channel) final;

private:
    void connectToRouter();
    void delayedConnectToRouter();
    void routerStateChanged(proto::internal::RouterState::State state);
    static const char* routerStateToString(proto::internal::RouterState::State state);
    void flushAudit();
    void checkpointAudit();
    void refreshInventory();
    void sendInventory();
    void sendLiveStatus();
    void failPendingAuthorizations();
    void expireAuthorizations();

    Delegate* delegate_ = nullptr;

    std::shared_ptr<base::TaskRunner> task_runner_;
    std::unique_ptr<base::TcpChannel> channel_;
    std::unique_ptr<base::ClientAuthenticator> authenticator_;
    std::unique_ptr<base::RelayPeerManager> peer_manager_;
    base::WaitableTimer reconnect_timer_;
    RouterInfo router_info_;
    std::string audit_identity_;

    std::queue<std::string> pending_id_requests_;
    std::unique_ptr<common::SessionAuditStore> audit_outbox_;
    base::WaitableTimer audit_timer_;
    bool audit_supported_ = false;
    std::set<base::HostId> audit_host_ids_;
    std::map<std::string, uint64_t> audit_in_flight_;
    struct ActiveAudit
    {
        proto::SessionAuditRecord record;
        std::chrono::steady_clock::time_point checkpoint;
    };
    std::map<std::string, ActiveAudit> active_audits_;
    std::unique_ptr<InventoryCollector> inventory_collector_;
    base::WaitableTimer inventory_timer_;
    bool inventory_supported_ = false;
    bool live_status_supported_ = false;
    bool authorization_supported_ = false;
    uint64_t authorization_request_id_ = 0;
    struct PendingAuthorization {
        AuthorizationCallback callback;
        std::chrono::steady_clock::time_point deadline;
    };
    std::map<uint64_t, PendingAuthorization> pending_authorizations_;
    base::WaitableTimer authorization_timer_;
    base::WaitableTimer live_status_timer_;
    std::optional<proto::InventorySnapshot> cached_inventory_;
    std::chrono::steady_clock::time_point inventory_collected_at_;

    DISALLOW_COPY_AND_ASSIGN(RouterController);
};

} // namespace host

#endif // HOST_ROUTER_CONTROLLER_H
