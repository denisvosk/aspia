// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_ROUTER_SESSION_POLICY_H
#define COMMON_ROUTER_SESSION_POLICY_H

#include "common/router_authorization.h"

namespace common {

// Revalidate the authenticated identity against the current database record.
// Router management historically permits ADMIN without CLIENT. Host actions
// continue to use RouterAuthorizationGrants, which requires both roles.
inline bool currentRouterSessionAllowed(const base::User& authenticated,
                                       const base::User& current,
                                       uint32_t required_role)
{
    if (required_role != proto::ROUTER_SESSION_ADMIN &&
        required_role != proto::ROUTER_SESSION_CLIENT)
        return false;
    return authenticated.entry_id > 0 && !authenticated.name.empty() &&
        !authenticated.salt.empty() && !authenticated.verifier.empty() &&
        (authenticated.flags & base::User::ENABLED) &&
        (current.flags & base::User::ENABLED) &&
        (authenticated.sessions & required_role) == required_role &&
        (current.sessions & required_role) == required_role &&
        RouterAuthorizationGrants::sameIdentity(authenticated, current);
}

} // namespace common
#endif
