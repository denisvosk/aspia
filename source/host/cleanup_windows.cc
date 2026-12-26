// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/cleanup_windows.h"
#include "common/cleanup_policy.h"

#if defined(OS_WIN)
#include "base/win/scoped_object.h"
#include <Windows.h>
#include <string>
#include <vector>

namespace host::cleanup {
namespace {

using Handle = base::win::ScopedHandle;

uint64_t ticks(const FILETIME& value)
{
    return (uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

bool samePath(HANDLE handle, const std::filesystem::path& path)
{
    std::wstring expected = L"\\\\?\\" + path.native();
    while (expected.size() > 7 && expected.back() == L'\\') expected.pop_back();
    std::vector<wchar_t> actual(32768);
    const DWORD length = GetFinalPathNameByHandleW(handle, actual.data(),
        static_cast<DWORD>(actual.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= actual.size()) return false;
    std::wstring value(actual.data(), length);
    while (value.size() > 7 && value.back() == L'\\') value.pop_back();
    return CompareStringOrdinal(value.c_str(), -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

Handle openDirectory(const std::filesystem::path& path)
{
    // Denying WRITE and DELETE sharing pins both the directory name and its reparse
    // metadata while descendant paths are used. If another writer holds it, skip it.
    Handle handle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!handle.isValid() || !GetFileInformationByHandle(handle.get(), &info)) return {};
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !samePath(handle.get(), path))
    {
        SetLastError(ERROR_ACCESS_DENIED);
        return {};
    }
    return handle;
}

bool validChild(const std::wstring& name)
{
    return !name.empty() && name != L"." && name != L".." &&
        name.find_first_of(L"\\/:") == std::wstring::npos;
}

bool withinBudget(std::chrono::steady_clock::time_point deadline, Result* result)
{
    if (std::chrono::steady_clock::now() >= deadline ||
        result->visited >= common::cleanup::kMaximumVisited ||
        result->deleted >= common::cleanup::kMaximumDeleted ||
        result->removed_bytes >= common::cleanup::kMaximumBytes)
    {
        result->limited = true;
        return false;
    }
    return true;
}

void removeCandidate(const std::filesystem::path& path, uint64_t now, Result* result)
{
    // Share mode zero refuses a file being read, written or deleted by another process.
    // We inspect and delete the same open object; no pathname-based DeleteFile race.
    Handle file(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | DELETE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info = {};
    FILE_BASIC_INFO basic = {};
    if (!file.isValid() || !GetFileInformationByHandle(file.get(), &info) ||
        !GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) ||
        !samePath(file.get(), path))
    {
        ++result->skipped;
        return;
    }
    common::cleanup::FileFacts facts;
    facts.directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    facts.reparse_point = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    facts.read_only = (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    facts.system = (info.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) != 0;
    facts.offline = (info.dwFileAttributes & FILE_ATTRIBUTE_OFFLINE) != 0;
    facts.links = info.nNumberOfLinks;
    facts.created = ticks(info.ftCreationTime);
    facts.modified = ticks(info.ftLastWriteTime);
    facts.changed = basic.ChangeTime.QuadPart > 0 ? uint64_t(basic.ChangeTime.QuadPart) : 0;
    facts.bytes = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (!common::cleanup::eligible(facts, now, common::cleanup::kMaximumBytes - result->removed_bytes))
    {
        ++result->skipped;
        return;
    }
    FILE_DISPOSITION_INFO disposition = { TRUE };
    if (!SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
    {
        result->windows_error = GetLastError();
        ++result->skipped;
        return;
    }
    file.reset();
    ++result->deleted;
    result->removed_bytes += facts.bytes;
}

void walk(const std::filesystem::path& directory, uint64_t now,
          std::chrono::steady_clock::time_point deadline, unsigned depth, Result* result)
{
    if (!withinBudget(deadline, result)) return;
    WIN32_FIND_DATAW entry = {};
    HANDLE raw = FindFirstFileExW((directory / L"*").c_str(), FindExInfoBasic, &entry,
                                 FindExSearchNameMatch, nullptr, 0);
    if (raw == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES)
            result->windows_error = error;
        return;
    }
    struct Search { HANDLE value; ~Search() { FindClose(value); } } search{ raw };
    do
    {
        const std::wstring name(entry.cFileName);
        if (!validChild(name)) continue;
        if (!withinBudget(deadline, result)) return;
        ++result->visited;
        const auto child = directory / name;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            ++result->skipped;
        else if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (depth >= common::cleanup::kMaximumDepth ||
                result->directories >= common::cleanup::kMaximumDirectories)
            {
                result->limited = true;
                ++result->skipped;
                continue;
            }
            auto pinned = openDirectory(child);
            if (!pinned.isValid()) { ++result->skipped; continue; }
            ++result->directories;
            walk(child, now, deadline, depth + 1, result);
        }
        else
            removeCandidate(child, now, result);
        // Avoid a long uninterrupted burst of metadata operations even on fast storage.
        if ((result->visited & 63) == 0) Sleep(1);
    } while (FindNextFileW(search.value, &entry));
    const DWORD error = GetLastError();
    if (error != ERROR_NO_MORE_FILES) result->windows_error = error;
}

} // namespace

void cleanTree(const std::filesystem::path& root, uint64_t now_filetime,
               std::chrono::steady_clock::time_point deadline, Result* result)
{
    if (!result || !withinBudget(deadline, result)) return;
    const auto path = root.lexically_normal();
    const auto drive = path.root_name().native();
    // Only a local drive path. No UNC, device namespace, relative path or volume junction.
    if (!path.is_absolute() || drive.size() != 2 || drive[1] != L':' ||
        path == path.root_path() || GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED)
    {
        result->windows_error = ERROR_INVALID_NAME;
        return;
    }
    // Pin EVERY ancestor; otherwise replacing an ancestor with a junction could escape the root.
    std::vector<Handle> ancestors;
    std::filesystem::path current = path.root_path();
    auto volume = openDirectory(current);
    if (!volume.isValid()) { result->windows_error = ERROR_ACCESS_DENIED; return; }
    ancestors.emplace_back(std::move(volume));
    for (const auto& segment : path.relative_path())
    {
        if (!validChild(segment.native())) { result->windows_error = ERROR_INVALID_NAME; return; }
        current /= segment;
        auto handle = openDirectory(current);
        if (!handle.isValid())
        {
            const DWORD error = GetLastError();
            // Missing ETLLogs is normal. Other failures leave an explicit partial status.
            if (error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND)
                result->windows_error = error ? error : ERROR_ACCESS_DENIED;
            return;
        }
        ancestors.emplace_back(std::move(handle));
    }
    ++result->directories;
    walk(path, now_filetime, deadline, 0, result);
}

} // namespace host::cleanup
#endif
