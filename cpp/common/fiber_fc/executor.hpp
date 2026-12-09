#pragma once

#include "work_stealing.hpp"
#include <deque>
#include <exception>
#include <functional>
#include <type_traits>
#include <utility>

namespace fiber_fc {

struct BatchPolicy {
    size_t max_operations = 32;
    size_t check_every = 4;
    uint64_t ready_wait_ns = 50000;
    bool adaptive = false;
    bool detailed_stats = true;
    bool pin_service = false;
};

struct ExecutorStats {
    microbench::LatencyHistogram publication_to_execution, completion_to_return;
    uint64_t operations = 0, batches = 0, shortened_batches = 0;
    ExecutorStats() { publication_to_execution.prepare(); completion_to_return.prepare(); }
};

struct SharedExecutorStats {
    std::mutex mutex;
    ExecutorStats values;
    std::atomic<uint64_t> epoch{0};
    bool detailed = true;
};

struct ExecutorIdentity {};
// Fiber-local, including with the native scheduler and after migration. Tokens
// stay alive in futures; unlike context addresses they cannot be recycled early.
inline boost::fibers::fiber_specific_ptr<ExecutorIdentity> active_executor([](ExecutorIdentity*) {});

struct ActionTiming {
    uint64_t published = 0, completed = 0, epoch = 0;
    std::shared_ptr<ExecutorIdentity> executor;
    std::shared_ptr<SharedExecutorStats> stats;
};

// Futures can outlive the executor. No raw pointer to the marker is retained.
template<class R>
class ActionFuture {
    boost::fibers::future<R> result_;
    std::shared_ptr<ActionTiming> timing_;

    void check_wait() const {
        if (!result_.valid()) throw std::logic_error("wait on an invalid action future");
        if (active_executor.get() == timing_->executor.get())
            throw std::logic_error("an action cannot wait for its own executor");
    }

public:
    ActionFuture(boost::fibers::future<R> result, std::shared_ptr<ActionTiming> timing)
        : result_(std::move(result)), timing_(std::move(timing)) {}
    ActionFuture(ActionFuture&&) = default;
    ActionFuture& operator=(ActionFuture&&) = default;
    bool valid() const noexcept { return result_.valid(); }
    void wait() const {
        check_wait();
        InheritAge age(timing_->published);
        result_.wait();
    }
    R get() {
        check_wait();
        InheritAge age(timing_->published);
        result_.wait(); // acquire completion before reading its timestamp
        struct RecordReturn {
            ActionTiming& timing;
            ~RecordReturn() {
                auto& stats = *timing.stats;
                if (!stats.detailed) return;
                std::lock_guard<std::mutex> lock(stats.mutex);
                if (timing.epoch && timing.epoch == stats.epoch.load())
                    stats.values.completion_to_return.record(now_ns() - timing.completed);
            }
        } record{*timing_};
        return result_.get(); // also propagates callable exceptions
    }
};

// An instance is the marker for one serial resource. Publication under mutex_
// defines FIFO order, including concurrent submitters. Only service_ runs actions.
// Actions must be short and must not block waiting for this executor (or form a
// dependency cycle with another executor). Captured references must stay alive.
class Executor {
    struct Action {
        std::shared_ptr<ActionTiming> timing;
        explicit Action(std::shared_ptr<ActionTiming> t) : timing(std::move(t)) {}
        virtual ~Action() = default;
        virtual void execute() noexcept = 0;
    };

    template<class F, class R>
    struct TypedAction : Action {
        F function;
        boost::fibers::promise<R> promise;
        TypedAction(F function, std::shared_ptr<ActionTiming> timing)
            : Action(std::move(timing)), function(std::move(function)) {}
        void execute() noexcept override {
            try {
                if constexpr (std::is_void_v<R>) {
                    std::invoke(function);
                    if (this->timing->stats->detailed) this->timing->completed = now_ns();
                    promise.set_value();
                } else {
                    decltype(auto) value = std::invoke(function);
                    if (this->timing->stats->detailed) this->timing->completed = now_ns();
                    promise.set_value(std::forward<decltype(value)>(value));
                }
            } catch (...) {
                if (this->timing->stats->detailed) this->timing->completed = now_ns();
                promise.set_exception(std::current_exception());
            }
        }
    };

