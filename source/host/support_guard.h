// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/support_policy.h"
#include <functional>
#include <memory>
namespace host::support {
using namespace common::support;
State settings();
bool save(const Change& change, bool local, bool allow_console, bool flow=false);

class Guard final {
public:
    using Sink = std::function<void(const Event&)>;
    Guard();
    ~Guard();
    void poll(const Sink&);
    State status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
