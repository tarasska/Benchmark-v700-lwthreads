#pragma once

#include "container.hpp"
#include "mailbox.hpp"
#include "random_xoshiro256p.h"
#include "errors.h"
#include "record_manager.h"
#include <iostream>

// FIBER_FC_QUEUE is defined by the selected adapter.h.
template <typename K, typename V, class Reclaim = reclaimer_debra<K>,
          class Alloc = allocator_new<K>, class Pool = pool_none<K>>
class ds_adapter {
    std::conditional_t<FIBER_FC_MAILBOX, fiber_fc::MailboxContainer<K, FIBER_FC_QUEUE>,
                       fiber_fc::Container<K, FIBER_FC_QUEUE>> ds_;
public:
    ds_adapter(int clients, const K&, const K&, const V&, Random64*)
        : ds_(clients, {FIBER_FC_BATCH_SIZE, FIBER_FC_CHECK_EVERY,
               FIBER_FC_READY_WAIT_NS, FIBER_FC_ADAPTIVE != 0,
               FIBER_FC_DETAILED_STATS != 0, FIBER_FC_PIN_SERVICE != 0}) {}
    V getNoValue() { return nullptr; }
    void initThread(int) {}
    void deinitThread(int) {}
    void setCops(int, int) {}
    void warmupEnd() {}
    V insert(int, const K&, const V&) { setbench_error("not implemented"); }
    V insertIfAbsent(int, const K&, const V&) { setbench_error("not implemented"); }
    V erase(int, const K&) { setbench_error("not implemented"); }
    // Preserve the benchmark's existing value/allocation convention.
    V push(int tid, const K& key) { return std::make_unique<K>(ds_.push(tid, key)).get(); }
    V pop(int tid) {
        auto result = ds_.pop(tid);
        return result ? std::make_unique<K>(*result).get() : nullptr;
    }
    V find(int tid, const K& key) {
        auto result = ds_.find(tid, key);
        return result ? new K(*result) : nullptr;
    }
    bool contains(int tid, const K& key) { return ds_.find(tid, key).has_value(); }
    int rangeQuery(int, const K&, const K&, K*, V*) { setbench_error("not implemented"); }
    long long getPathsLength(int) { return 0; }
    int getHeight() { return 0; }
    void printSummary() {}
    bool validateStructure() { return true; }
    void printObjectSizes() { std::cout << "sizes: key=" << sizeof(K) << std::endl; }
    void begin_measurement() { ds_.begin_measurement(); }
    fiber_fc::ExecutorStats end_measurement() { return ds_.end_measurement(); }
    void shutdown() { ds_.close(); }
};
