#pragma once

#include <boost/fiber/all.hpp>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>
#include "microbench/latency.h"

namespace fiber_fc {

inline uint64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

enum class Role { Other, Client, Service, Background };
class WorkStealing;

// Only the running fiber changes these fields. A queued fiber's key is immutable.
// The properties move with the context, including across a steal.
struct Properties : boost::fibers::fiber_properties {
    Role role = Role::Other;
    uint64_t inherited_since = 0;
    WorkStealing* owner = nullptr;
    explicit Properties(boost::fibers::context* ctx) : fiber_properties(ctx) {}
};

inline Properties* current_properties() noexcept {
    return dynamic_cast<Properties*>(boost::fibers::context::active()->get_properties());
}

inline void set_role(Role role) noexcept {
    if (auto* p = current_properties()) p->role = role;
}

class InheritAge {
    Properties* properties_ = current_properties();
    uint64_t previous_ = properties_ ? properties_->inherited_since : 0;
public:
    explicit InheritAge(uint64_t since) {
        if (properties_ && since) properties_->inherited_since = previous_ ? std::min(previous_, since) : since;
    }
    ~InheritAge() { if (properties_) properties_->inherited_since = previous_; }
};

struct SchedulerStats {
    microbench::LatencyHistogram client_ready, background_ready, service_ready;
    uint64_t steals = 0;
    SchedulerStats() { client_ready.prepare(); background_ready.prepare(); service_ready.prepare(); }
    void merge(const SchedulerStats& other) {
        client_ready.merge(other.client_ready);
        background_ready.merge(other.background_ready);
        service_ready.merge(other.service_ready);
        steals += other.steals;
    }
};

struct ReadyEntry {
    boost::fibers::context* context;
    uint64_t ready_since;
    uint64_t key;
    uint64_t sequence;
};

struct Later {
    bool operator()(const ReadyEntry& a, const ReadyEntry& b) const noexcept {
        return a.key != b.key ? a.key > b.key : a.sequence > b.sequence;
    }
};

struct ReadyQueue {
    mutable std::mutex mutex;
    std::vector<ReadyEntry> movable;
    std::deque<ReadyEntry> pinned;
    uint64_t sequence = 0;
    SchedulerStats stats;
};

// The queues outlive individual schedulers: shutdown cannot leave a dangling
// scheduler pointer in the stealing registry. There is no process-wide registry.
struct SchedulerGroup {
    std::vector<std::unique_ptr<ReadyQueue>> queues;
    const bool age_aware;
    std::atomic<uint64_t> measurement_start{0};
    std::barrier<> registration;

    SchedulerGroup(size_t carriers, bool age) : age_aware(age), registration(carriers) {
        if (!carriers) throw std::invalid_argument("at least one carrier is required");
        for (size_t i = 0; i < carriers; ++i) queues.emplace_back(new ReadyQueue);
    }

    void begin_measurement() {
        measurement_start.store(0);
        for (auto& q : queues) {
            std::lock_guard<std::mutex> lock(q->mutex);
            q->stats = SchedulerStats{};
        }
        measurement_start.store(now_ns());
    }

    SchedulerStats end_measurement() {
        measurement_start.store(0);
        SchedulerStats result;
        for (auto& q : queues) {
            std::lock_guard<std::mutex> lock(q->mutex);
            result.merge(q->stats);
        }
        return result;
    }
};

class WorkStealing : public boost::fibers::algo::algorithm_with_properties<Properties> {
    std::shared_ptr<SchedulerGroup> group_;
    const size_t id_;
    size_t next_victim_;

    boost::fibers::context* take(size_t index, bool steal) noexcept {
        auto& q = *group_->queues[index];
        std::lock_guard<std::mutex> lock(q.mutex);
        ReadyEntry entry{};
        if (!steal && !q.pinned.empty() &&
            (q.movable.empty() || q.pinned.front().key <= q.movable.front().key)) {
            entry = q.pinned.front();
            q.pinned.pop_front();
        } else if (!q.movable.empty()) {
            std::pop_heap(q.movable.begin(), q.movable.end(), Later{});
            entry = q.movable.back();
            q.movable.pop_back();
        } else {
            return nullptr;
        }
        auto& props = properties(entry.context);
        const auto start = group_->measurement_start.load();
        if (start && entry.ready_since >= start) {
            const auto wait = now_ns() - entry.ready_since;
            if (props.role == Role::Client) q.stats.client_ready.record(wait);
            if (props.role == Role::Background) q.stats.background_ready.record(wait);
            if (props.role == Role::Service) q.stats.service_ready.record(wait);
            if (steal) ++q.stats.steals;
        }
        props.owner = this;
        props.set_algorithm(this);
        return entry.context;
    }

public:
    WorkStealing(std::shared_ptr<SchedulerGroup> group, size_t id)
        : group_(std::move(group)), id_(id), next_victim_((id + 1) % group_->queues.size()) {
        if (id_ >= group_->queues.size()) throw std::invalid_argument("invalid carrier ID");
        group_->registration.arrive_and_wait();
    }

    void awakened(boost::fibers::context* ctx, Properties& props) noexcept override {
        const auto now = now_ns();
        const bool pinned = ctx->is_context(boost::fibers::type::pinned_context);
        if (!pinned) ctx->detach();
        auto& q = *group_->queues[id_];
        std::lock_guard<std::mutex> lock(q.mutex);
        const auto key = group_->age_aware && !pinned && props.inherited_since
            ? std::min(now, props.inherited_since) : now;
        ReadyEntry entry{ctx, now, key, q.sequence++};
        if (pinned) q.pinned.push_back(entry);
        else {
            q.movable.push_back(entry);
            std::push_heap(q.movable.begin(), q.movable.end(), Later{});
        }
    }

    boost::fibers::context* pick_next() noexcept override {
        auto* ctx = take(id_, false);
        for (size_t n = 1; !ctx && n < group_->queues.size(); ++n) {
            if (next_victim_ == id_) next_victim_ = (next_victim_ + 1) % group_->queues.size();
            const auto victim = next_victim_;
            next_victim_ = (next_victim_ + 1) % group_->queues.size();
            ctx = take(victim, true);
        }
        if (ctx && !ctx->is_context(boost::fibers::type::pinned_context))
            boost::fibers::context::active()->attach(ctx);
        return ctx;
    }

    bool has_ready_fibers() const noexcept override {
        auto& q = *group_->queues[id_];
        std::lock_guard<std::mutex> lock(q.mutex);
        return !q.movable.empty() || !q.pinned.empty();
    }

    // Match native work_stealing's default polling mode. Sleeping carriers would
    // additionally require notifications for work published on other carriers.
    void suspend_until(std::chrono::steady_clock::time_point const&) noexcept override {}
    void notify() noexcept override {}

    uint64_t oldest_local_wait_ns() const noexcept {
        auto& q = *group_->queues[id_];
        std::lock_guard<std::mutex> lock(q.mutex);
        return q.movable.empty() ? 0 : now_ns() - q.movable.front().key;
    }
};

inline uint64_t oldest_local_wait_ns() noexcept {
    auto* p = current_properties();
    return p && p->owner ? p->owner->oldest_local_wait_ns() : 0;
}

} // namespace fiber_fc
