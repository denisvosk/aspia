// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string_view>

namespace support_flow {
// Fixed-size, one-way records, no addresses, payload, paths or executable commands.
enum : uint32_t { Ready=1, Open, Close, Gap, Failure };
struct Wire {
    uint32_t type=0, product=0, pid=0, session=0;
    uint32_t local=0, remote=0, protocol=0, error=0;
    uint64_t id=0, utc_ms=0;
};
static_assert(sizeof(Wire)==48);
inline bool valid(const Wire& w, uint64_t now)
{
    return (w.type==Open || w.type==Close) && w.id && w.pid &&
        w.product && w.product<=32 && !(w.product & (w.product-1)) &&
        w.local && w.local<=65535 && w.remote && w.remote<=65535 &&
        (w.protocol==6 || w.protocol==17) && w.utc_ms<=now+1000 &&
        w.utc_ms+20000>=now;
}
// Exact lower-case executable base name; product bits shared by WFP + Host UI.
inline uint32_t identify(std::wstring_view exe)
{
    if(exe==L"anydesk.exe")return 1;
    if(exe==L"rustdesk.exe")return 2;
    if(exe==L"teamviewer.exe" || exe==L"teamviewer_service.exe")return 4;
    if(exe==L"rudesktop.exe")return 8;
    if(exe==L"kontur.dostup.abonent.exe" || exe==L"kontur.dostup.session.host.exe" ||
       exe==L"kontur.dostup.gui.host.exe")return 16;
    if(exe==L"rudesk.exe")return 32;
    return 0;
}
}
