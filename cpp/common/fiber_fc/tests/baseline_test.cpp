#include <algorithm>
#include <cassert>
#include <thread>
#include <vector>

int g_max_threads = 1;
#ifdef TEST_FC_QUEUE
#include "ds/mcs_queue_fc/queue.h"
using Container = mqueue<int>;
#else
#include "ds/treiber_stack_fc_opt/stack.h"
using Container = mstack<int>;
#endif

int main() {
    auto container = std::make_unique<Container>();
    assert(!container->pop(0));
    container->push(0, 17);
    container->push(0, 23);
    auto first = container->pop(0), second = container->pop(0);
    assert(first && second);
#ifdef TEST_FC_QUEUE
    assert(*first == 17 && *second == 23);
#else
    assert(*first == 23 && *second == 17);
#endif
    assert(!container->pop(0));
    g_max_threads = 8;
    constexpr int per_thread = 1000;
    std::vector<std::thread> threads;
    for (int i = 0; i < g_max_threads; ++i) threads.emplace_back([&, i] {
        for (int j = 0; j < per_thread; ++j) container->push(i, i * per_thread + j);
    });
    for (auto& t : threads) t.join();
    threads.clear();
    std::vector<std::vector<int>> results(g_max_threads);
    for (int i = 0; i < g_max_threads; ++i) threads.emplace_back([&, i] {
        for (int j = 0; j < per_thread; ++j) {
            auto value = container->pop(i);
            assert(value);
            results[i].push_back(*value);
        }
    });
    for (auto& t : threads) t.join();
    std::vector<int> sorted;
    for (auto& row : results) sorted.insert(sorted.end(), row.begin(), row.end());
    std::sort(sorted.begin(), sorted.end());
    for (int i = 0; i < g_max_threads * per_thread; ++i) assert(sorted[i] == i);
    assert(!container->pop(0));
}
