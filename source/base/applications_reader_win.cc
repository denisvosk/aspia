//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "base/applications_reader.h"

#include "base/logging.h"
#include "base/strings/unicode.h"
#include "base/win/registry.h"

#include <string>

namespace base {

namespace {

const wchar_t kUninstallKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
const wchar_t kDisplayName[] = L"DisplayName";
const wchar_t kDisplayVersion[] = L"DisplayVersion";
const wchar_t kPublisher[] = L"Publisher";
const wchar_t kInstallDate[] = L"InstallDate";
const wchar_t kInstallLocation[] = L"InstallLocation";
const wchar_t kSystemComponent[] = L"SystemComponent";
const wchar_t kParentKeyName[] = L"ParentKeyName";

//--------------------------------------------------------------------------------------------------
bool addApplication(
    proto::system_info::Applications* message, HKEY root, const wchar_t* key_name, REGSAM access)
{
    const std::wstring key_path = std::wstring(kUninstallKeyPath) + L"\\" + key_name;
    win::RegistryKey key;

    LONG status = key.open(root, key_path.c_str(), access | KEY_READ);
    if (status != ERROR_SUCCESS)
    {
        LOG(LS_ERROR) << "Unable to open registry key: "
                      << SystemError(static_cast<DWORD>(status)).toString();
        return false;
    }

    DWORD system_component = 0;

    status = key.readValueDW(kSystemComponent, &system_component);
    if (status == ERROR_SUCCESS && system_component == 1)
        return false;

    std::wstring value;

    status = key.readValue(kParentKeyName, &value);
    if (status == ERROR_SUCCESS)
        return false;

    status = key.readValue(kDisplayName, &value);
    if (status != ERROR_SUCCESS)
        return false;

    proto::system_info::Applications::Application* item = message->add_application();

    item->set_name(utf8FromWide(value));

    status = key.readValue(kDisplayVersion, &value);
    if (status == ERROR_SUCCESS)
        item->set_version(utf8FromWide(value));

    status = key.readValue(kPublisher, &value);
    if (status == ERROR_SUCCESS)
        item->set_publisher(utf8FromWide(value));

    status = key.readValue(kInstallDate, &value);
    if (status == ERROR_SUCCESS)
        item->set_install_date(utf8FromWide(value));

    status = key.readValue(kInstallLocation, &value);
    if (status == ERROR_SUCCESS)
        item->set_install_location(utf8FromWide(value));

    return true;
}

// Keep enumeration and value lookup in the same hive and registry view.
// A per-user entry need not have an equivalent machine-wide entry.
void readView(proto::system_info::Applications* applications, HKEY root, REGSAM view)
{
    win::RegistryKeyIterator keys(root, kUninstallKeyPath, view);
    while (keys.valid())
    {
        addApplication(applications, root, keys.name(), view);
        ++keys;
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
void readApplicationsInformation(proto::system_info::Applications* applications)
{
    readView(applications, HKEY_LOCAL_MACHINE, 0);
    // HKCU\Software\...\Uninstall is shared between WOW64 views.
    readView(applications, HKEY_CURRENT_USER, 0);

#if (ARCH_CPU_X86 == 1)
    BOOL is_wow64;
    if (IsWow64Process(GetCurrentProcess(), &is_wow64) && is_wow64)
    {
        readView(applications, HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY);
    }
#elif (ARCH_CPU_X86_64 == 1)
    readView(applications, HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY);
#else
#error Unknown Architecture
#endif
}

} // namespace base
