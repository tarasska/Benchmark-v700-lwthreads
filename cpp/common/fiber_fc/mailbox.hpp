#pragma once

#include "executor.hpp"
#include <boost/fiber/detail/spinlock.hpp>
#include <optional>

namespace fiber_fc {

// A marker is one serial container. Each logical client owns one reusable slot.
// Publishing a slot and parking its fiber are atomic with respect to the service
// fiber: a pending client is absent from every ready/stealing queue. No future,
// callable allocation or per-request condition variable is needed.
//
// Client IDs must be unique among concurrent calls. Measurement boundaries and
// destruction require all callers to have returned; close() drains accepted work.
template<class K, bool Queue>
class MailboxContainer {
    static_assert(std::is_trivially_copyable_v<K>, "mailbox commands require a value key");
    enum class Operation { Push, Pop, Find };
    struct alignas(64) Request {
        Request* next = nullptr;
        boost::fibers::context* client = nullptr;
        Operation operation = Operation::Pop;
        K key{};
        std::optional<K> result;
        std::exception_ptr error;
        std::atomic<bool> in_use{false}, done{false};
        uint64_t published = 0, completed = 0;
        microbench::LatencyHistogram return_latency; // written only by this client
    };
    using Lock = boost::fibers::detail::spinlock_lock;
    const BatchPolicy policy_;
    std::conditional_t<Queue, std::deque<K>, std::vector<K>> values_;
    std::vector<Request> requests_;
    std::vector<Request*> batch_; // capacity reserved once, owned by service_
    boost::fibers::detail::spinlock mutex_;
    Request *first_ = nullptr, *last_ = nullptr;
    boost::fibers::context* sleeping_service_ = nullptr;
    bool closing_ = false, processing_ = false, measuring_ = false;
    ExecutorStats stats_; // written only by service_ during a measurement
    boost::fibers::mutex close_mutex_;
    boost::fibers::fiber service_;

    void wake_service() {
        if (sleeping_service_) {
            auto* context = std::exchange(sleeping_service_, nullptr);
            boost::fibers::context::active()->schedule(context);
        }
    }

    void execute(Request& request) noexcept {
        try {
            switch (request.operation) {
            case Operation::Push:
                values_.push_back(request.key);
                request.result = request.key;
                break;
            case Operation::Pop:
                if (values_.empty()) request.result.reset();
                else if constexpr (Queue) {
                    request.result = values_.front();
                    values_.pop_front();
                } else {
                    request.result = values_.back();
                    values_.pop_back();
                }
                break;
            case Operation::Find:
                if (std::find(values_.begin(), values_.end(), request.key) == values_.end())
                    request.result.reset();
                else request.result = request.key;
                break;
            }
        } catch (...) {
            request.error = std::current_exception();
        }
    }

    void serve() {
        set_role(Role::Service);
        auto* properties = current_properties();
        for (;;) {
            bool measured;
            batch_.clear();
            {
                Lock lock(mutex_);
                if (!first_) {
                    if (properties) properties->keep_local = false;
                    if (closing_) return;
                    sleeping_service_ = boost::fibers::context::active();
                    sleeping_service_->suspend(lock);
                    continue; // suspend unlocks lock; recheck under a fresh lock
                }
                if (properties) properties->keep_local = policy_.pin_service;
                measured = measuring_;
                processing_ = true;
                while (first_ && batch_.size() < policy_.max_operations) {
                    batch_.push_back(first_);
                    first_ = first_->next;
                }
                if (!first_) last_ = nullptr;
            }
            size_t count = 0;
            for (auto* request : batch_) {
                if (measured && policy_.detailed_stats)
                    stats_.publication_to_execution.record(now_ns() - request->published);
                execute(*request);
                if (measured && policy_.detailed_stats) request->completed = now_ns();
                ++count;
                if (policy_.adaptive && count < batch_.size() && count % policy_.check_every == 0 &&
                    oldest_local_wait_ns() >= policy_.ready_wait_ns) break;
            }
            if (measured) {
                stats_.operations += count;
                ++stats_.batches;
                if (count < batch_.size()) ++stats_.shortened_batches;
            }
            uint64_t oldest = 0;
            {
                Lock lock(mutex_);
                // Restore an unprocessed suffix ahead of newer publications.
                for (size_t i = batch_.size(); i > count; --i) {
                    auto* request = batch_[i - 1];
                    request->next = first_;
                    first_ = request;
                    if (!last_) last_ = request;
                }
                if (first_) oldest = first_->published;
                processing_ = false;
            }
            // Finish all service-owned statistics before publishing completion.
            // Never touch a request after waking its client: the slot can already
            // be reused on a different carrier.
            for (size_t i = 0; i < count; ++i) {
                auto* request = batch_[i];
                auto* client = request->client;
                request->done.store(true, std::memory_order_release);
                boost::fibers::context::active()->schedule(client);
            }
            InheritAge age(oldest);
            boost::this_fiber::yield();
        }
    }

