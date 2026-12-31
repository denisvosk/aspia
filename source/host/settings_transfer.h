// Aspia+ / GPL-3.0-or-later
#pragma once
#include <string>
#include <charconv>
namespace host::transfer {
inline constexpr char marker[] = "AspiaDiagnosticProfile";
inline constexpr const char* keys[] = {
    "DiagnosticModules", "DiagnosticPolicyVersion", "DiagnosticDiskPercent",
    "DiagnosticShadowDays", "AutomaticCleanupEnabled", "TrafficSplitEnabled",
    "TrafficToolsEnabled", "TrafficCatalogEnabled", "RemoteJournalEnabled"
};
inline bool valid(const std::string& k, const std::string& v) {
    if (k == "DiagnosticPolicyVersion") return v == "1";
    if (k == "DiagnosticModules" || k == "DiagnosticDiskPercent" || k == "DiagnosticShadowDays") {
        unsigned number = 0;
        const auto end = v.data()+v.size();
        const auto parsed = std::from_chars(v.data(), end, number);
        if (parsed.ec != std::errc() || parsed.ptr != end) return false;
        if (k == "DiagnosticModules") return number <= 127;
        return number >= 1 && number <= (k == "DiagnosticDiskPercent" ? 50u : 35u);
    }
    return v == "true" || v == "false" || v == "1" || v == "0";
}
template<class Map> bool merge(Map& destination, const Map& source) {
    const auto tag = source.find(marker);
    if (tag != source.end()) {
        // Only versioned, complete profiles are portable. In particular a missing
        // or damaged profile must never be treated as a full account restore.
        if (tag->second != "1" || source.size() != sizeof(keys)/sizeof(*keys)+1) return false;
        for (auto k : keys)
            if (!source.count(k) || !valid(k,source.at(k))) return false;
        for (auto k : keys) destination[k] = source.at(k);
        return true;
    }
    // A legacy backup must include an actual Host setting. Reject partial profiles.
    bool host = source.count("TcpPort") || source.count("RouterEnabled") ||
                source.count("OneTimePassword") || source.count("RouterAddress");
    for (const auto& item : source) {
        if (item.first.find("Users/") == 0) host = true;
        if (item.first.empty() || item.first.find_first_not_of("/ \t\r\n") == std::string::npos ||
            item.first.find('\0') != std::string::npos) return false;
    }
    if (!host) return false;
    Map restored = source;
    for (auto k : keys) {
        if (source.count(k) && !valid(k,source.at(k))) return false;
        if (!source.count(k) && destination.count(k)) restored[k] = destination.at(k);
    }
    if (!source.count("DiagnosticPolicyVersion") && destination.count("DiagnosticModules"))
        restored["DiagnosticModules"] = destination.at("DiagnosticModules");
    destination.swap(restored);
    return true;
}
template<class Map> Map profile(const Map& effective) {
    Map out;
    out[marker] = "1";
    for (auto k : keys) out[k] = effective.at(k);
    return out;
}
} // namespace host::transfer
