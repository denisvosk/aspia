// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/diagnostic_policy.h"
#include <iostream>
#include <limits>
int main() {
    using namespace common::diagnostics;
    int failures = 0;
    auto check = [&](bool value, const char* name) {
        if (!value) { std::cerr << name << '\n'; ++failures; }
    };
    check(!canRead(1, 31), "Existing desktop users must not acquire diagnostic permission");
    check(!canRead(2, 31), "Disabled diagnostic user must be denied");
    check(!canRead(3, 1), "Desktop management is not system information permission");
    check(canRead(3, 8), "Enabled diagnostic reader with system-information permission");
    check(!canRead(0, 0), "Unknown and one-time account defaults");
    check(days(0) == 7 && days(9999) == 35, "Bound the history window");
    check(limit(std::numeric_limits<uint32_t>::max()) == 100, "Bound adversarial page size");
    check(channelModule(5) == 0 && channelModule(0xffffffff) == 0, "No arbitrary event channels");
    check(advice("OtherProvider", 41) == Advice::None, "IDs cannot be interpreted without a provider");
    check(advice("Microsoft-Windows-Kernel-Power", 41) == Advice::UnexpectedShutdown, "Power event is not a root cause");
    check(advice("Microsoft-Windows-Windows Defender", 1117) == Advice::ThreatAction, "An action event is not proof of successful remediation");
    check(advice("Microsoft-Windows-Windows Defender", 1118) == Advice::ThreatActionFailed, "Keep failed remediation distinct");
    if (!failures) std::cout << "Diagnostic authorization, bounds and provider-scoped rules: passed\n";
    return failures ? 1 : 0;
}
