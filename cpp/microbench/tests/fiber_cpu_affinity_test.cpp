#include "microbench/fiber_cpu_affinity.h"
#include <cassert>
#include <iostream>

using microbench::fiber_affinity::select_cpus;

int main() {
    std::vector<uint32_t> allowed(32);
    std::iota(allowed.begin(), allowed.end(), 0);
    const auto selected = select_cpus("16-31", 16, allowed);
    assert(selected.size() == 16 && selected.front() == 16 && selected.back() == 31);
    assert((select_cpus("31, 16-18", 4, allowed) == std::vector<uint32_t>{31, 16, 17, 18}));
    assert((select_cpus("", 4, allowed) == std::vector<uint32_t>{0, 1, 2, 3}));
    assert((select_cpus("31", 1, allowed) == std::vector<uint32_t>{31}));
    for (const auto& invalid : {"16-19", "16-31,16", "16,16", "31-16", "16,", ",16",
                               "-1", "+1", "a", "16--17", "16-2147483647", "9999999999999", "32,33"}) {
        bool rejected = false;
        try { select_cpus(invalid, 2, allowed); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
    }
    bool rejected = false;
    try { select_cpus("0,1", 2, {16, 17}); }
    catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
#ifdef __linux__
    const auto available = microbench::fiber_affinity::allowed_cpus();
    assert(!available.empty());
    assert(select_cpus(std::to_string(available.back()), 1, available).front() == available.back());
#endif
    std::cout << "Fiber CPU selection tests passed\n";
}
