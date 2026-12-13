#include "trial.h"
#include "fiber_cpu_affinity.h"
#include "worker_progress.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <numeric>

namespace balance {
using nlohmann::json;

static void configure(Trial& t, const json& options) {
    t.scheduler = options.at("scheduler");
    t.period = options.at("period");
    t.initial = options.at("initial");
    t.added = options.at("added");
    t.warmup_ms = options.at("warmup_ms");
    t.before_ms = options.at("before_ms");
    t.after_ms = options.at("after_ms");
    t.window_ms = options.at("window_ms");
    const std::string placement = options.at("placement");
    t.spread = placement == "spread";
    const auto& ids = options.at("cpu_ids");
    if (!ids.is_array() || ids.size() < 2 || ids.size() > 2048)
        throw std::invalid_argument("expected 2..2048 CPU IDs");
    std::string cpus;
    for (auto& id : ids) cpus += (cpus.empty() ? "" : ",") + id.dump();
    using namespace microbench::fiber_affinity;
    t.cpus = select_cpus(cpus, ids.size(), allowed_cpus());
    if ((!t.spread && placement != "burst") || t.period < 0 || (t.scheduler == "balance") != (t.period > 0)
        || t.initial < t.carriers() || t.initial > 2048 || t.added < t.carriers() || t.added > 2048
        || t.total() > 2048 || t.initial % t.carriers() || t.added % t.carriers()
        || t.warmup_ms < 0 || t.warmup_ms > 3600000 || t.window_ms <= 0
        || t.before_ms <= 0 || t.before_ms > 3600000 || t.after_ms <= 0 || t.after_ms > 3600000
        || t.before_ms % t.window_ms || t.after_ms % t.window_ms || t.after_ms / t.window_ms < 4
        || t.windows() > 4096 || BENCH_YIELD_EVERY < 1)
        throw std::invalid_argument("invalid balance experiment configuration");
    t.balances.assign(t.carriers(), microbench::PeriodicBalance(t.period));
    t.clients.resize(t.total());
    for (int id = 0; id < t.total(); ++id) {
        auto& c = t.clients[id];
        c.trial = &t;
        c.id = id;
        c.samples.resize(t.windows());
        c.yield_latency.prepare();
    }
}

static double milliseconds(Clock::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

static json summarize(const Trial& t, std::vector<uint64_t> counts, int duration_ms) {
    const auto stats = microbench::summarize_worker_progress(counts, counts.size());
    const uint64_t sum = std::accumulate(counts.begin(), counts.end(), uint64_t{0});
    auto split = counts.begin() + t.carriers() - 1;
    std::nth_element(counts.begin(), split, counts.end(), std::greater<>());
    const uint64_t top = std::accumulate(counts.begin(), split, uint64_t{0});
    return {{"clients", counts.size()}, {"operations", sum},
            {"throughput_ops_s", sum * 1000.0 / duration_ms},
            {"jain", stats.jain_fairness}, {"zero_progress", stats.zero_progress_workers},
            {"top_w_minus_one_percent", sum ? json(100.0 * top / sum) : json(nullptr)}};
}

static json report(const Trial& t) {
    auto submitted = t.arrival;
    std::vector<int> producer_cpus;
    for (int i = 0; i < t.producers(); ++i) {
        if (t.clients[i].submitted == Clock::time_point{})
            throw std::runtime_error("a producer did not run during the arrival interval");
        submitted = std::max(submitted, t.clients[i].submitted);
        producer_cpus.push_back(t.clients[i].producer_cpu);
    }
    // New clients are created over a nonzero interval. Only compare windows
    // where the entire cohort was eligible, even if some made no progress.
    const int first_post = 1 + (submitted - t.start) / std::chrono::milliseconds(t.window_ms);
    if (first_post >= t.windows()) throw std::runtime_error("no full window after submission");
    std::vector<uint64_t> before(t.initial), after(t.total());
    json windows = json::array();
    for (int w = 0; w < t.windows(); ++w) {
        const bool pre = w * t.window_ms < t.before_ms;
        const bool transition = !pre && w < first_post;
        std::vector<uint64_t> counts(pre ? t.initial : t.total());
        std::vector<int> by_cpu(t.carriers());
        for (size_t id = 0; id < counts.size(); ++id) {
            const auto& sample = t.clients[id].samples[w];
            counts[id] = sample.operations;
            if (!transition) (pre ? before : after)[id] += sample.operations;
            if (sample.operations) {
                auto it = std::find(t.cpus.begin(), t.cpus.end(), sample.cpu);
                if (it == t.cpus.end()) throw std::runtime_error("client ran outside the requested CPU set");
                ++by_cpu[it - t.cpus.begin()];
            }
        }
        auto row = summarize(t, counts, t.window_ms);
        if (transition) {
            // Keep the throughput and placement samples, but fairness has no fixed denominator.
            row["jain"] = row["zero_progress"] = row["top_w_minus_one_percent"] = nullptr;
        }
        row["start_ms"] = w * t.window_ms;
        row["phase"] = pre ? "before" : transition ? "transition" : "after";
        row["clients_by_cpu"] = by_cpu;
        windows.push_back(std::move(row));
    }

    microbench::LatencyHistogram waits, first_run;
    first_run.prepare();
    uint64_t probes = 0, moves = 0;
    for (const auto& balance : t.balances) {
        probes += balance.probes;
        moves += balance.moves;
    }
    uint64_t checksum = 0;
    for (const auto& c : t.clients) {
        if (c.id >= t.initial) {
            if (c.created == Clock::time_point{} || c.first_run < c.created)
                throw std::runtime_error("missing or inconsistent client creation timestamps");
            first_run.record(std::chrono::duration_cast<std::chrono::nanoseconds>(c.first_run - c.created).count());
        }
        waits.merge(c.yield_latency);
        checksum ^= c.checksum;
    }
    const int after_ms = (t.windows() - first_post) * t.window_ms;
    return {{"runtime", runtime}, {"workload", workload}, {"bench_yield_every", BENCH_YIELD_EVERY},
            {"producer_cpus", producer_cpus}, {"submission_ms", milliseconds(submitted - t.arrival)},
            {"probes", probes}, {"proactive_moves", moves}, {"checksum", checksum},
            {"before", summarize(t, before, t.before_ms)}, {"after", summarize(t, after, after_ms)},
            {"after_operations_by_client", after}, {"windows", std::move(windows)},
            {"creation_to_first_run_ns", {{"count", first_run.count()}, {"mean", first_run.mean()},
                                           {"p95", first_run.percentile(95)}, {"p99", first_run.percentile(99)}}},
            {"external_yield_ns", {{"count", waits.count()}, {"mean", waits.mean()},
                                   {"p95", waits.percentile(95)}, {"p99", waits.percentile(99)}}}};
}
} // namespace balance

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("expected CONFIG.json RESULT.json");
    std::ifstream input(argv[1]);
    auto config = nlohmann::json::parse(input);
    balance::Trial trial;
    balance::configure(trial, config);
    trial.prepare_workload();
    trial.execute();
    auto result = balance::report(trial);
    result["config"] = config;
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(argv[2]);
    out << result << '\n';
    out.close();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "balance experiment failed: " << e.what() << '\n';
    return 1;
}
