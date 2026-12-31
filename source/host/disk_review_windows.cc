// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/disk_cleanup.h"
#include "common/diagnostic_policy.h"
#include "base/strings/unicode.h"
#include "proto/system_info.pb.h"
#include <windows.h>
#include <userenv.h>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <memory>

namespace host {
namespace {
using namespace disk_review;
using Clock = std::chrono::steady_clock;
using Review = proto::system_info::DiskReview;
using Item = Review::Item;
constexpr DWORD excluded = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
    FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_DEVICE;
int64_t timestamp(FILETIME ft) {
    const auto ticks = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return ticks ? static_cast<int64_t>(ticks / 10000000) - 11644473600LL : 0;
}
wchar_t upperDrive(wchar_t letter) {
    return letter >= L'a' && letter <= L'z' ? letter - L'a' + L'A' : letter;
}
// Bind local I/O to the selected volume. Reusing its drive letter for a
// different device must never redirect an in-progress walk or comparison.
std::wstring full(const std::wstring& path, const Volume* volume) {
    if (volume) return volume->mount + path.substr(3);
    return L"\\\\?\\" + path;
}
struct Search {
    HANDLE value;
    ~Search() { if (value != INVALID_HANDLE_VALUE) FindClose(value); }
};
// Pin directories while traversing them. A link, offline placeholder or
// network drive is never an invitation to scan a different tree.
struct Handles {
    explicit Handles(const Volume* selected = nullptr) : volume(selected) {}
    const Volume* volume;
    std::vector<HANDLE> open;
    ~Handles() { for (HANDLE h : open) CloseHandle(h); }
    bool pin(const std::wstring& path) {
        if (path.size() < 2 || path[1] != L':') return false;
        if (volume) {
            if (volume->letter != upperDrive(path.front())) return false;
        } else if (GetDriveTypeW((path.substr(0, 2) + L"\\").c_str()) != DRIVE_FIXED) return false;
        if (path.size() == 2) return true;
        if (path.size() < 4 || path[2] != L'\\') return false;
        size_t pos = 3;
        do {
            pos = path.find(L'\\', pos + 1);
            HANDLE h = CreateFileW(full(path.substr(0, pos), volume).c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;
            open.push_back(h);
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & excluded) ||
                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
        } while (pos != std::wstring::npos);
        return true;
    }
    HANDLE file(const Entry& f) {
        if (!pin(f.path.substr(0, f.path.rfind(L'\\')))) return INVALID_HANDLE_VALUE;
        HANDLE h = CreateFileW(full(f.path, volume).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return h;
        open.push_back(h);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(h, &info) || info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (excluded | FILE_ATTRIBUTE_DIRECTORY)) ||
            ((uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow) != f.bytes ||
            timestamp(info.ftLastWriteTime) != f.modified) return INVALID_HANDLE_VALUE;
        return h;
    }
};
struct Scan {
    Index index;
    Clock::time_point start = Clock::now();
    uint64_t remaining = 4ULL * 1024 * MiB;
    uint32_t skipped = 0, visited = 0, folders = 0;
    size_t path_chars = 0;
    int64_t now;
    const std::atomic_bool* stop = nullptr;
    const Volume* volume = nullptr;
    bool root_failed = false;
    int walk_seconds = 45, total_seconds = 78;
    explicit Scan(int64_t timestamp) : now(timestamp) {}

    std::vector<std::wstring> excluded_roots;
    bool omitTopFolder(const std::wstring& name) const {
        if (name.empty() || name.front() == L'$' || name.front() == L'.') return true;
        for (const auto* system : {L"Windows", L"Windows.old", L"WinNT", L"Users", L"Documents and Settings",
                L"Program Files", L"Program Files (x86)", L"ProgramData", L"Recovery", L"PerfLogs",
                L"System Volume Information", L"MSOCache", L"Config.Msi", L"Boot", L"EFI", L"inetpub",
                L"System32", L"WindowsApps", L"WpSystem", L"Program Files (Arm)", L"AppData"})
            if (!_wcsicmp(name.c_str(), system)) return true;
        for (const auto& skip : excluded_roots)
            if (!_wcsicmp(name.c_str(), skip.c_str())) return true;
        return false;
    }
    void excludeParent(const std::wstring& path) {
        if (path.size() > 3 && path[1] == L':')
            excluded_roots.push_back(path.substr(3, path.find(L'\\', 3) - 3));
    }

