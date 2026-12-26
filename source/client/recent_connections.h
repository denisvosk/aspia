// Copyright (C) 2026 Aspia+ contributors. GPL-3.0-or-later.
#ifndef CLIENT_RECENT_CONNECTIONS_H
#define CLIENT_RECENT_CONNECTIONS_H

#include <algorithm>
#include <string>
#include <vector>

namespace client {

// Deliberately contains no password, token or complete connection Config.
struct RecentConnection
{
    std::string scope; // Router endpoint and account, or the direct-connection namespace.
    std::string address;
    std::string username;
    bool one_time_password = false;

    bool operator==(const RecentConnection& other) const
    {
        return scope == other.scope && address == other.address && username == other.username &&
            one_time_password == other.one_time_password;
    }
};

using RecentConnections = std::vector<RecentConnection>;
inline constexpr size_t kRecentConnectionLimit = 50;

inline bool validRecentConnection(const RecentConnection& entry)
{
    const auto valid_text = [](const std::string& s, size_t max) {
        return s.size() <= max && std::none_of(s.begin(), s.end(), [](unsigned char c) {
            return c < 32 || c == 127;
        });
    };
    return !entry.scope.empty() && !entry.address.empty() && valid_text(entry.scope, 2048) &&
        valid_text(entry.address, 1024) && valid_text(entry.username, 1024) &&
        (!entry.one_time_password || entry.username.empty());
}

// The UI supplies UTF-8. Length prefixes prevent ambiguous endpoint/account boundaries.
inline std::string recentRouterScope(const std::string& address, unsigned port,
                                     const std::string& username)
{
    return "router:v1:" + std::to_string(address.size()) + ":" + address + ":" +
        std::to_string(port) + ":" + std::to_string(username.size()) + ":" + username;
}

inline void removeRecentConnection(RecentConnections* entries, const RecentConnection& entry)
{
    entries->erase(std::remove(entries->begin(), entries->end(), entry), entries->end());
}

inline bool rememberRecentConnection(RecentConnections* entries, const RecentConnection& entry)
{
    if (!validRecentConnection(entry))
        return false;
    if (std::find(entries->begin(), entries->end(), entry) != entries->end())
        return true; // Saved connection points, not a chronology of visits.
    if (entries->size() >= kRecentConnectionLimit)
        return false; // Never silently evict a saved connection point.
    entries->insert(entries->begin(), entry);
    return true;
}

} // namespace client
#endif // CLIENT_RECENT_CONNECTIONS_H
