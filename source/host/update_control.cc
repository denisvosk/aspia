// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/update_control.h"
#include "base/task_runner.h"
namespace host {
UpdateControl& UpdateControl::instance() { static UpdateControl control; return control; }
void UpdateControl::attach(std::shared_ptr<base::TaskRunner> runner,
    std::weak_ptr<int> lifetime, Handler handler) {
    std::lock_guard lock(mutex_);
    runner_ = std::move(runner); lifetime_ = std::move(lifetime); handler_ = std::move(handler);
}
void UpdateControl::detach() {
    std::lock_guard lock(mutex_);
    runner_.reset(); lifetime_.reset(); handler_ = {};
}
void UpdateControl::request(Request request, std::shared_ptr<base::TaskRunner> reply_runner,
    Callback callback) {
    std::shared_ptr<base::TaskRunner> runner;
    std::weak_ptr<int> lifetime;
    Handler handler;
    { std::lock_guard lock(mutex_); runner = runner_; lifetime = lifetime_; handler = handler_; }
    auto reply = [reply_runner, callback = std::move(callback)](Report report) mutable {
        reply_runner->postTask([callback = std::move(callback), report = std::move(report)]() mutable {
            if (callback) callback(std::move(report));
        });
    };
    if (!runner || !handler) { Report report; report.set_status(Report::UNAVAILABLE); reply(std::move(report)); return; }
    runner->postTask([lifetime, handler = std::move(handler), request = std::move(request), reply = std::move(reply)]() mutable {
        // Server invalidates its lifetime on this same runner before destruction.
        if (lifetime.expired()) { Report report; report.set_status(Report::UNAVAILABLE); reply(std::move(report)); return; }
        reply(handler(request));
    });
}
}
