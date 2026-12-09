#pragma once

#include "executor.hpp"
#include <algorithm>
#include <deque>
#include <optional>
#include <vector>

namespace fiber_fc {

// Queue=false uses the same vector as the selected FC stack baseline;
// Queue=true uses the same deque as the FC queue baseline.
template<class K, bool Queue>
class Container {
    using Storage = std::conditional_t<Queue, std::deque<K>, std::vector<K>>;
    Storage values_;
    Executor executor_; // destroyed first, while values_ is still alive
public:
    explicit Container(BatchPolicy policy = {}) : executor_(policy) {}
    Container(size_t, BatchPolicy policy) : Container(policy) {}
    K push(K key) {
        return executor_.invoke([this, key] { values_.push_back(key); return key; });
    }
    std::optional<K> pop() {
        return executor_.invoke([this]() -> std::optional<K> {
            if (values_.empty()) return std::nullopt;
            if constexpr (Queue) {
                K value = values_.front();
                values_.pop_front();
                return value;
            } else {
                K value = values_.back();
                values_.pop_back();
                return value;
            }
        });
    }
    std::optional<K> find(K key) {
        return executor_.invoke([this, key]() -> std::optional<K> {
            auto it = std::find(values_.begin(), values_.end(), key);
            return it == values_.end() ? std::nullopt : std::optional<K>(*it);
        });
    }
    K push(size_t, K key) { return push(key); }
    std::optional<K> pop(size_t) { return pop(); }
    std::optional<K> find(size_t, K key) { return find(key); }
    void close() { executor_.close(); }
    void begin_measurement() { executor_.begin_measurement(); }
    ExecutorStats end_measurement() { return executor_.end_measurement(); }
};

} // namespace fiber_fc
