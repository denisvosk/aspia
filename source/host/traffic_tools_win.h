// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_TRAFFIC_TOOLS_WIN_H
#define HOST_TRAFFIC_TOOLS_WIN_H
#include "host/traffic_split.h"
#include <windows.h>
#include <tlhelp32.h>
#include <cwchar>

namespace host::traffic {
// Basenames are a diagnostic hint, not an authenticated product identity.
// Only a small fixed set of family IDs and their ephemeral PIDs are kept in memory.
struct ToolProcesses {
    struct Entry { DWORD pid; unsigned index; };
    std::array<Entry,96> entries{};
    unsigned count=0, state=0;
    unsigned find(DWORD pid)const noexcept {
        for(unsigned i=0;i<count;++i)if(entries[i].pid==pid)return entries[i].index;
        return kTools;
    }
    static unsigned family(const wchar_t* name) noexcept {
        struct Name {const wchar_t* image;unsigned index;};
        static constexpr Name names[]={
            {L"AnyDesk.exe",0},{L"RustDesk.exe",1},
            {L"TeamViewer.exe",2},{L"TeamViewer_Service.exe",2},{L"TeamViewerQS.exe",2},
            {L"RuDesktop.exe",3},{L"RuDesktopService.exe",3},
            {L"Kontur.Dostup.Abonent.exe",4},{L"kontur.dostup.session.host.exe",4},
            {L"kontur.dostup.gui.host.exe",4},{L"Kontur.Dostup.Operator.exe",4},
            {L"RuDesk.exe",5}
        };
        for(const auto& entry:names)if(_wcsicmp(name,entry.image)==0)return entry.index;
        return kTools;
    }
    void refresh() noexcept {
        count=0;state=kToolPartial;
        const HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
        if(snapshot==INVALID_HANDLE_VALUE)return;
        PROCESSENTRY32W item{};item.dwSize=sizeof(item);
        if(Process32FirstW(snapshot,&item)){
            state=kToolScan;
            do {
                const auto id=family(item.szExeFile);
                if(id>=kTools || !item.th32ProcessID)continue;
                state|=1u<<id;
                if(count<entries.size())entries[count++]={item.th32ProcessID,id};
                else state|=kToolPartial;
            } while(Process32NextW(snapshot,&item));
            if(GetLastError()!=ERROR_NO_MORE_FILES)state|=kToolPartial;
        }
        CloseHandle(snapshot);
    }
};
}
#endif
