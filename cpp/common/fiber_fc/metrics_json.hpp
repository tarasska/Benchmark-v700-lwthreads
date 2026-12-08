#pragma once
#include "executor.hpp"
#include "json/single_include/nlohmann/json.hpp"

namespace fiber_fc {
inline nlohmann::json histogram_json(const microbench::LatencyHistogram& h) {
    auto number = [](double value) -> nlohmann::json {
        return std::isfinite(value) ? nlohmann::json(value) : nlohmann::json(nullptr);
    };
    return {{"mean", number(h.mean())}, {"p95", number(h.percentile(95))},
            {"p99", number(h.percentile(99))}, {"count", h.count()},
            {"below_min_count", h.below_min()}, {"above_max_count", h.above_max()}};
}

inline nlohmann::json scheduler_json(const SchedulerStats& s) {
    return {{"client_ready_ns", histogram_json(s.client_ready)},
            {"background_ready_ns", histogram_json(s.background_ready)},
            {"service_ready_ns", histogram_json(s.service_ready)},
            {"successful_steals", s.steals}};
}

inline nlohmann::json executor_json(const ExecutorStats& s) {
    return {{"publication_to_execution_ns", histogram_json(s.publication_to_execution)},
            {"completion_to_return_ns", histogram_json(s.completion_to_return)},
            {"operations", s.operations}, {"batches", s.batches},
            {"shortened_batches", s.shortened_batches},
            {"mean_batch_size", s.batches ? nlohmann::json(double(s.operations) / s.batches) : nlohmann::json(nullptr)}};
}
} // namespace fiber_fc
