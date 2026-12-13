#pragma once

#include "latency.h"
#include "periodic_balance.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace balance {

using Clock = std::chrono::steady_clock;

struct Trial;

// Written only by the logical client. One carrier sample per nonempty window.
struct Sample {
    uint64_t operations = 0;
    int cpu = -1;
};

struct alignas(128) Client {
    Trial* trial;
    int id;
    std::vector<Sample> samples;
    microbench::LatencyHistogram yield_latency;
    Clock::time_point created{}, first_run{}, submitted{};
    int producer_cpu = -1;
    uint64_t checksum = 0;

    void run();
};

struct Trial {
    std::string scheduler;
    std::vector<uint32_t> cpus;
    int initial, added, warmup_ms, before_ms, after_ms, window_ms, period;
    bool spread;
    std::vector<Client> clients;
    std::function<void(int, int)> spawn;
    std::atomic<bool> ready{false};
    Clock::time_point start, arrival, stop;
    std::vector<microbench::PeriodicBalance> balances;

    int carriers() const { return static_cast<int>(cpus.size()); }
    int producers() const { return spread ? carriers() : 1; }
    int total() const { return initial + added; }
    int windows() const { return (before_ms + after_ms) / window_ms; }
    void release() {
        start = Clock::now() + std::chrono::milliseconds(warmup_ms);
        arrival = start + std::chrono::milliseconds(before_ms);
        stop = arrival + std::chrono::milliseconds(after_ms);
        for (auto& balance : balances) {
            balance.start = start;
            balance.stop = stop;
        }
        ready.store(true, std::memory_order_release);
    }

    void execute(); // One implementation per runtime.
    void prepare_workload();
};

extern const char* const workload;
extern const char* const runtime;
} // namespace balance
