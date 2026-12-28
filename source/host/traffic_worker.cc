// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
// Isolated x64 test worker. Only byte totals and health counters leave this process.
#include "host/traffic_owners_win.h"
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <system_error>
#include <windivert.h>

namespace {
using namespace host::traffic;

constexpr UINT kBatch = 64;
constexpr UINT kCapacity = 256 * 1024;
static_assert(kBatch <= WINDIVERT_BATCH_MAX && kCapacity >= WINDIVERT_MTU_MAX);

void heartbeat(Shared& shared)
{
    InterlockedExchange(&shared.heartbeat, static_cast<LONG>(GetTickCount()));
}

void account(Shared& shared, TrafficOwners& owners, const Interfaces& interfaces, const std::uint8_t* packet,
             UINT remaining, const WINDIVERT_ADDRESS* addresses, UINT count)
{
    Classified totals;
    for (UINT i = 0; i < count; ++i) {
        PWINDIVERT_IPHDR ipv4 = nullptr;
        PWINDIVERT_IPV6HDR ipv6 = nullptr;
        PWINDIVERT_TCPHDR tcp = nullptr;
        PWINDIVERT_UDPHDR udp = nullptr;
        UINT payload = 0, left = 0;
        PVOID next = nullptr;
        // Ask only for header locations and lengths, never the payload pointer.
        if (!remaining || !WinDivertHelperParsePacket(packet, remaining, &ipv4, &ipv6,
                nullptr, nullptr, nullptr, &tcp, &udp, nullptr, &payload, &next, &left) ||
            left >= remaining || (left && next != packet + (remaining - left))) {
            totals.incomplete = true;
            break; // Cannot locate the next packet reliably.
        }
        const auto& addr = addresses[i];
        if (addr.Layer != WINDIVERT_LAYER_NETWORK || addr.Loopback ||
            (ipv4 == nullptr) == (ipv6 == nullptr) || (tcp == nullptr) == (udp == nullptr) ||
            payload > remaining - left) {
            totals.incomplete = true;
        } else if (payload) {
            // Batched packet boundaries are not necessarily naturally aligned.
            const auto dst = ipv4 ? offsetof(WINDIVERT_IPHDR, DstAddr) : offsetof(WINDIVERT_IPV6HDR, DstAddr);
            const auto src = ipv4 ? offsetof(WINDIVERT_IPHDR, SrcAddr) : offsetof(WINDIVERT_IPV6HDR, SrcAddr);
            const auto length = ipv4 ? 4u : 16u;
            if (observeAddresses(totals, interfaces, packet + dst, packet + src, length, payload)) {
                const void* transport = tcp ? static_cast<const void*>(tcp) : static_cast<const void*>(udp);
                owners.account(shared, tcp != nullptr, addr.Outbound != 0, transport,
                               packet + src, packet + dst, length, payload);
            }
        }
        packet = static_cast<const std::uint8_t*>(next);
        remaining = left;
    }
    if (remaining || totals.incomplete || interfaces.truncated)
        InterlockedExchange(&shared.incomplete, 1);
    for (unsigned i = 0; i < Count; ++i)
        if (totals.bytes[i])
            InterlockedExchangeAdd64(&shared.bytes[i], static_cast<LONG64>(totals.bytes[i]));
    InterlockedExchangeAdd(&shared.events, static_cast<LONG>(count));
}

DWORD measure(Shared& shared)
{
    const Interfaces interfaces = shared.interfaces;
    if (!interfaces.count || interfaces.count > interfaces.entries.size())
        return ERROR_INVALID_DATA;
    for (std::size_t i = 0; i < interfaces.count; ++i) {
        const auto& addr = interfaces.entries[i];
        if ((addr.length != 4 && addr.length != 16) || !addr.prefix || addr.prefix > addr.length * 8)
            return ERROR_INVALID_DATA;
    }

    HANDLE driver = WinDivertOpen("!loopback and (tcp or udp)", WINDIVERT_LAYER_NETWORK, 0,
                                  WINDIVERT_FLAG_SNIFF | WINDIVERT_FLAG_RECV_ONLY);
    if (driver == INVALID_HANDLE_VALUE) return GetLastError();
    struct CloseDriver { HANDLE h; ~CloseDriver() { WinDivertClose(h); } } close_driver{driver};
    UINT64 major = 0, minor = 0;
    if (!WinDivertGetParam(driver, WINDIVERT_PARAM_VERSION_MAJOR, &major) ||
        !WinDivertGetParam(driver, WINDIVERT_PARAM_VERSION_MINOR, &minor))
        return GetLastError();
    if (major != 2 || minor != 2) return ERROR_REVISION_MISMATCH;

    HANDLE pending = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!pending) return GetLastError();
    struct CloseEvent { HANDLE h; ~CloseEvent() { CloseHandle(h); } } close_event{pending};
    static std::uint8_t packets[kCapacity];
    WINDIVERT_ADDRESS addresses[kBatch];
    TrafficOwners owners;
    heartbeat(shared);
    owners.poll(shared);
    InterlockedExchange(&shared.ready, 1);
    for (;;) {
        OVERLAPPED op{};
        op.hEvent = pending;
        if (!ResetEvent(pending)) return GetLastError();
        UINT address_bytes = sizeof(addresses);
        if (!WinDivertRecvEx(driver, packets, kCapacity, nullptr, 0, addresses, &address_bytes, &op)) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) return error;
            DWORD wait;
            while ((wait = WaitForSingleObject(pending, 500)) == WAIT_TIMEOUT) {
                heartbeat(shared);
                owners.poll(shared);
            }
            if (wait != WAIT_OBJECT_0) {
                const DWORD failure = GetLastError();
                CancelIoEx(driver, &op);
                // Never release the OVERLAPPED or buffers while a read can still reference them.
                if (WaitForSingleObject(pending, 1000) != WAIT_OBJECT_0) {
                    InterlockedExchange(&shared.error, static_cast<LONG>(failure));
                    ExitProcess(1);
                }
                return failure;
            }
        }
        DWORD received = 0;
        if (!GetOverlappedResult(driver, &op, &received, FALSE)) return GetLastError();
        if (!received || received > kCapacity || !address_bytes || address_bytes > sizeof(addresses) ||
            address_bytes % sizeof(WINDIVERT_ADDRESS))
            return ERROR_INVALID_DATA;
        owners.poll(shared);
        account(shared, owners, interfaces, packets, received, addresses,
                static_cast<UINT>(address_bytes / sizeof(WINDIVERT_ADDRESS)));
        heartbeat(shared);
    }
}
} // namespace

int main(int argc, char** argv)
{
    using namespace host::traffic;
    if (argc != 3 || std::string_view(argv[1]) != "--traffic") return 2;
    std::uintptr_t value = 0;
    const std::string_view arg(argv[2]);
    const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != arg.data() + arg.size() || !value) return 2;
    HANDLE mapping = reinterpret_cast<HANDLE>(value);
    BOOL in_job = FALSE;
    if (!IsProcessInJob(GetCurrentProcess(), nullptr, &in_job) || !in_job) return 2;
    auto* shared = static_cast<Shared*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
    CloseHandle(mapping);
    if (!shared) return 2;
    const DWORD error = measure(*shared);
    InterlockedExchange(&shared->error, static_cast<LONG>(error ? error : DWORD(ERROR_INVALID_DATA)));
    InterlockedExchange(&shared->ready, 0);
    UnmapViewOfFile(shared);
    return 1;
}
