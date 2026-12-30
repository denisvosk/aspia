// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef COMMON_WIN_INSTALLER_PATH_H
#define COMMON_WIN_INSTALLER_PATH_H

#include <windows.h>
#include <filesystem>

namespace common {

// Use the system installer for this process architecture. Never search PATH
// or fall back to another copy if Windows Installer is missing.
inline DWORD systemInstallerPath(std::filesystem::path* path)
{
    wchar_t directory[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(directory, MAX_PATH);
    if (!length)
        return GetLastError();
    if (length >= MAX_PATH)
        return ERROR_INSUFFICIENT_BUFFER;

    *path = std::filesystem::path(directory) / L"msiexec.exe";
    const DWORD attributes = GetFileAttributesW(path->c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError();
    if (attributes & FILE_ATTRIBUTE_DIRECTORY)
        return ERROR_FILE_NOT_FOUND;
    return ERROR_SUCCESS;
}

} // namespace common

#endif // COMMON_WIN_INSTALLER_PATH_H
