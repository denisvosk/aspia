// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_MONITOR_STORAGE_WIN_H
#define HOST_MONITOR_STORAGE_WIN_H
#include "build/build_config.h"
#if defined(OS_WIN)
#include <Windows.h>
#include <filesystem>
#include <vector>
namespace host::monitoring_storage {
// program_data is supplied by BasePaths::commonAppData, never by a remote request.
// The caller owns the returned directory and all ancestor handles, including on failure.
HANDLE openDirectory(const std::filesystem::path& program_data,
                     const std::filesystem::path& path, std::vector<HANDLE>* ancestors);
// Creates only unique synthetic siblings, never production history or cleanup roots.
bool selfTest(const std::filesystem::path& program_data);
}
#endif
#endif
