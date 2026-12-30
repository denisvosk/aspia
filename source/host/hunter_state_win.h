// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_HUNTER_STATE_WIN_H
#define HOST_HUNTER_STATE_WIN_H
#include "base/desktop/hunter_tags.h"
#include <Windows.h>
#include <sddl.h>
#include <string>
namespace host {
// Only the desktop agent writes this session-local, manual-reset event.
// Monitoring is advisory. No reader is required for normal operation.
class HunterState final
{
public:
    HunterState()
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;GA;;;SY)(A;;0x00100000;;;IU)(A;;0x00100000;;;BA)",
                SDDL_REVISION_1, &sd, nullptr))
            return;
        SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), sd, FALSE};
        const auto name = hunter_tags::kAgentPrefix + std::to_wstring(GetCurrentProcessId());
        SetLastError(ERROR_SUCCESS);
        event_ = CreateEventW(&sa, TRUE, FALSE, name.c_str());
        const DWORD status = GetLastError();
        LocalFree(sd);
        if (event_ && status == ERROR_ALREADY_EXISTS)
        {
            CloseHandle(event_);
            event_ = nullptr;
        }
    }
    HunterState(const HunterState&) = delete;
    HunterState& operator=(const HunterState&) = delete;
    ~HunterState()
    {
        if (event_)
            CloseHandle(event_);
    }
    void publish(bool active)
    {
        if (!event_)
            return;
        if (active)
            SetEvent(event_);
        else
            ResetEvent(event_);
    }
private:
    HANDLE event_ = nullptr;
};
} // namespace host
#endif
