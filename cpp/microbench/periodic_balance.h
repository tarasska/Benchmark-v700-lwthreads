#pragma once

#include <chrono>
#include <cstdint>

namespace microbench {

// One per carrier. The owner checks after N client dispatches, including when
// its own queue is nonempty. Neither warmup nor shutdown contributes counters.
struct alignas(64) PeriodicBalance {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start{}, stop{};
    uint64_t probes = 0, moves = 0;
    unsigned interval, remaining;

    explicit PeriodicBalance(unsigned every) : interval(every), remaining(every) {}

    void dispatched() {
        if (remaining) --remaining;
    }

    bool due() {
        if (!interval || remaining) return false;
        remaining = interval;
        const auto now = Clock::now();
        if (now < start || now >= stop) return false;
        ++probes;
        return true;
    }
};

} // namespace microbench
