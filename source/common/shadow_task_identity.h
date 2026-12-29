// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_SHADOW_TASK_IDENTITY_H
#define COMMON_SHADOW_TASK_IDENTITY_H
#include <string>
#include <string_view>
namespace common::shadow_copies {
inline constexpr wchar_t kTaskDescription[] = L"Aspia daily volume shadow copy. Disabling preserves existing copies.";
inline std::wstring taskPath(const std::wstring& guid) { return L"\\Aspia\\ShadowCopies\\" + guid; }
// guid comes from the enumerated volume or a validated, canonical request.
inline bool taskIdentity(const std::wstring& guid, std::wstring_view actual, std::wstring_view uri,
                         std::wstring_view author, std::wstring_view description) {
    if (guid.size() != 38 || guid.front() != L'{' || guid.back() != L'}' ||
        author != L"Aspia+" || description != kTaskDescription) return false;
    const auto path = taskPath(guid);
    return actual == path && (uri == path || uri == L"aspia://shadow-copies/v1/" + guid.substr(1, 36));
}
inline bool dailyTime(std::string_view boundary, unsigned* hour, unsigned* minute) {
    // The same local time can be serialized with fractional seconds.
    // Reject timezone offsets, non-zero fractions and other dates.
    if (boundary.size() >= 21 && boundary.size() <= 27 && boundary[19] == '.' &&
        boundary.find_first_not_of('0', 20) == std::string_view::npos)
        boundary = boundary.substr(0, 19);
    if (!hour || !minute || boundary.size() != 19 || boundary.substr(0, 11) != "2000-01-01T" ||
        boundary[13] != ':' || boundary.substr(16) != ":00") return false;
    for (const int index : {11,12,14,15}) if (boundary[index] < '0' || boundary[index] > '9') return false;
    const auto h = static_cast<unsigned>((boundary[11] - '0') * 10 + boundary[12] - '0');
    const auto m = static_cast<unsigned>((boundary[14] - '0') * 10 + boundary[15] - '0');
    if (h > 23 || m > 59) return false;
    *hour = h; *minute = m; return true;
}
}
#endif
