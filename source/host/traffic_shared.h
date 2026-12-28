// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_SHARED_H
#define HOST_TRAFFIC_SHARED_H
#include "host/traffic_split.h"
#include <winsock2.h>
#include <windows.h>
#include <type_traits>

namespace host::traffic {
// The x64 helper and service are built together. Only an immutable local
// prefix table and interlocked aggregates cross this anonymous mapping.
struct Shared {
    Interfaces interfaces{};
    alignas(8) volatile LONG64 bytes[Count]{};
    volatile LONG events=0, incomplete=0, heartbeat=0, ready=0, error=0;
    volatile LONG track_tools{},tool_state{};
    alignas(8) volatile LONG64 tool_bytes[kTools][2]{};
};
static_assert(sizeof(void*)==8 && std::is_trivially_copyable_v<Shared>);
static_assert(offsetof(Shared,bytes)%8==0 && offsetof(Shared,tool_bytes)%8==0 && sizeof(Shared)<=4096);
}
#endif