    std::optional<K> invoke(size_t client_id, Operation operation, K key = {}) {
        if (client_id >= requests_.size()) throw std::out_of_range("invalid mailbox client ID");
        auto& request = requests_[client_id];
        if (request.in_use.exchange(true, std::memory_order_acquire))
            throw std::logic_error("concurrent use of a mailbox client ID");
        struct Release {
            Request& request;
            ~Release() { request.in_use.store(false, std::memory_order_release); }
        } release{request};
        request.operation = operation;
        request.key = key;
        request.error = nullptr;
        request.done.store(false, std::memory_order_relaxed);
        request.next = nullptr;
        request.client = boost::fibers::context::active();
        bool measured;
        {
            Lock lock(mutex_);
            if (closing_) throw std::logic_error("operation on a closed mailbox");
            measured = measuring_;
            request.published = now_ns();
            if (last_) last_->next = &request;
            else first_ = &request;
            last_ = &request;
            wake_service();
            InheritAge age(request.published);
            request.client->suspend(lock);
        }
        if (!request.done.load(std::memory_order_acquire))
            throw std::logic_error("mailbox client resumed before completion");
        if (measured && policy_.detailed_stats)
            request.return_latency.record(now_ns() - request.completed);
        if (request.error) std::rethrow_exception(request.error);
        return request.result;
    }

    void require_idle() const {
        if (first_ || processing_ || std::any_of(requests_.begin(), requests_.end(),
                [](const Request& request) { return request.in_use.load(std::memory_order_acquire); }))
            throw std::logic_error("measurement boundary requires joined mailbox callers");
    }

public:
    explicit MailboxContainer(size_t clients, BatchPolicy policy = {}) : policy_(policy), requests_(clients) {
        if (!clients || !policy_.max_operations || !policy_.check_every || !policy_.ready_wait_ns)
            throw std::invalid_argument("client count and batch limits must be positive");
        // The main context gets algorithm_with_properties metadata lazily, on
        // its first scheduling event after installing the custom algorithm.
        if (policy_.pin_service && !current_properties()) boost::this_fiber::yield();
        if (policy_.pin_service && !current_properties())
            throw std::invalid_argument("mailbox pinning requires the custom work-stealing scheduler");
        batch_.reserve(std::min(clients, policy_.max_operations));
        service_ = boost::fibers::fiber([this] { serve(); });
    }
    MailboxContainer(const MailboxContainer&) = delete;
    MailboxContainer& operator=(const MailboxContainer&) = delete;
    ~MailboxContainer() { close(); }

    K push(size_t client, K key) { return *invoke(client, Operation::Push, key); }
    std::optional<K> pop(size_t client) { return invoke(client, Operation::Pop); }
    std::optional<K> find(size_t client, K key) { return invoke(client, Operation::Find, key); }

    void close() {
        std::unique_lock<boost::fibers::mutex> close_lock(close_mutex_);
        {
            Lock lock(mutex_);
            closing_ = true;
            wake_service();
        }
        if (service_.joinable()) service_.join();
    }
    void begin_measurement() {
        Lock lock(mutex_);
        require_idle();
        stats_ = ExecutorStats{};
        if (policy_.detailed_stats)
            for (auto& request : requests_) {
                request.return_latency = microbench::LatencyHistogram{};
                request.return_latency.prepare();
            }
        measuring_ = true;
    }
    ExecutorStats end_measurement() {
        Lock lock(mutex_);
        require_idle();
        measuring_ = false;
        auto result = stats_;
        if (policy_.detailed_stats)
            for (const auto& request : requests_) result.completion_to_return.merge(request.return_latency);
        return result;
    }
};

} // namespace fiber_fc
