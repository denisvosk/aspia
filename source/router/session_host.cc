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

#include "router/session_host.h"

#include "base/logging.h"
#include "base/stl_util.h"
#include "base/crypto/generic_hash.h"
#include "base/crypto/random.h"
#include "router/database.h"
#include "router/server.h"

namespace router {

namespace {

const size_t kHostKeySize = 512;

} // namespace

//--------------------------------------------------------------------------------------------------
SessionHost::SessionHost()
    : Session(proto::ROUTER_SESSION_HOST)
{
    LOG(LS_INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
SessionHost::~SessionHost()
{
    LOG(LS_INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool SessionHost::hasHostId(base::HostId host_id) const
{
    return base::contains(host_id_list_, host_id);
}

//--------------------------------------------------------------------------------------------------
void SessionHost::sendConnectionOffer(const proto::ConnectionOffer& offer)
{
    std::unique_ptr<proto::RouterToPeer> message = std::make_unique<proto::RouterToPeer>();
    message->mutable_connection_offer()->CopyFrom(offer);
    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, *message);
}

//--------------------------------------------------------------------------------------------------
std::string SessionHost::issueAdministrativeGrant(base::HostId host_id, const base::User& authenticated)
{
    if (!hasHostId(host_id)) return {};
    auto database = openDatabase();
    if (!database) return {};
    const auto current = database->findUser(authenticated.name);
    const auto token = base::Random::string(32);
    return administrative_grants_.issue(host_id, token, authenticated, current) ? token : std::string();
}

void SessionHost::readAdministrativeAuthorization(const proto::AdministrativeAuthorizationRequest& request)
{
    proto::RouterToPeer response;
    auto* result = response.mutable_administrative_authorization();
    result->set_request_id(request.request_id());
    if (request.request_id() && hasHostId(request.host_id()) && request.token().size() == 32)
    {
        const auto name = administrative_grants_.accountName(request.host_id(), request.token());
        if (!name.empty())
        {
            auto database = openDatabase();
            if (database)
                result->set_allowed(administrative_grants_.authorize(
                    request.host_id(), request.token(), database->findUser(name)));
        }
    }
    if (result->allowed())
        result->set_router_time_utc(std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, response);
}

//--------------------------------------------------------------------------------------------------
void SessionHost::onSessionReady()
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void SessionHost::onSessionMessageReceived(uint8_t /* channel_id */, const base::ByteArray& buffer)
{
    std::unique_ptr<proto::PeerToRouter> message = std::make_unique<proto::PeerToRouter>();
    if (!base::parse(buffer, message.get()))
    {
        LOG(LS_ERROR) << "Could not read message from host";
        return;
    }

    if (message->has_administrative_authorization())
    {
        readAdministrativeAuthorization(message->administrative_authorization());
    }
    else if (message->has_host_id_request())
    {
        readHostIdRequest(message->host_id_request());
    }
    else if (message->has_reset_host_id())
    {
        readResetHostId(message->reset_host_id());
    }
    else if (message->has_session_audit_event())
    {
        readSessionAudit(message->session_audit_event());
    }
    else if (message->has_live_status())
    {
        const auto& report = message->live_status();
        // A Host can report only its own assigned IDs. Bound all untrusted metadata.
        if (hasHostId(report.host_id()) && report.details().ByteSizeLong() <= 4096 &&
            report.details().local_ip_size() <= 32)
            live_status_[report.host_id()] = {report.details(), std::chrono::steady_clock::now()};
    }
    else if (message->has_inventory_snapshot())
    {
        const auto& snapshot = message->inventory_snapshot();
        if (!server().inventoryStore() || !hasHostId(snapshot.host_id()) ||
            !server().inventoryStore()->save(snapshot))
            LOG(LS_ERROR) << "Inventory snapshot rejected or could not be committed";
    }
    else
    {
        LOG(LS_ERROR) << "Unhandled message from host";
    }
}

//--------------------------------------------------------------------------------------------------
void SessionHost::onSessionMessageWritten(uint8_t /* channel_id */, size_t /* pending */)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void SessionHost::readHostIdRequest(const proto::HostIdRequest& host_id_request)
{
    std::unique_ptr<Database> database = openDatabase();
    if (!database)
    {
        LOG(LS_ERROR) << "Failed to connect to database";
        return;
    }

    std::unique_ptr<proto::RouterToPeer> message = std::make_unique<proto::RouterToPeer>();
    proto::HostIdResponse* host_id_response = message->mutable_host_id_response();
    host_id_response->set_session_audit_supported(server().auditStore() != nullptr);
    host_id_response->set_inventory_supported(server().inventoryStore() != nullptr);
    host_id_response->set_live_status_supported(true);
    host_id_response->set_administrative_authorization_supported(true);
    base::ByteArray key_hash;

    if (host_id_request.type() == proto::HostIdRequest::NEW_ID)
    {
        // Generate new key.
        std::string key = base::Random::string(kHostKeySize);

        // Calculate hash for key.
        key_hash = base::GenericHash::hash(base::GenericHash::Type::BLAKE2b512, key);

        if (!database->addHost(key_hash))
        {
            LOG(LS_ERROR) << "Unable to add host";
            return;
        }

        host_id_response->set_key(std::move(key));
    }
    else if (host_id_request.type() == proto::HostIdRequest::EXISTING_ID)
    {
        // Using existing key.
        key_hash = base::GenericHash::hash(
            base::GenericHash::Type::BLAKE2b512, host_id_request.key());
    }
    else
    {
        LOG(LS_ERROR) << "Unknown request type: " << host_id_request.type();
        return;
    }

    base::HostId host_id = base::kInvalidHostId;

    switch (database->hostId(key_hash, &host_id))
    {
        case Database::ErrorCode::SUCCESS:
        {
            if (host_id != base::kInvalidHostId)
            {
                host_id_response->set_error_code(proto::HostIdResponse::SUCCESS);
                host_id_response->set_host_id(host_id);

                if (!base::contains(host_id_list_, host_id))
                {
                    host_id_list_.emplace_back(host_id);

                    // Notify the server that the ID has been assigned.
                    server().onHostSessionWithId(this);
                }
            }
            else
            {
                host_id_response->set_error_code(proto::HostIdResponse::UNKNOWN);
                LOG(LS_ERROR) << "Invalid host id";
            }
        }
        break;

        case Database::ErrorCode::NO_HOST_FOUND:
            host_id_response->set_error_code(proto::HostIdResponse::NO_HOST_FOUND);
            break;

        default:
            host_id_response->set_error_code(proto::HostIdResponse::UNKNOWN);
            break;
    }

    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, *message);
}

//--------------------------------------------------------------------------------------------------
void SessionHost::readResetHostId(const proto::ResetHostId& reset_host_id)
{
    base::HostId host_id = reset_host_id.host_id();
    if (host_id == base::kInvalidHostId)
    {
        LOG(LS_ERROR) << "Invalid host ID";
        return;
    }

    if (host_id_list_.empty())
    {
        LOG(LS_ERROR) << "Empty host ID list";
        return;
    }

    for (auto it = host_id_list_.begin(); it != host_id_list_.end(); ++it)
    {
        if (*it == host_id)
        {
            LOG(LS_INFO) << "Host ID " << host_id << " remove from list";
            if (server().auditStore())
            {
                const int64_t now = static_cast<int64_t>(
                    std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
                server().auditStore()->observeHost(host_id, computerName(), osName(), address(), now, false);
                server().auditStore()->interruptHost(host_id);
            }
            live_status_.erase(host_id);
            host_id_list_.erase(it);
            return;
        }
    }

    LOG(LS_ERROR) << "Host ID " << host_id << " NOT found in list";
}

//--------------------------------------------------------------------------------------------------
void SessionHost::readSessionAudit(const proto::SessionAuditRecord& record)
{
    proto::RouterToPeer response;
    proto::SessionAuditAck* ack = response.mutable_session_audit_ack();
    // Bound reflected fields even for malformed records.
    if (record.event_id().size() == 16)
        ack->set_event_id(record.event_id());
    ack->set_revision(record.revision());
    const int64_t now = static_cast<int64_t>(
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    auto* store = server().auditStore();
    const bool accepted = store && hasHostId(record.host_id()) &&
        store->saveReport(record, now, computerName(), address());
    ack->set_accepted(accepted);
    if (!accepted)
        LOG(LS_ERROR) << "Session audit report rejected or could not be committed";
    sendMessage(proto::ROUTER_CHANNEL_ID_SESSION, response);
}

proto::HostStatus SessionHost::hostStatus(base::HostId host_id) const
{
    proto::HostStatus result;
    const auto it = live_status_.find(host_id);
    if (it != live_status_.end())
    {
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - it->second.received).count();
        if (age >= 0 && age <= 45)
        {
            result = it->second.details;
            result.set_details_age_seconds(static_cast<uint32_t>(age));
        }
    }
    // Use authenticated identity and actual Router session state, not Host-supplied values.
    result.set_computer_name(computerName());
    result.set_status(proto::HostStatus::STATUS_ONLINE);
    return result;
}

} // namespace router
