// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_ROUTER_AUTHORIZATION_H
#define COMMON_ROUTER_AUTHORIZATION_H

#include "base/peer/user.h"
#include <chrono>
#include <map>
#include <string>

namespace common {

// Lives inside one authenticated Host-Router session. Tokens never cross to the Client.
// Local identity comparison is an account-revocation check, not an authentication protocol.
class RouterAuthorizationGrants {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr size_t kCapacity = 256;
    static constexpr auto kIdleLifetime = std::chrono::minutes(10);
    static constexpr auto kMaximumLifetime = std::chrono::hours(24);

    static bool isAdministrator(const base::User& user) {
        constexpr uint32_t required = proto::ROUTER_SESSION_CLIENT | proto::ROUTER_SESSION_ADMIN;
        return user.entry_id > 0 && !user.name.empty() && !user.salt.empty() && !user.verifier.empty() &&
            (user.flags & base::User::ENABLED) && (user.sessions & required) == required;
    }
    static bool sameIdentity(const base::User& a, const base::User& b) {
        return a.entry_id == b.entry_id && a.name == b.name && a.group == b.group &&
            a.salt == b.salt && a.verifier == b.verifier;
    }
    bool issue(uint64_t host_id, const std::string& token, const base::User& authenticated,
               const base::User& current, Clock::time_point now = Clock::now()) {
        purge(now);
        if (!host_id || token.size() != 32 || entries_.size() >= kCapacity ||
            !isAdministrator(authenticated) || !isAdministrator(current) ||
            !sameIdentity(authenticated, current)) return false;
        return entries_.emplace(token, Grant{host_id, authenticated, now, now}).second;
    }
    std::u16string accountName(uint64_t host_id, const std::string& token,
                              Clock::time_point now = Clock::now()) {
        purge(now);
        const auto it = entries_.find(token);
        if (it == entries_.end() || it->second.host_id != host_id) return {};
        return it->second.account.name;
    }
    bool authorize(uint64_t host_id, const std::string& token, const base::User& current,
                   Clock::time_point now = Clock::now()) {
        purge(now);
        const auto it = entries_.find(token);
        if (it == entries_.end() || it->second.host_id != host_id) return false;
        if (!isAdministrator(current) || !sameIdentity(it->second.account, current)) {
            entries_.erase(it); // A revoked token cannot become valid again by re-enabling an account.
            return false;
        }
        it->second.used = now;
        return true;
    }
    void revoke(int64_t account_id) {
        for (auto it = entries_.begin(); it != entries_.end();)
            if (it->second.account.entry_id == account_id) it = entries_.erase(it);
            else ++it;
    }
    void clear() { entries_.clear(); }
private:
    struct Grant {
        uint64_t host_id;
        base::User account;
        Clock::time_point created;
        Clock::time_point used;
    };
    void purge(Clock::time_point now) {
        for (auto it = entries_.begin(); it != entries_.end();)
            if (now - it->second.used >= kIdleLifetime ||
                now - it->second.created >= kMaximumLifetime) it = entries_.erase(it);
            else ++it;
    }
    std::map<std::string, Grant> entries_;
};
}
#endif
