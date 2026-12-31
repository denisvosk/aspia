// Aspia+ / SessionScope. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "host/remote_activity.h"
#include <cstdint>
namespace host::activity {
struct Result {Counts counts{};bool network=false,wts=false;};
Result observe();
// Two 4-bit values per byte, saturating at 15. No window names or identifiers.
std::uint64_t visibleWindows();
constexpr std::uint64_t knownWindows=std::uint64_t{1}<<40;
}
