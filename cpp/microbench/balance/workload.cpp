#include "trial.h"
#include "periodic_yield.h"
#include <nasl/yield.hpp>
#include <memory>
#include <sched.h>

// All FC slots must already be addressable when the first new client runs.
// Keep the scan range constant across the arrival and across placements.
int g_max_threads;
int BENCH_CORES;
#if defined(BALANCE_mcs_queue_fc)
#include "ds/mcs_queue_fc/queue.h"
using Container = mqueue<int64_t>;
#elif defined(BALANCE_treiber_stack_fc_opt)
#include "ds/treiber_stack_fc_opt/stack.h"
using Container = mstack<int64_t>;
#elif defined(BALANCE_treiber_stack_lf)
#include "ds/treiber_stack_lf/stack.h"
using Container = balance::TreiberStack;
#elif defined(BALANCE_mcs_queue_lf)
#include "ds/mcs_queue_lf/queue.h"
using Container = mqueue<int64_t>;
#endif

namespace balance {
const char* const workload = WORKLOAD_NAME;
#ifndef BALANCE_compute
static std::unique_ptr<Container> collection;
#endif

void Trial::prepare_workload() {
    g_max_threads = total();
    BENCH_CORES = carriers();
#ifndef BALANCE_compute
#ifdef BALANCE_treiber_stack_lf
    collection = std::make_unique<Container>(total());
#else
    collection = std::make_unique<Container>();
#endif
    for (int i = 0; i < 1024; ++i) collection->push(0, i);
#endif
}

static inline void mix(uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
}

void Client::run() {
    const auto& t = *trial;
    while (!t.ready.load(std::memory_order_acquire)) {} // Released by the setup thread.
    auto now = first_run = Clock::now();
    auto next_window = t.start;
    const auto window = std::chrono::milliseconds(t.window_ms);
    int index = -1;
    bool producer = id < t.producers();
    uint64_t state = (id + 1) * 0x9e3779b97f4a7c15ULL;
    microbench::PeriodicYield<> external;
    while (now < t.stop) {
        if (producer && now >= t.arrival) {
            producer_cpu = sched_getcpu();
            for (int i = t.initial + id; i < t.total(); i += t.producers()) {
                trial->clients[i].created = Clock::now();
                t.spawn(i, id);
            }
            submitted = now = Clock::now();
            producer = false;
            continue;
        }
#ifdef BALANCE_compute
        for (int i = 0; i < 32; ++i) mix(state);
#else
        mix(state);
        auto result = (state & 1) ? collection->push(id, state >> 1) : collection->pop(id);
        if (result) checksum += static_cast<uint64_t>(*result);
#endif
        now = Clock::now();
        if (now >= t.stop) break;
        if (now >= next_window) {
            index = static_cast<int>((now - t.start) / window);
            samples[index].cpu = sched_getcpu();
            next_window = t.start + (index + 1) * window;
        }
        if (index >= 0) ++samples[index].operations;
        external.after_operation([&] {
            const auto begin = Clock::now();
            nasl::core::yield();
            now = Clock::now();
            if (begin >= t.arrival && now < t.stop)
                yield_latency.record(std::chrono::duration_cast<std::chrono::nanoseconds>(now - begin).count());
        });
    }
    checksum ^= state;
}
} // namespace balance
