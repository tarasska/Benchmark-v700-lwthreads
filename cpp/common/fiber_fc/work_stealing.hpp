#pragma once

#include <boost/fiber/all.hpp>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>
#include "microbench/latency.h"
#include "microbench/periodic_balance.h"

namespace fiber_fc {

inline uint64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

enum class Role { Other, Client, Service, Background };
class WorkStealing;

// The running fiber changes role, donation and locality. The scheduler protects
// ready-list bookkeeping with the queue mutex; a queued fiber's key is immutable.
// Properties move with the context, including across a steal.
struct Properties : boost::fibers::fiber_properties {
    Role role = Role::Other;
    uint64_t inherited_since = 0;
    WorkStealing* owner = nullptr;
    bool keep_local = false;
    uint64_t ready_since = 0;
    Properties *ready_previous = nullptr, *ready_next = nullptr;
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
    std::vector<ReadyEntry> pinned;
    uint64_t sequence = 0;
    SchedulerStats stats;
    Properties *ready_first = nullptr, *ready_last = nullptr;

    // A separate FIFO measures actual ready time, independently of age priority.
    // The FIFO and both priority heaps are protected by mutex.
    void link_ready(Properties& p, uint64_t since) {
        p.ready_since = since;
        p.ready_previous = ready_last;
        p.ready_next = nullptr;
        if (ready_last) ready_last->ready_next = &p;
        else ready_first = &p;
        ready_last = &p;
    }
    void unlink_ready(Properties& p) {
        if (p.ready_previous) p.ready_previous->ready_next = p.ready_next;
        else ready_first = p.ready_next;
        if (p.ready_next) p.ready_next->ready_previous = p.ready_previous;
        else ready_last = p.ready_previous;
        p.ready_previous = p.ready_next = nullptr;
    }
};

// The queues outlive individual schedulers: shutdown cannot leave a dangling
// scheduler pointer in the stealing registry. There is no process-wide registry.
struct SchedulerGroup {
    std::vector<std::unique_ptr<ReadyQueue>> queues;
    const bool age_aware;
    const bool detailed_stats;
    std::atomic<uint64_t> measurement_start{0};
    std::barrier<> registration;

    SchedulerGroup(size_t carriers, bool age, bool detailed = true)
        : age_aware(age), detailed_stats(detailed), registration(carriers) {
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
    microbench::PeriodicBalance* balance_;

    size_t next_peer() noexcept {
        if (next_victim_ == id_) next_victim_ = (next_victim_ + 1) % group_->queues.size();
        const auto victim = next_victim_;
        next_victim_ = (next_victim_ + 1) % group_->queues.size();
        return victim;
    }

    boost::fibers::context* take(size_t index, bool steal, size_t minimum = 1) noexcept {
        auto& q = *group_->queues[index];
        std::lock_guard<std::mutex> lock(q.mutex);
        ReadyEntry entry{};
        if (!steal && !q.pinned.empty() &&
            (q.movable.empty() || q.pinned.front().key <= q.movable.front().key)) {
            entry = q.pinned.front();
            std::pop_heap(q.pinned.begin(), q.pinned.end(), Later{});
            q.pinned.pop_back();
        } else if (q.movable.size() >= minimum) {
            std::pop_heap(q.movable.begin(), q.movable.end(), Later{});
            entry = q.movable.back();
            q.movable.pop_back();
        } else {
            return nullptr;
        }
        auto& props = properties(entry.context);
        q.unlink_ready(props);
        const auto start = group_->measurement_start.load();
        if (start && entry.ready_since >= start) {
            if (group_->detailed_stats) {
                const auto wait = now_ns() - entry.ready_since;
                if (props.role == Role::Client) q.stats.client_ready.record(wait);
                if (props.role == Role::Background) q.stats.background_ready.record(wait);
                if (props.role == Role::Service) q.stats.service_ready.record(wait);
            }
            if (steal) ++q.stats.steals;
        }
        props.owner = this;
        props.set_algorithm(this);
        return entry.context;
    }

public:
    WorkStealing(std::shared_ptr<SchedulerGroup> group, size_t id, microbench::PeriodicBalance* balance = nullptr)
        : group_(std::move(group)), id_(id), next_victim_((id + 1) % group_->queues.size()),
          balance_(balance) {
        if (id_ >= group_->queues.size()) throw std::invalid_argument("invalid carrier ID");
        group_->registration.arrive_and_wait();
    }

    void awakened(boost::fibers::context* ctx, Properties& props) noexcept override {
        const bool pinned = ctx->is_context(boost::fibers::type::pinned_context);
        if (!pinned) ctx->detach();
        auto& q = *group_->queues[id_];
        std::lock_guard<std::mutex> lock(q.mutex);
        const auto now = now_ns();
        const auto key = group_->age_aware && !pinned && props.inherited_since
            ? std::min(now, props.inherited_since) : now;
        ReadyEntry entry{ctx, now, key, q.sequence++};
        q.link_ready(props, now);
        if (pinned || props.keep_local) {
            // Reuse capacity when a local service repeatedly yields. Its donated
            // priority can be older than that of already queued pinned contexts.
            q.pinned.push_back(entry);
            std::push_heap(q.pinned.begin(), q.pinned.end(), Later{});
        }
        else {
            q.movable.push_back(entry);
            std::push_heap(q.movable.begin(), q.movable.end(), Later{});
        }
    }

    boost::fibers::context* pick_next() noexcept override {
        boost::fibers::context* ctx = nullptr;
        if (balance_ && balance_->due() && group_->queues.size() > 1) {
            auto& local = *group_->queues[id_];
            size_t size;
            {
                std::lock_guard<std::mutex> lock(local.mutex);
                size = local.movable.size();
            }
            // Boost picks a successor before putting the yielding client back.
            if (!boost::fibers::context::active()->is_context(boost::fibers::type::pinned_context)) ++size;
            // Never hold both queue locks or move the pinned dispatcher.
            if (size) {
                ctx = take(next_peer(), true, size + 2);
                if (ctx) ++balance_->moves;
            }
        }
        if (!ctx) ctx = take(id_, false);
        for (size_t n = 1; !ctx && n < group_->queues.size(); ++n) {
            ctx = take(next_peer(), true);
        }
        if (ctx && !ctx->is_context(boost::fibers::type::pinned_context)) {
            if (balance_) balance_->dispatched();
            boost::fibers::context::active()->attach(ctx);
        }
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
        return q.ready_first ? now_ns() - q.ready_first->ready_since : 0;
    }
};

inline uint64_t oldest_local_wait_ns() noexcept {
    auto* p = current_properties();
    return p && p->owner ? p->owner->oldest_local_wait_ns() : 0;
}

} // namespace fiber_fc