    bool cancelled() const { return stop && stop->load(std::memory_order_relaxed); }
    bool comparisonExpired() const {
        return cancelled() || Clock::now() - start > std::chrono::seconds(total_seconds);
    }

    Match compare(const Entry& a, const Entry& b) {
        if (a.bytes > remaining / 2 || comparisonExpired())
            return Match::Unchecked;
        Handles handles(volume);
        const HANDLE left = handles.file(a), right = handles.file(b);
        if (left == INVALID_HANDLE_VALUE || right == INVALID_HANDLE_VALUE) {
            ++skipped;
            return Match::Unchecked;
        }
        constexpr DWORD block = 128 * 1024;
        auto pair = std::make_unique<char[]>(block * 2);
        for (uint64_t offset = 0; offset < a.bytes;) {
            if (comparisonExpired()) return Match::Unchecked;
            DWORD length = static_cast<DWORD>((std::min<uint64_t>)(block, a.bytes - offset));
            DWORD n = 0;
            remaining -= 2 * length;
            if (!ReadFile(left, pair.get(), length, &n, nullptr) || n != length ||
                !ReadFile(right, pair.get() + block, length, &n, nullptr) || n != length) {
                ++skipped;
                return Match::Unchecked;
            }
            if (std::memcmp(pair.get(), pair.get() + block, length)) return Match::Different;
            offset += length;
        }
        return Match::Equal;
    }

