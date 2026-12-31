// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_HOST_PREFERENCES_SERVICE_H
#define HOST_HOST_PREFERENCES_SERVICE_H
#include "common/host_preferences.h"

namespace host {
// Called only after ClientSession::authorizeAdministrativeAccess completes.
common::host_preferences::Report::Status processPreferences(
    const common::host_preferences::Request& query, common::host_preferences::Report* report);
}
#endif
