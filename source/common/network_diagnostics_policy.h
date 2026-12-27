// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef COMMON_NETWORK_DIAGNOSTICS_POLICY_H
#define COMMON_NETWORK_DIAGNOSTICS_POLICY_H
#include <cstdint>
#include <string>
#include <string_view>
namespace common::network_diagnostics {
constexpr size_t kMaxRequestBytes = 8192;
constexpr size_t kMaxResponseBytes = 256 * 1024;
constexpr size_t kMaxServers = 32;
constexpr size_t kMaxCandidates = 32;
constexpr size_t kMaxAdapters = 32;
constexpr uint64_t kMaxLanBytes = 256ull * 1024 * 1024;
constexpr uint64_t kMaxInternetBytes = 32ull * 1024 * 1024;
constexpr uint32_t kTransferMilliseconds = 3000;
constexpr uint32_t kHelperSeconds = 75;

inline bool ipv4(std::string_view text, uint32_t* address) {
    if (!address || text.empty() || text.size() > 15) return false;
    uint32_t value = 0;
    size_t pos = 0;
    for (unsigned part = 0; part < 4; ++part) {
        const size_t start = pos;
        unsigned octet = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            octet = octet * 10 + unsigned(text[pos++] - '0');
            if (octet > 255 || pos - start > 3) return false;
        }
        if (pos == start || (pos - start > 1 && text[start] == '0')) return false;
        value = (value << 8) | octet;
        if (part < 3) { if (pos == text.size() || text[pos++] != '.') return false; }
    }
    if (pos != text.size()) return false;
    *address = value; return true;
}
inline bool unicast(uint32_t address) {
    const auto first = address >> 24;
    return first != 0 && first != 127 && first < 224 &&
        (address & 0xffff0000u) != 0xa9fe0000u && address != 0xffffffffu;
}
inline bool sameSubnet(uint32_t local, uint32_t remote, unsigned prefix) {
    if (!unicast(local) || !unicast(remote) || local == remote || prefix < 1 || prefix > 30) return false;
    const uint32_t mask = 0xffffffffu << (32 - prefix);
    const uint32_t host = remote & ~mask;
    return (local & mask) == (remote & mask) && host != 0 && host != ~mask;
}
inline bool serverName(std::string_view value) {
    if (value.empty() || value.size() > 255 || value.front() == '.' || value.back() == '.') return false;
    for (unsigned char c : value)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) return false;
    return value.find("..") == std::string_view::npos;
}
struct Share { std::string server, name, unc; };
inline bool uncShare(std::string_view input, Share* result) {
    if (!result || input.size() < 5 || input.size() > 1024 || input.substr(0, 2) != "\\\\") return false;
    if (input.back() == '\\') input.remove_suffix(1);
    const auto slash = input.find('\\', 2);
    if (slash == std::string_view::npos || !serverName(input.substr(2, slash - 2))) return false;
    const auto name = input.substr(slash + 1);
    if (name.empty() || name.size() > 255 || name == "." || name == ".." ||
        name.front() == ' ' || name.back() == ' ' || name.back() == '.' || name.back() == '$') return false;
    for (unsigned char c : name)
        if (c < 32 || c == 127 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
    result->server = std::string(input.substr(2, slash - 2));
    result->name = std::string(name); result->unc = std::string(input); return true;
}
} // namespace common::network_diagnostics
#endif