    struct Child {
        std::wstring name;
        uint64_t bytes;
        int64_t modified;
        DWORD attr;
    };
    bool timeUp() const {
        return cancelled() || path_chars > 14 * 1024 * 1024 ||
            Clock::now() - start > std::chrono::seconds(walk_seconds);
    }
    bool list(const std::wstring& path, std::vector<Child>& children) {
        WIN32_FIND_DATAW data{};
        Search search{FindFirstFileW(full(path + L"\\*", volume).c_str(), &data)};
        if (search.value == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) return true;
            ++skipped;
            return false;
        }
        do {
            if (visited >= 75000 || timeUp()) { index.limited = true; return false; }
            if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
            ++visited;
            if (stop && (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
            if (data.dwFileAttributes & excluded) { ++skipped; continue; }
            children.push_back({data.cFileName, (uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow,
                timestamp(data.ftLastWriteTime), data.dwFileAttributes});
        } while (FindNextFileW(search.value, &data));
        if (GetLastError() != ERROR_NO_MORE_FILES) { ++skipped; return false; }
        std::sort(children.begin(), children.end(), [](const Child& a, const Child& b) {
            return a.name < b.name;
        });
        return true;
    }
    std::map<Kind, std::vector<Entry>> singles;
    void offer(Kind kind, const Entry& f) {
        auto& top = singles[kind];
        top.push_back(f);
        if (top.size() > 40) {
            index.limited = true;
            top.erase(std::min_element(top.begin(), top.end(),
                [](const auto& a, const auto& b) { return a.bytes < b.bytes; }));
        }
    }

    // Large user files are candidates for review only. For temporary and
    // browser locations return one total per known root, never cache contents.
    void visit(Entry& dir, unsigned depth, Kind kind) {
        if (depth > 32 || dir.path.size() > 600) { ++skipped; return; }
        if (timeUp() || visited >= 75000) { index.limited = true; ++skipped; return; }
        Handles handles(volume);
        if (!handles.pin(dir.path)) {
            if (dir.path.size() == 2) root_failed = true;
            const DWORD err = GetLastError();
            if (depth || (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)) ++skipped;
            return;
        }
        const auto first = index.files.size();
        const auto missed = skipped;
        ++folders;
        std::vector<Child> children;
        if (!list(dir.path, children)) {
            if (dir.path.size() == 2 && !index.limited) root_failed = true;
            ++skipped;
        }
        Entry pictures{dir.path, 0, 0, 0};
        for (const auto& child : children) {
            if (timeUp()) { index.limited = true; ++skipped; break; }
            if (dir.path.size() == 2 && (child.attr & FILE_ATTRIBUTE_DIRECTORY) &&
                omitTopFolder(child.name)) continue;
            Entry e{dir.path + L"\\" + child.name, child.bytes, child.modified};
            if (e.path.size() > 600) { ++skipped; continue; }
            if (child.attr & FILE_ATTRIBUTE_DIRECTORY) {
                e.count = 0;
                e.bytes = 0;
                visit(e, depth + 1, kind);
            } else if (kind == Kind::Temp || kind == Kind::Cache) {
                if (e.modified <= 0 || now - e.modified < 7 * 86400) continue;
            } else {
                path_chars += e.path.size();
                index.files.push_back(e);
                if (isPhoto(e)) {
                    pictures.bytes += e.bytes;
                    pictures.modified = (std::max)(pictures.modified, e.modified);
                    ++pictures.count;
                }
                if (e.bytes >= 10 * MiB) {
                    Kind k = category(e, now);
                    if (stop && k == Kind::Archive && e.modified > 0 && now - e.modified > 3LL * 365 * 86400)
                        k = Kind::OldArchive;
                    if (k != Kind::Large || e.bytes >= 100 * MiB) offer(k, e);
                }
            }
            dir.count += e.count;
            dir.bytes += e.bytes;
            dir.modified = (std::max)(dir.modified, e.modified);
        }
        if (pictures.count >= 10 && pictures.bytes >= 10 * MiB) offer(Kind::Photos, pictures);
        if (dir.path.size() > 2 && kind == Kind::Large && dir.bytes >= 10 * MiB && missed == skipped) {
            path_chars += dir.path.size();
            index.folders.push_back({dir, first});
        }
    }
    void root(const std::wstring& path, Kind kind) {
        Entry dir{path, 0, 0, 0};
        visit(dir, 0, kind);
        if (kind != Kind::Large && dir.count) offer(kind, dir);
    }
    void run() {
        wchar_t win[MAX_PATH]{};
        const auto n = GetSystemWindowsDirectoryW(win, MAX_PATH);
        if (n < 3 || n >= MAX_PATH || win[1] != L':') { ++skipped; return; }
        const std::wstring drive(win, 2);
        const auto users = drive + L"\\Users";
        Handles handles;
        std::vector<Child> profiles;
        if (handles.pin(users)) list(users, profiles);
        else ++skipped;
        std::vector<std::wstring> homes;
        for (const auto& p : profiles) {
            if (!(p.attr & FILE_ATTRIBUTE_DIRECTORY) || p.name == L"Default" ||
                p.name == L"Default User" || p.name == L"All Users") continue;
            homes.push_back(users + L"\\" + p.name);
        }
        for (const auto* folder : {L"Downloads", L"Desktop", L"Videos", L"Pictures", L"Documents", L"Music"}) {
            for (const auto& home : homes) root(home + L"\\" + folder, Kind::Large);
        }
        root(std::wstring(win) + L"\\Temp", Kind::Temp);
        root(drive + L"\\ProgramData\\Microsoft\\Diagnosis\\ETLLogs", Kind::Temp);
        for (const auto& home : homes) userCaches(home);
        finish();
    }
    void userCaches(const std::wstring& home) {
        const auto local = home + L"\\AppData\\Local\\";
        root(local + L"Temp", Kind::Temp);
        for (const auto* cache : {L"Google\\Chrome\\User Data\\Default\\Cache",
                L"Microsoft\\Edge\\User Data\\Default\\Cache", L"Yandex\\YandexBrowser\\User Data\\Default\\Cache"})
            root(local + cache, Kind::Cache);
    }
    void runLocal(const Volume& selected, const std::wstring& home,
                  const std::atomic_bool& cancel, bool automatic) {
        volume = &selected;
        const std::wstring drive{selected.letter, L':'};
        stop = &cancel;
        if (automatic) {
            // A background hint should not consume the full manual review budget.
            walk_seconds = 15;
            total_seconds = 25;
            remaining = 2 * Volume::GiB;
        } else {
            remaining = 8 * Volume::GiB;
        }
        const bool same_drive = !_wcsnicmp(home.c_str(), drive.c_str(), 2);
        if (same_drive) {
            for (const auto* folder : {L"Downloads", L"Desktop", L"Videos", L"Pictures", L"Documents", L"Music"})
                root(home + L"\\" + folder, Kind::Large);
            excludeParent(home);
        }
        // Also look under e.g. C:\Photos. Do not descend into the profiles
        // tree (including a custom location) or Windows installation.
        wchar_t profiles[1024]{}, windows[MAX_PATH]{};
        DWORD length = 1024;
        const DWORD n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
        if (n > 2 && n < MAX_PATH && GetProfilesDirectoryW(profiles, &length)) {
            if (!_wcsnicmp(profiles, drive.c_str(), 2)) excludeParent(profiles);
            if (!_wcsnicmp(windows, drive.c_str(), 2)) excludeParent(windows);
            root(drive, Kind::Large);
        } else {
            root_failed = true;
            ++skipped;
        }
        if (same_drive) userCaches(home);
        finish();
    }
    void finish() {
        if (cancelled()) return;
        index.groupFolders();
        if (cancelled()) return;
        index.groupFiles([this](const Entry& a, const Entry& b) { return compare(a, b); });
        for (auto& bucket : singles)
            for (const auto& f : bucket.second) index.single(bucket.first, f);
    }
};

Item::Kind wireKind(Kind value) {
    switch (value) {
        case Kind::Duplicate: return Item::EXACT_COPY;
        case Kind::SimilarFolder: return Item::SIMILAR_FOLDER;
        case Kind::Large: return Item::LARGE;
        case Kind::Video: return Item::VIDEO;
        case Kind::Photos: return Item::PHOTOS;
        case Kind::OldArchive:
        case Kind::Archive: return Item::ARCHIVE;
        case Kind::Installer: return Item::INSTALLER;
        case Kind::Old: return Item::OLD;
        case Kind::Temp: return Item::TEMP;
        case Kind::Cache: return Item::CACHE;
        case Kind::SameSize: return Item::SAME_SIZE;
    }
    return Item::UNKNOWN;
}
} // namespace

void collectDiskReview(proto::system_info::DiskReview* review, int64_t now) {
    Scan scan(now);
    scan.run();
    auto& groups = scan.index.results;
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
        return a.rows.front().bytes > b.rows.front().bytes;
    });
    std::map<Kind, size_t> counts;
    uint32_t group_id = 0;
    for (const auto& group : groups) {
        const auto n = group.rows.size();
        // Keep groups whole; reserve room for other categories.
        if (counts[group.kind] + n > 100 ||
            n + review->items_size() > common::diagnostics::kMaxReviewItems ||
            review->ByteSizeLong() + 1900 * n > 900 * 1024) {
            scan.index.limited = true;
            continue;
        }
        counts[group.kind] += n;
        const auto id = n > 1 ? ++group_id : 0;
        for (const auto& row : group.rows) {
            auto* item = review->add_items();
            item->set_kind(wireKind(group.kind));
            item->set_path(base::utf8FromUtf16(std::u16string_view(
                reinterpret_cast<const char16_t*>(row.path.data()), row.path.size())));
            item->set_size_bytes(row.bytes);
            item->set_files(row.count);
            item->set_group_id(id);
            item->set_modified_utc(row.modified);
        }
    }
    review->set_files_seen(static_cast<uint32_t>(scan.index.files.size()));
    review->set_folders_seen(scan.folders);
    review->set_skipped(scan.skipped);
    review->set_limited(scan.index.limited);
}

namespace disk_review {
namespace {
// The GUI runs with the signed-in user's token. Do not trust environment
// variables, enumerate other profiles or fall back to the service scanner.
std::wstring currentHome() {
    DWORD session = 0;
    HANDLE token = nullptr;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    wchar_t path[1024]{};
    DWORD length = 1024;
    const bool ok = GetUserProfileDirectoryW(token, path, &length) != FALSE;
    CloseHandle(token);
    if (!ok || !path[0] || path[1] != L':' || path[2] != L'\\' || !path[3]) return {};
    std::wstring home(path);
    if (GetDriveTypeW(home.substr(0, 3).c_str()) != DRIVE_FIXED) return {};
    return home;
}
wchar_t systemLetter() {
    wchar_t windows[MAX_PATH]{};
    const DWORD n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (n < 3 || n >= MAX_PATH || windows[1] != L':') return 0;
    return upperDrive(windows[0]);
}

// Unmounted card readers and locked drives must not pop up a system dialog.
struct QuietDriveProbe {
    DWORD previous = 0;
    bool changed = SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, &previous) != FALSE;
    ~QuietDriveProbe() { if (changed) SetThreadErrorMode(previous, nullptr); }
};
} // namespace

Volume localVolume(wchar_t letter) {
    if (letter < L'A' || letter > L'Z') return {};
    QuietDriveProbe silent;
    const wchar_t root[] = {letter, L':', L'\\', 0};
    const UINT type = GetDriveTypeW(root);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) return {};
    // Reject SUBST and folder aliases. The root must identify a real volume.
    const wchar_t device[] = {letter, L':', 0};
    wchar_t target[1024]{}, mount[MAX_PATH]{}, label[MAX_PATH + 1]{};
    if (!QueryDosDeviceW(device, target, 1024) || _wcsnicmp(target, L"\\Device\\", 8) ||
        !GetVolumeNameForVolumeMountPointW(root, mount, MAX_PATH)) return {};
    DWORD serial = 0;
    ULARGE_INTEGER available{}, total{};
    if (!GetVolumeInformationW(mount, label, MAX_PATH + 1, &serial, nullptr, nullptr, nullptr, 0) ||
        !GetDiskFreeSpaceExW(mount, &available, &total, nullptr) || !total.QuadPart) return {};
    return {letter, available.QuadPart, total.QuadPart, label, mount, serial,
            letter == systemLetter(), type == DRIVE_REMOVABLE};
}
Volume systemVolume() {
    const auto volume = localVolume(systemLetter());
    return volume.canReview(true) ? volume : Volume{};
}
std::vector<Volume> localVolumes() {
    std::vector<Volume> volumes;
    const DWORD mask = GetLogicalDrives();
    for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
        if (!(mask & (1u << (letter - L'A')))) continue;
        auto volume = localVolume(letter);
        if (volume.canReview(false)) volumes.push_back(std::move(volume));
    }
    return volumes;
}

LocalReview reviewLocalDrive(const Volume& volume, const std::atomic_bool& stop, bool automatic) {
    LocalReview result;
    QuietDriveProbe silent;
    const auto home = currentHome();
    const auto current = localVolume(volume.letter);
    if (!volume.sameMedia(current) || !current.canReview(automatic) || home.empty()) {
        result.unavailable = true;
        return result;
    }
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    Scan scan(timestamp(now));
    scan.runLocal(current, home, stop, automatic);
    if (!stop.load()) {
        if (scan.root_failed && scan.index.results.empty()) {
            result.unavailable = true;
            return result;
        }
        result.skipped = scan.skipped;
        result.limited = scan.index.limited || scan.root_failed;
        result.take(scan.index.results);
    }
    return result;
}
} // namespace disk_review
} // namespace host
