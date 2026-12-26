// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/monitor_storage_win.h"
#include <shlobj.h>
#include <iostream>

int main()
{
    wchar_t program_data[MAX_PATH]{};
    const HRESULT result = SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA,
        nullptr, SHGFP_TYPE_CURRENT, program_data);
    if (FAILED(result)) {
        std::cerr << "SHGetFolderPathW failed: " << result << std::endl;
        return 1;
    }
    if (!host::monitoring_storage::selfTest(program_data)) return 1;
    std::cout << "Native monitoring directory ownership, sharing and hardlink probes passed." << std::endl;
    return 0;
}
