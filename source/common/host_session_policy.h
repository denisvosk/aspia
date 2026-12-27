// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_HOST_SESSION_POLICY_H
#define COMMON_HOST_SESSION_POLICY_H

#include "base/peer/user.h"
#include "common/diagnostic_policy.h"

namespace common {

// Host users have no database entry ID. Bind administrative work to the exact
// authenticated account and credential record, then recheck its current rights.
inline bool currentHostAdministrativeUserAllowed(const base::User& authenticated,
                                                const base::User& current,
                                                bool router_administrator)
{
    return !authenticated.name.empty() && !authenticated.salt.empty() &&
        !authenticated.verifier.empty() && authenticated.name == current.name &&
        authenticated.group == current.group && authenticated.salt == current.salt &&
        authenticated.verifier == current.verifier &&
        diagnostics::canRead(authenticated.flags, authenticated.sessions, router_administrator) &&
        diagnostics::canRead(current.flags, current.sessions, router_administrator);
}

} // namespace common
#endif
