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

#include "router/session_client.h"

#include "base/logging.h"
#include "base/crypto/random.h"
#include "base/strings/unicode.h"
#include "proto/relay_peer.pb.h"
#include "router/server.h"
#include "common/session_audit_store.h"
#include "common/router_session_policy.h"
#include "router/database.h"
#include "router/session_host.h"
#include "router/session_relay.h"

#include <chrono>

namespace router {

//--------------------------------------------------------------------------------------------------
SessionClient::SessionClient()
    : Session(proto::ROUTER_SESSION_CLIENT)
{
    LOG(LS_INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
SessionClient::~SessionClient()
{
    LOG(LS_INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void SessionClient::onSessionReady()
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void SessionClient::onSessionMessageReceived(uint8_t /* channel_id */, const base::ByteArray& buffer)
{
    if (authorization_revoked_)
        return;
    auto database = openDatabase();
    const auto current = database ? database->findUser(authenticatedUser().name) : base::User();
    if (!database || !common::currentRouterSessionAllowed(
            authenticatedUser(), current, proto::ROUTER_SESSION_CLIENT))
    {
        authorization_revoked_ = true;
        LOG(LS_ERROR) << "Router client permission is no longer valid";
        onTcpDisconnected(base::NetworkChannel::ErrorCode::ACCESS_DENIED);
        return;
    }
    std::unique_ptr<proto::PeerToRouter> message = std::make_unique<proto::PeerToRouter>();
    if (!base::parse(buffer, message.get()))
    {
        LOG(LS_ERROR) << "Could not read message from client";
        return;
    }

    if (message->has_connection_request())
    {
        readConnectionRequest(message->connection_request(), common::currentRouterSessionAllowed(
            authenticatedUser(), current, proto::ROUTER_SESSION_ADMIN));
    }
    else if (message->has_check_host_status())
    {
        readCheckHostStatus(message->check_host_status(), common::currentRouterSessionAllowed(
            authenticatedUser(), current, proto::ROUTER_SESSION_ADMIN));
    }
    else
    {
        LOG(LS_ERROR) << "Unhandled message from client";
    }
}

//--------------------------------------------------------------------------------------------------
void SessionClient::onSessionMessageWritten(uint8_t /* channel_id */, size_t /* pending */)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void SessionClient::readConnectionRequest(const proto::ConnectionRequest& request,
                                         bool administrative_operator)
{
    LOG(LS_INFO) << "New connection request (host_id: " << request.host_id() << ")";

    std::unique_ptr<proto::RouterToPeer> message = std::make_unique<proto::RouterToPeer>();
    proto::ConnectionOffer* offer = message->mutable_connection_offer();

    SessionHost* host = server().hostSessionById(request.host_id());
    if (!host)
    {
        LOG(LS_ERROR) << "Host with id " << request.host_id() << " NOT found!";
        offer->set_error_code(proto::ConnectionOffer::PEER_NOT_FOUND);
    }
    else
    {
        LOG(LS_INFO) << "Host with id " << request.host_id() << " found";

        std::optional<SharedKeyPool::Credentials> credentials = relayKeyPool().takeCredentials();
        if (!credentials.has_value())
        {
            LOG(LS_ERROR) << "Empty key pool";
            offer->set_error_code(proto::ConnectionOffer::KEY_POOL_EMPTY);
        }
        else
        {
            SessionRelay* relay = static_cast<SessionRelay*>(
                server().sessionById(credentials->session_id));
            if (!relay)
            {
                LOG(LS_ERROR) << "No relay with session id " << credentials->session_id;
                offer->set_error_code(proto::ConnectionOffer::KEY_POOL_EMPTY);
            }
            else
            {
                const std::optional<SessionRelay::PeerData>& peer_data = relay->peerData();
                if (!peer_data.has_value())
                {
                    LOG(LS_ERROR) << "No peer data for relay with session id "
                                  << credentials->session_id;
                    offer->set_error_code(proto::ConnectionOffer::KEY_POOL_EMPTY);
                }
                else
                {
                    offer->set_error_code(proto::ConnectionOffer::SUCCESS);

                    proto::HostOfferData* offer_data = offer->mutable_host_data();
                    offer_data->set_host_id(request.host_id());
                    const auto operator_role = administrative_operator
                        ? proto::ROUTER_OPERATOR_ADMIN : proto::ROUTER_OPERATOR_USER;
                    offer_data->set_router_user_name(userName());
                    offer_data->set_router_client_address(address());
                    offer_data->set_router_operator_role(operator_role);
                    offer_data->set_administrative_token(
                        host->issueAdministrativeGrant(request.host_id(), authenticatedUser()));

                    // Only the Router knows the authenticated operator identity. Persist an
                    // opaque grant before sending it to the Host, and never trust a username
                    // supplied by either peer when the actual session is reported later.
                    if (auto* audit_store = server().auditStore())
                    {
                        const std::string grant = base::Random::string(16);
                        const int64_t now = static_cast<int64_t>(
                            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
                        if (audit_store->issueGrant(request.host_id(), grant, userName(), address(), now, operator_role))
                            offer_data->set_audit_grant_token(grant);
                        else
                            LOG(LS_ERROR) << "Unable to persist operator audit grant; identity unavailable";
                    }

                    proto::RelayCredentials* offer_credentials = offer->mutable_relay();

                    offer_credentials->set_host(relay->peerData()->first);
                    offer_credentials->set_port(relay->peerData()->second);
                    offer_credentials->mutable_key()->Swap(&credentials->key);

                    proto::PeerToRelay::Secret secret;
                    secret.set_random_data(base::Random::string(16));
                    secret.set_client_address(address());
                    secret.set_client_user_name(userName());
                    secret.set_host_address(host->address());
                    secret.set_host_id(request.host_id());

                    offer_credentials->set_secret(secret.SerializeAsString());

                    LOG(LS_INFO) << "Sending connection offer to host";
                    offer->set_peer_role(proto::ConnectionOffer::HOST);
                    host->sendConnectionOffer(*offer);
                }
            }
        }
    }

    LOG(LS_INFO) << "Sending connection offer to client";
    offer->clear_host_data(); // Host data is only needed by the host.
    offer->set_peer_role(proto::ConnectionOffer::CLIENT);
    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, *message);
}

//--------------------------------------------------------------------------------------------------
void SessionClient::readCheckHostStatus(const proto::CheckHostStatus& check_host_status,
                                      bool administrative_details)
{
    std::unique_ptr<proto::RouterToPeer> message = std::make_unique<proto::RouterToPeer>();
    proto::HostStatus* host_status = message->mutable_host_status();

    if (const auto* host = server().hostSessionById(check_host_status.host_id()))
    {
        // Keep the original presence-only behavior for ordinary CLIENT accounts.
        // IPs, Windows lock state, version and computer name are administrative data.
        if (administrative_details)
            *host_status = host->hostStatus(check_host_status.host_id());
        else
            host_status->set_status(proto::HostStatus::STATUS_ONLINE);
    }
    else
        host_status->set_status(proto::HostStatus::STATUS_OFFLINE);

    LOG(LS_INFO) << "Sending host status for host ID " << check_host_status.host_id()
                 << ": " << host_status->status();
    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, *message);
}

} // namespace router
