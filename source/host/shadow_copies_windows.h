// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_SHADOW_COPIES_WINDOWS_H
#define HOST_SHADOW_COPIES_WINDOWS_H
#include "proto/shadow_copies.pb.h"
namespace host {
// Run only in the isolated, elevated helper. Remote entry points must reject OPEN_LOCAL.
proto::system_info::ShadowCopiesReport collectWindowsShadowCopies(
    const proto::system_info::ShadowCopiesRequest& request);
}
#endif
