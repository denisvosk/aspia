// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Destructive operations are confined to a newly-created private test directory.
// The production helper switch, configuration and system cleanup roots are NEVER invoked.
#include "host/cleanup_windows.h"
#include "common/cleanup_policy.h"
#include <Windows.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {
void require(bool condition, const char* description)
{
    if (!condition) { std::cerr << description << " (Windows " << GetLastError() << ")\n"; std::exit(1); }
}
uint64_t nowTicks()
{
    FILETIME value{}; GetSystemTimeAsFileTime(&value);
    return (uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}
void makeFile(const std::filesystem::path& path, bool old)
{
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE | FILE_WRITE_ATTRIBUTES, 0,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "Create test file");
    DWORD written = 0;
    require(WriteFile(handle, "test", 4, &written, nullptr) && written == 4, "Write test file");
    require(FlushFileBuffers(handle) != FALSE, "Flush test file");
    if (old)
    {
        FILE_BASIC_INFO info{};
        info.CreationTime.QuadPart = info.LastAccessTime.QuadPart = info.LastWriteTime.QuadPart =
            info.ChangeTime.QuadPart = nowTicks() - 2 * common::cleanup::kMinimumAgeTicks;
        info.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        require(SetFileInformationByHandle(handle, FileBasicInfo, &info, sizeof(info)) != FALSE, "Age test file");
    }
    CloseHandle(handle);
}
void makeLink(const std::filesystem::path& name, const std::filesystem::path& target, bool directory)
{
    require(CreateSymbolicLinkW(name.c_str(), target.c_str(), directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) != FALSE,
        "Create test reparse point (run test as administrator)");
}
}

int main()
{
    wchar_t temp[MAX_PATH]{};
    require(GetTempPathW(MAX_PATH, temp) != 0, "Get temporary directory");
    // GetTempPath may contain RUNNER~1 on hosted Windows. The production walker
    // deliberately compares long normalized names and must not accept aliases.
    wchar_t long_temp[32768]{};
    const DWORD long_length = GetLongPathNameW(temp, long_temp, 32768);
    require(long_length != 0 && long_length < 32768, "Expand temporary directory name");
    const auto sandbox = std::filesystem::path(long_temp) /
        (L"AspiaCleanupTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(sandbox.c_str(), nullptr) != FALSE, "Create private test directory");
    struct RemoveTestDirectory { std::filesystem::path path; ~RemoveTestDirectory() {
        std::error_code error; std::filesystem::remove_all(path, error);
    } } remove_test{ sandbox };
    const auto target = sandbox / L"target";
    const auto outside = sandbox / L"outside";
    std::filesystem::create_directories(target / L"nested");
    std::filesystem::create_directories(outside);
    makeFile(target / L"old.tmp", true);
    makeFile(target / L"new.tmp", false);
    makeFile(target / L"locked.tmp", true);
    makeFile(target / L"readonly.tmp", true);
    makeFile(target / L"nested" / L"old.tmp", true);
    makeFile(outside / L"keep.tmp", true);
    require(SetFileAttributesW((target / L"readonly.tmp").c_str(), FILE_ATTRIBUTE_READONLY) != FALSE, "Set read-only");
    require(CreateHardLinkW((target / L"hardlink.tmp").c_str(), (outside / L"keep.tmp").c_str(), nullptr) != FALSE, "Create hard link");
    makeLink(target / L"file-link", outside / L"keep.tmp", false);
    makeLink(target / L"directory-link", outside, true);
    HANDLE locked = CreateFileW((target / L"locked.tmp").c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    require(locked != INVALID_HANDLE_VALUE, "Open active file");

    host::cleanup::Result result;
    host::cleanup::cleanTree(target, nowTicks(), std::chrono::steady_clock::now() + std::chrono::seconds(10), &result);
    std::cout << "Cleanup result: visited=" << result.visited << ", directories=" << result.directories
              << ", deleted=" << result.deleted << ", skipped=" << result.skipped
              << ", bytes=" << result.removed_bytes << ", error=" << result.windows_error
              << ", limited=" << result.limited << std::endl;
    require(result.deleted == 2 && result.removed_bytes == 8, "Delete only the two eligible files");
    require(!std::filesystem::exists(target / L"old.tmp"), "Old file removed");
    require(!std::filesystem::exists(target / L"nested" / L"old.tmp"), "Old nested file removed");
    require(std::filesystem::exists(target / L"nested"), "Never remove directories");
    for (const auto* name : {L"new.tmp", L"locked.tmp", L"readonly.tmp", L"hardlink.tmp", L"file-link", L"directory-link"})
        require(std::filesystem::exists(target / name), "Excluded file/link survives");
    require(std::filesystem::exists(outside / L"keep.tmp"), "Never leave the trusted tree");
    CloseHandle(locked);

    makeLink(sandbox / L"root-link", outside, true);
    result = {};
    host::cleanup::cleanTree(sandbox / L"root-link", nowTicks(), std::chrono::steady_clock::now() + std::chrono::seconds(10), &result);
    require(result.deleted == 0 && result.windows_error != 0 && std::filesystem::exists(outside / L"keep.tmp"), "Reject a root reparse point");

    makeFile(target / L"budget.tmp", true);
    result = {};
    host::cleanup::cleanTree(target, nowTicks(), std::chrono::steady_clock::now() - std::chrono::seconds(1), &result);
    require(result.limited && result.deleted == 0 && std::filesystem::exists(target / L"budget.tmp"), "Expired time budget is non-destructive");
    result = {}; result.visited = common::cleanup::kMaximumVisited;
    host::cleanup::cleanTree(target, nowTicks(), std::chrono::steady_clock::now() + std::chrono::seconds(10), &result);
    require(result.limited && result.deleted == 0, "Exhausted item budget is non-destructive");
    SetFileAttributesW((target / L"readonly.tmp").c_str(), FILE_ATTRIBUTE_NORMAL);
    std::cout << "Cleanup Windows handle, reparse, locked-file and budget tests passed\n";
}
