// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_UPDATE_STAGING_POLICY_H
#define COMMON_UPDATE_STAGING_POLICY_H

#include <string_view>

namespace common {

// Only this exact generated basename is eligible for stale-file cleanup.
inline bool isOwnedUpdateStagingName(std::wstring_view name)
{
    constexpr std::wstring_view prefix = L"aspia-host-";
    constexpr std::wstring_view suffix = L".msi";
    if (name.size() != prefix.size() + 32 + suffix.size() ||
        name.substr(0, prefix.size()) != prefix ||
        name.substr(name.size() - suffix.size()) != suffix)
        return false;
    for (wchar_t c : name.substr(prefix.size(), 32))
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f')))
            return false;
    return true;
}

} // namespace common
#endif
