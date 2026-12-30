// Aspia Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/threading/simple_thread.h"

#include <future>
#include <iostream>

int main()
{
    base::SimpleThread worker;
    int completed = 0;
    for (int i = 0; i < 512; ++i)
    {
        // Simulates an update check that fails immediately, before the
        // caller has been scheduled again. Reuse the same object each time.
        worker.start([&] { ++completed; });
        worker.join();
        if (completed != i + 1 || worker.isRunning())
        {
            std::cerr << "Short task did not finish exactly once\n";
            return 1;
        }
    }

    std::promise<void> stopping;
    auto signal = stopping.get_future();
    worker.start([&]
    {
        worker.stopSoon();
        stopping.set_value();
    });
    signal.wait();
    const bool stop_preserved = worker.isStopping();
    worker.join();
    if (!stop_preserved || worker.isStopping() || worker.isRunning())
    {
        std::cerr << "Lost early stop request or failed to reset after join\n";
        return 1;
    }
    return 0;
}
