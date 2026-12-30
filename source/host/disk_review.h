// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_DISK_REVIEW_H
#define HOST_DISK_REVIEW_H
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

namespace host::disk_review {
constexpr uint64_t MiB = 1024 * 1024;
enum class Kind { Duplicate, SimilarFolder, Large, Video, Photos, Archive, Installer, Old, Temp, Cache, SameSize, OldArchive };
enum class Match { Equal, Different, Unchecked };
struct Entry {
    std::wstring path;
    uint64_t bytes;
    int64_t modified;
    uint32_t count = 1;
};
inline bool extensionIn(const std::wstring& path, std::wstring_view list) {
    auto dot = path.rfind(L'.');
    if (dot == std::wstring::npos || path.size() - dot > 10) return false;
    auto ext = path.substr(dot);
    for (auto& ch : ext) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    return list.find(ext + L"|") != std::wstring_view::npos;
}
inline bool isPhoto(const Entry& f) {
    return extensionIn(f.path, L".jpg|.jpeg|.png|.heic|.heif|.webp|.dng|.tif|.tiff|.cr2|.nef|");
}
inline Kind category(const Entry& f, int64_t now) {
    if (extensionIn(f.path, L".mp4|.mov|.mkv|.avi|.3gp|.m4v|.webm|.wmv|.mts|.mpg|")) return Kind::Video;
    if (extensionIn(f.path, L".zip|.7z|.rar|.iso|.tar|.gz|.tgz|.bz2|.cab|")) return Kind::Archive;
    if (extensionIn(f.path, L".msi|.msix|.msu|.msp|.appx|")) return Kind::Installer;
    if (f.modified > 0 && now - f.modified > 3LL * 365 * 86400) return Kind::Old;
    return Kind::Large;
}

struct Folder {
    Entry entry;
    size_t first; // Contiguous range in the depth-first file list.
};
struct Group {
    Kind kind;
    std::vector<Entry> rows;
};
struct Index {
    std::vector<Entry> files;
    std::vector<Folder> folders;
    std::vector<Group> results;
    bool limited = false;

    void single(Kind kind, const Entry& entry) { results.push_back({kind, {entry}}); }

    // Only metadata matches. Compare relative paths and lengths including subdirectories.
    bool similar(const Folder& a, const Folder& b) const {
        for (size_t i = 0; i < a.entry.count; ++i) {
            const auto& x = files[a.first + i];
            const auto& y = files[b.first + i];
            if (x.bytes != y.bytes || x.path.compare(a.entry.path.size(), std::wstring::npos,
                    y.path, b.entry.path.size(), std::wstring::npos) != 0) return false;
        }
        return true;
    }

    void groupFolders() {
        std::sort(folders.begin(), folders.end(), [](const Folder& a, const Folder& b) {
            if (a.entry.bytes != b.entry.bytes) return a.entry.bytes > b.entry.bytes;
            return a.entry.path.size() < b.entry.path.size();
        });
        // Do not list the same copies once per nested directory.
        std::vector<bool> covered(files.size());
        std::map<std::pair<uint64_t, uint32_t>, std::vector<size_t>> candidates;
        for (size_t i = 0; i < folders.size(); ++i) {
            const auto& e = folders[i].entry;
            if (e.count && e.bytes >= 10 * MiB) candidates[{e.bytes, e.count}].push_back(i);
        }
        size_t comparisons = 0;
        for (auto it = candidates.rbegin(); it != candidates.rend(); ++it) {
            const auto& ids = it->second;
            for (size_t i = 0; i < ids.size(); ++i) {
                const Folder& a = folders[ids[i]];
                if (covered[a.first]) continue;
                Group g{Kind::SimilarFolder, {}};
                for (size_t j = i + 1; j < ids.size(); ++j) {
                    const Folder& b = folders[ids[j]];
                    // Nested single-child wrappers may have equal size and file count.
                    if (covered[b.first] || a.first == b.first) continue;
                    comparisons += a.entry.count;
                    if (comparisons > 1000000) { limited = true; return; }
                    if (!similar(a, b)) continue;
                    if (g.rows.empty()) {
                        g.rows.push_back(a.entry);
                        std::fill_n(covered.begin() + a.first, a.entry.count, true);
                    }
                    g.rows.push_back(b.entry);
                    std::fill_n(covered.begin() + b.first, b.entry.count, true);
                }
                if (!g.rows.empty()) results.push_back(std::move(g));
            }
        }
    }

    template<typename Compare>
    void groupFiles(Compare compare) {
        std::map<uint64_t, std::vector<size_t>, std::greater<uint64_t>> by_size;
        for (size_t i = 0; i < files.size(); ++i)
            if (files[i].bytes >= 10 * MiB) by_size[files[i].bytes].push_back(i);
        for (auto& pair : by_size) {
            auto& ids = pair.second;
            if (ids.size() < 2) continue;
            bool incomplete = ids.size() > 32;
            std::vector<Group> classes;
            if (!incomplete) {
                for (const auto i : ids) {
                    const auto& f = files[i];
                    bool placed = false;
                    for (auto& g : classes) {
                        auto match = compare(g.rows.front(), f);
                        if (match == Match::Unchecked) { incomplete = true; break; }
                        if (match == Match::Equal) { g.rows.push_back(f); placed = true; break; }
                    }
                    if (incomplete) break;
                    if (!placed) classes.push_back({Kind::Duplicate, {f}});
                }
            }
            if (incomplete) {
                limited = true;
                Group g{Kind::SameSize, {}};
                for (auto i : ids) g.rows.push_back(files[i]);
                results.push_back(std::move(g));
            } else {
                for (auto& g : classes)
                    if (g.rows.size() > 1) results.push_back(std::move(g));
            }
        }
    }
};
}
#endif
