// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef BASE_DESKTOP_HUNTER_TAGS_H
#define BASE_DESKTOP_HUNTER_TAGS_H
// Public diagnostic markers in an isolated test build. Not authentication.
// No user, session or key data. Same marker width on Win32 and Win64.
namespace hunter_tags {
inline constexpr unsigned int kDesktop = 0x41535031u;
inline constexpr unsigned int kWake = 0x41535731u;
inline constexpr wchar_t kAgentPrefix[] = L"Local\\Aspia.Hunter.Desktop.v1.";
} // namespace hunter_tags
#endif
