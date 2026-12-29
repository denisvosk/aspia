// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef BASE_LOG_RETENTION_H
#define BASE_LOG_RETENTION_H

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include "base/win/scoped_object.h"
#endif

namespace base::log_retention {

namespace fs = std::filesystem;
constexpr std::uintmax_t kMiB = 1024 * 1024;
constexpr size_t kFileLimit = 128; // includes the new file, even if it stays empty

enum class Group { Other, Host, Client, Console, Router, Relay };

inline Group group(std::string_view prefix)
{
    if (prefix == "aspia_host_service" || prefix == "aspia_host" ||
        prefix == "aspia_desktop_agent" || prefix == "aspia_file_transfer_agent")
        return Group::Host;
    if (prefix == "aspia_console") return Group::Console;
    if (prefix == "aspia_client") return Group::Client;
    if (prefix == "aspia_router") return Group::Router;
    if (prefix == "aspia_relay") return Group::Relay;
    return Group::Other;
}

// Only accept the exact filenames emitted by logging.cc and mini_dump_writer.cc.
// In particular an arbitrary .log in a shared temp folder is not ours.
inline Group owner(std::string_view name, bool& dump)
{
    dump = name.ends_with(".dmp");
    if (!dump && !name.ends_with(".log")) return Group::Other;
    name.remove_suffix(4);
    const auto dash = name.find('-');
    const auto component = group(name.substr(0, dash));
    if (component == Group::Other || dash == name.npos) return Group::Other;
    name.remove_prefix(dash + 1);
    // YYYYMMDD-HHMMSS.mmm[.N]
    if ((dump && name.size() != 19) || (!dump && (name.size() < 21 || name.size() > 30)))
        return Group::Other;
    for (size_t i = 0; i < name.size(); ++i)
    {
        if (i == 8) { if (name[i] != '-') return Group::Other; }
        else if (i == 15 || i == 19) { if (name[i] != '.') return Group::Other; }
        else if (name[i] < '0' || name[i] > '9') return Group::Other;
    }
    return component;
}

struct Candidate
{
    fs::path path;
    fs::file_time_type modified;
    std::uintmax_t size;
    bool dump;
};

inline bool removeClosed(const Candidate& item)
{
#if defined(_WIN32)
    // An exclusive handle excludes concurrent writers. Pin the object while
    // checking it and deleting it; never follow a link to a different file.
    win::ScopedHandle handle(CreateFileW(item.path.c_str(), FILE_READ_ATTRIBUTES | DELETE,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!handle.isValid() || !GetFileInformationByHandle(handle.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nNumberOfLinks != 1)
        return false;
    FILE_DISPOSITION_INFO disposition = {};
    disposition.DeleteFile = TRUE;
    return SetFileInformationByHandle(handle.get(), FileDispositionInfo, &disposition,
                                      sizeof(disposition)) != FALSE;
#else
    std::error_code ec;
    return fs::hard_link_count(item.path, ec) == 1 && !ec && fs::remove(item.path, ec);
#endif
}

// Run only at file open/rotation. A busy or inaccessible file stays charged
// to the budget. The executing process always gets space for one segment.
inline void prune(const fs::path& directory, const fs::path& active,
                  std::string_view prefix, size_t max_age_days, size_t segment_size)
{
    const Group component = group(prefix);
    if (component == Group::Other) return;
#if defined(_WIN32)
    win::ScopedHandle pin(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION dir_info = {};
    if (!pin.isValid() || !GetFileInformationByHandle(pin.get(), &dir_info) ||
        (dir_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return;
#endif
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(directory, ec)) || ec) return;

    const auto limit = (component == Group::Client ? 16 : 32) * kMiB;
    const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24 * max_age_days);
    std::uintmax_t bytes = segment_size;
    size_t files = 1;
    std::vector<Candidate> items;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto& path = it->path();
        if (path == active) continue;
        const auto name = path.filename().native();
        if (name.size() > 64 || !std::all_of(name.begin(), name.end(),
            [](auto c) { return static_cast<unsigned>(c) < 128; })) continue;
        bool dump;
        std::string ascii;
        for (auto c : name) ascii.push_back(static_cast<char>(c));
        if (owner(ascii, dump) != component) continue;
        std::error_code error;
        if (!fs::is_regular_file(it->symlink_status(error)) || error) continue;
        auto modified = it->last_write_time(error);
        if (error) continue;
        auto size = it->file_size(error);
        if (error) continue;
        if (!dump)
        {
            bytes += size;
            ++files;
        }
        items.push_back({path, modified, size, dump});
    }
    std::sort(items.begin(), items.end(), [](const Candidate& a, const Candidate& b) {
        return a.modified < b.modified;
    });
    for (const auto& item : items)
    {
        const bool expired = max_age_days && item.modified < cutoff;
        if (!expired && (item.dump || (bytes <= limit && files <= kFileLimit))) continue;
        if (removeClosed(item) && !item.dump)
        {
            bytes -= item.size;
            --files;
        }
    }
}

} // namespace base::log_retention
#endif // BASE_LOG_RETENTION_H
