#include "microbench/periodic_balance.h"
#include <cassert>

int main() {
    using microbench::PeriodicBalance;
    using Clock = PeriodicBalance::Clock;
    PeriodicBalance off(0);
    off.stop = Clock::time_point::max();
    off.dispatched();
    assert(!off.due());

    PeriodicBalance on(2);
    on.start = on.stop = Clock::time_point::max();
    on.dispatched();
    on.dispatched();
    assert(!on.due()); // warmup
    on.start = Clock::time_point{};
    for (int i = 0; i < 3; ++i) {
        on.dispatched();
        assert(!on.due());
        assert(!on.due()); // idle polls are not dispatches
        on.dispatched();
        assert(on.due());
        assert(!on.due());
    }
    on.stop = Clock::now();
    on.dispatched();
    on.dispatched();
    assert(!on.due()); // draining
    assert(on.probes == 3);
}