    const BatchPolicy policy_;
    std::mutex mutex_;
    boost::fibers::condition_variable_any available_;
    boost::fibers::condition_variable_any idle_;
    std::deque<std::unique_ptr<Action>> pending_;
    bool closing_ = false;
    bool processing_ = false;
    boost::fibers::mutex close_mutex_;
    std::shared_ptr<SharedExecutorStats> stats_ = std::make_shared<SharedExecutorStats>();
    uint64_t next_epoch_ = 0;
    std::shared_ptr<ExecutorIdentity> identity_ = std::make_shared<ExecutorIdentity>();
    boost::fibers::fiber service_;

    void serve() {
        active_executor.reset(identity_.get());
        set_role(Role::Service);
        for (;;) {
            size_t count = 0;
            bool shortened = false;
            uint64_t batch_epoch = 0;
            while (count < policy_.max_operations) {
                std::unique_ptr<Action> action;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    if (!count) available_.wait(lock, [&] { return closing_ || !pending_.empty(); });
                    if (pending_.empty()) {
                        if (!count && closing_) {
                            active_executor.release();
                            return;
                        }
                        break;
                    }
                    action = std::move(pending_.front());
                    pending_.pop_front();
                    processing_ = true;
                }
                batch_epoch = action->timing->epoch;
                {
                    std::lock_guard<std::mutex> lock(stats_->mutex);
                    if (batch_epoch && batch_epoch == stats_->epoch.load()) {
                        if (policy_.detailed_stats)
                            stats_->values.publication_to_execution.record(now_ns() - action->timing->published);
                        ++stats_->values.operations;
                    }
                }
                action->execute();
                ++count;
                if (policy_.adaptive && count < policy_.max_operations &&
                    count % policy_.check_every == 0 && oldest_local_wait_ns() >= policy_.ready_wait_ns) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    shortened = !pending_.empty();
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> lock(stats_->mutex);
                if (count && batch_epoch && batch_epoch == stats_->epoch.load()) {
                    ++stats_->values.batches;
                    if (shortened) ++stats_->values.shortened_batches;
                }
            }
            uint64_t oldest = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!pending_.empty()) oldest = pending_.front()->timing->published;
                processing_ = false;
            }
            idle_.notify_all();
            // Donation is bounded by one batch. It is recomputed from the next
            // outstanding action, and survives migration along with properties.
            InheritAge age(oldest);
            boost::this_fiber::yield();
        }
    }

    void wait_idle() {
        if (active_executor.get() == identity_.get())
            throw std::logic_error("an action cannot wait for its own executor to become idle");
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [&] { return pending_.empty() && !processing_; });
    }

public:
    explicit Executor(BatchPolicy policy = {}) : policy_(policy) {
        if (!policy_.max_operations || !policy_.check_every || !policy_.ready_wait_ns)
            throw std::invalid_argument("batch limits must be positive");
        if (policy_.pin_service) throw std::invalid_argument("service pinning requires the mailbox executor");
        stats_->detailed = policy_.detailed_stats;
        service_ = boost::fibers::fiber([this] { serve(); });
    }
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;
    ~Executor() { close(); }

    template<class F>
    auto submit(F&& function) {
        using Fn = std::decay_t<F>;
        using R = std::invoke_result_t<Fn&>;
        auto timing = std::make_shared<ActionTiming>();
        timing->stats = stats_;
        timing->executor = identity_;
        auto action = std::make_unique<TypedAction<Fn, R>>(std::forward<F>(function), timing);
        auto future = action->promise.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closing_) throw std::logic_error("submit on a closed executor");
            timing->published = now_ns();
            timing->epoch = stats_->epoch.load();
            pending_.push_back(std::move(action));
        }
        available_.notify_one();
        return ActionFuture<R>(std::move(future), std::move(timing));
    }

    template<class F>
    decltype(auto) invoke(F&& function) {
        if (active_executor.get() == identity_.get())
            throw std::logic_error("recursive invoke on the same executor");
        return submit(std::forward<F>(function)).get();
    }

    // Concurrent close callers are serialized cooperatively. All accepted work
    // drains before return. Shutdown must happen before destroying the carriers.
    void close() {
        if (active_executor.get() == identity_.get())
            throw std::logic_error("an executor cannot close itself");
        std::unique_lock<boost::fibers::mutex> close_lock(close_mutex_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing_ = true;
        }
        available_.notify_one();
        if (service_.joinable()) service_.join();
    }

    void begin_measurement() {
        wait_idle();
        std::lock_guard<std::mutex> lock(stats_->mutex);
        stats_->values = ExecutorStats{};
        stats_->epoch.store(++next_epoch_);
    }
    ExecutorStats end_measurement() {
        wait_idle();
        std::lock_guard<std::mutex> lock(stats_->mutex);
        stats_->epoch.store(0);
        return stats_->values;
    }
};

} // namespace fiber_fc
