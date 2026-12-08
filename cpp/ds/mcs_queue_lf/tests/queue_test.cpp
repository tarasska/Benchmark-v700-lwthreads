#include <cassert>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>
#include "../queue.h"

thread_local std::function<void()> yield_hook;
namespace nasl::core {
void yield() {
    if (yield_hook) yield_hook();
    else std::this_thread::yield();
}
}

struct TrackedKey {
    static int live;
    long value;
    TrackedKey(long value = 0) : value(value) { ++live; }
    TrackedKey(const TrackedKey& other) : value(other.value) { ++live; }
    ~TrackedKey() { --live; }
};
int TrackedKey::live = 0;

int main() {
    // Removed nodes must remain alive, then all nodes must be freed on destruction.
    {
        mqueue<TrackedKey> queue;
        for (int i = 0; i < 100; ++i) queue.push(0, i);
        for (int i = 0; i < 100; ++i) assert(queue.pop(0)->value == i);
        assert(queue.empty());
        assert(!queue.pop(0));
        assert(TrackedKey::live == 101);
        queue.push(0, 123); // Destruction also frees the live suffix.
    }
    assert(TrackedKey::live == 0);

    // Suspend find with a local pointer; drain that node before resuming it.
    {
        mqueue<long> queue;
        for (long i = 1; i <= 3; ++i) queue.push(0, i);
        bool drained = false;
        yield_hook = [&] {
            if (drained) return;
            drained = true;
            for (long i = 1; i <= 3; ++i) assert(*queue.pop(1) == i);
        };
        assert(queue.find(0, 999) == nullptr);
        yield_hook = {};
        assert(drained && queue.empty());
    }

    // Concurrent producers/consumers: verify no lost or duplicated values.
    constexpr int workers = 4, per_worker = 10000, total = workers * per_worker;
    mqueue<long> queue;
    std::vector<std::atomic<int>> seen(total);
    for (auto& value : seen) value.store(0);
    std::atomic<int> consumed{0};
    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < workers; ++t) {
        threads.emplace_back([&, t] {
            while (!start.load()) std::this_thread::yield();
            for (int i = 0; i < per_worker; ++i) queue.push(t, t * per_worker + i);
        });
        threads.emplace_back([&, t] {
            while (!start.load()) std::this_thread::yield();
            while (consumed.load() < total) {
                if (auto result = queue.pop(workers + t)) {
                    assert(*result >= 0 && *result < total);
                    assert(seen[*result].fetch_add(1) == 0);
                    consumed.fetch_add(1);
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }
    start.store(true);
    for (auto& thread : threads) thread.join();
    assert(consumed == total && queue.empty());
    for (const auto& value : seen) assert(value == 1);
    std::cout << "Queue retention, FIFO and concurrent delivery tests passed\n";
}
