#include "fiber_fc/container.hpp"
#include <cassert>
#include <iostream>
#include <numeric>
#include <set>
#include <thread>

using namespace fiber_fc;

void executor_contract() {
    Executor executor({4, 1, 1, true});
    std::vector<int> order;
    std::vector<ActionFuture<int>> futures;
    for (int i = 0; i < 100; ++i)
        futures.push_back(executor.submit([&, i] { order.push_back(i); return i * 2; }));
    // Let some completions happen before get(), including the empty->nonempty path.
    for (int i = 0; i < 20; ++i) boost::this_fiber::yield();
    for (int i = 0; i < 100; ++i) assert(futures[i].get() == i * 2);
    assert(order.size() == 100);
    for (int i = 0; i < 100; ++i) assert(order[i] == i);
    auto move_only = executor.submit([p = std::make_unique<int>(7)] { return std::make_unique<int>(*p); });
    assert(*move_only.get() == 7);
    int value = 9;
    assert(&executor.invoke([&]() -> int& { return value; }) == &value);
    executor.invoke([] {});
    try { executor.invoke([]() -> int { throw std::runtime_error("action failure"); }); assert(false); }
    catch (const std::runtime_error& e) { assert(std::string(e.what()) == "action failure"); }
    try { executor.invoke([&] { executor.invoke([] {}); }); assert(false); }
    catch (const std::logic_error&) {}
    int nested_executed = 0;
    try {
        executor.invoke([&] { executor.submit([&] { ++nested_executed; }).get(); });
        assert(false);
    } catch (const std::logic_error&) {}
    assert(executor.invoke([] { return 12; }) == 12);
    assert(nested_executed == 1); // rejecting the wait does not cancel accepted work
    executor.close();
    executor.close();
    try { executor.submit([] {}); assert(false); } catch (const std::logic_error&) {}

    // Destruction drains accepted asynchronous work, even with no live future.
    int executed = 0;
    { Executor e; for (int i = 0; i < 100; ++i) e.submit([&] { ++executed; }); }
    assert(executed == 100);
    auto after_destruction = [] { Executor e; return e.submit([] { return 42; }); }();
    boost::fibers::fiber consumer([f = std::move(after_destruction)]() mutable { assert(f.get() == 42); });
    consumer.join();
    try { after_destruction.get(); assert(false); } catch (const std::logic_error&) {}

    // A parked action on one marker does not block an independent marker.
    Executor first, second;
    boost::fibers::promise<void> entered, release;
    auto release_future = release.get_future();
    auto held = first.submit([&] { entered.set_value(); release_future.wait(); });
    entered.get_future().get();
    assert(second.invoke([] { return 17; }) == 17);
    release.set_value();
    held.get();
}

template<bool Queue>
void container_contract() {
    Container<int, Queue> container({16, 4, 1000, true});
    assert(!container.pop());
    container.push(17);
    container.push(23);
    assert(container.find(17) == 17);
    assert(!container.find(99));
    assert(container.pop() == (Queue ? 17 : 23));
    assert(container.pop() == (Queue ? 23 : 17));
    assert(!container.pop());

    constexpr int clients = 32, per_client = 64;
    container.begin_measurement();
    std::vector<boost::fibers::fiber> fibers;
    for (int i = 0; i < clients; ++i) fibers.emplace_back([&, i] {
        set_role(Role::Client);
        for (int j = 0; j < per_client; ++j) container.push(i * per_client + j);
    });
    for (auto& f : fibers) f.join();
    fibers.clear();
    std::vector<std::vector<int>> popped(clients);
    for (int i = 0; i < clients; ++i) fibers.emplace_back([&, i] {
        set_role(Role::Client);
        for (int j = 0; j < per_client; ++j) {
            auto value = container.pop();
            assert(value);
            popped[i].push_back(*value);
        }
    });
    for (auto& f : fibers) f.join();
    const auto stats = container.end_measurement();
    assert(stats.operations == 2 * clients * per_client);
    assert(stats.publication_to_execution.count() == stats.operations);
    assert(stats.completion_to_return.count() == stats.operations);
    assert(stats.batches && stats.batches <= stats.operations);
    std::vector<int> values;
    for (const auto& row : popped) values.insert(values.end(), row.begin(), row.end());
    std::sort(values.begin(), values.end());
    for (int i = 0; i < clients * per_client; ++i) assert(values[i] == i);
    assert(!container.pop());
    container.close();
}

// Exhaustive sequential model for small concurrent histories, respecting real
// time: a completed invocation must precede an invocation that starts later.
struct Operation { bool push; int input; std::optional<int> result; uint64_t begin, end; };
bool linearizable(const std::vector<Operation>& history, bool queue, unsigned used = 0,
                  std::deque<int> model = {}) {
    if (used == (1u << history.size()) - 1) return true;
    for (size_t i = 0; i < history.size(); ++i) {
        if (used & (1u << i)) continue;
        bool blocked = false;
        for (size_t j = 0; j < history.size(); ++j)
            if (!(used & (1u << j)) && history[j].end < history[i].begin) blocked = true;
        if (blocked) continue;
        auto next = model;
        const auto& op = history[i];
        if (op.push) next.push_back(op.input);
        else if (next.empty()) { if (op.result) continue; }
        else {
            int expected = queue ? next.front() : next.back();
            if (op.result != expected) continue;
            if (queue) next.pop_front(); else next.pop_back();
        }
        if (linearizable(history, queue, used | (1u << i), std::move(next))) return true;
    }
    return false;
}

template<bool Queue>
void histories() {
    for (int round = 0; round < 30; ++round) {
        Container<int, Queue> container({4, 1, 1, true});
        std::vector<Operation> history(8);
        std::atomic<uint64_t> clock{0};
        boost::fibers::promise<void> start;
        auto gate = start.get_future().share();
        std::vector<boost::fibers::fiber> fibers;
        for (size_t i = 0; i < history.size(); ++i) fibers.emplace_back([&, i] {
            gate.wait();
            auto& op = history[i];
            op.push = (i + round) % 2 == 0;
            op.input = i;
            op.begin = ++clock;
            if (op.push) container.push(op.input); else op.result = container.pop();
            op.end = ++clock;
        });
        start.set_value();
        for (auto& f : fibers) f.join();
        assert(linearizable(history, Queue));
    }
}

void concurrent_close() {
    for (int round = 0; round < 30; ++round) {
        Executor executor;
        std::atomic<int> accepted{0};
        int executed = 0;
        boost::fibers::promise<void> start;
        auto gate = start.get_future().share();
        std::vector<boost::fibers::fiber> clients;
        for (int i = 0; i < 12; ++i) clients.emplace_back([&] {
            gate.wait();
            try {
                auto f = executor.submit([&] { ++executed; });
                ++accepted;
                f.get();
            } catch (const std::logic_error&) {}
        });
        clients.emplace_back([&] { gate.wait(); executor.close(); });
        clients.emplace_back([&] { gate.wait(); executor.close(); });
        start.set_value();
        for (auto& c : clients) c.join();
        assert(executed == accepted.load());
    }
}

void age_order(bool age_mode) {
    boost::fibers::promise<void> start;
    auto gate = start.get_future().share();
    std::atomic<int> ready{0};
    std::vector<int> order;
    auto epoch = now_ns();
    auto body = [&](int id, uint64_t since) {
        InheritAge inherited(since);
        ++ready;
        gate.wait();
        assert(current_properties()->inherited_since == since);
        order.push_back(id);
    };
    boost::fibers::fiber young(body, 0, epoch);
    boost::fibers::fiber old(body, 1, epoch - 1000000);
    while (ready < 2) boost::this_fiber::yield();
    start.set_value();
    young.join(); old.join();
    assert(order.size() == 2);
    if (age_mode) assert(order[0] == 1);
}

void ready_age_excludes_donation() {
    boost::fibers::promise<void> start;
    auto gate = start.get_future().share();
    bool waiting = false;
    boost::fibers::fiber old([&] {
        InheritAge age(now_ns() - 60000000000ULL);
        waiting = true;
        gate.wait();
    });
    while (!waiting) boost::this_fiber::yield();
    start.set_value();
    // This fiber became ready just now, although its donated request age is a
    // minute. The feedback must not use that donation as ready-queue delay.
    assert(oldest_local_wait_ns() < 1000000000ULL);
    old.join();
}

void pinning_contract() {
    boost::fibers::fiber service([] {
        auto* p = current_properties();
        p->keep_local = true;
        const auto carrier = std::this_thread::get_id();
        for (int i = 0; i < 1000; ++i) {
            boost::this_fiber::yield();
            assert(std::this_thread::get_id() == carrier);
        }
        p->keep_local = false;
    });
    service.join();
}

int main(int argc, char** argv) {
    assert(argc == 3);
    const size_t carriers = std::stoul(argv[1]);
    const std::string mode = argv[2];
    auto group = std::make_shared<SchedulerGroup>(carriers, mode == "age");
    boost::fibers::promise<void> stop;
    auto stopped = stop.get_future().share();
    std::atomic<size_t> registered{0};
    auto configure = [&](size_t id) {
        if (mode == "native") boost::fibers::use_scheduling_algorithm<boost::fibers::algo::work_stealing>(carriers);
        else boost::fibers::use_scheduling_algorithm<WorkStealing>(group, id);
        ++registered;
    };
    std::vector<std::thread> workers;
    for (size_t i = 1; i < carriers; ++i) workers.emplace_back([&, i] { configure(i); stopped.wait(); });
    configure(0);
    while (registered < carriers) boost::this_fiber::yield();
    group->begin_measurement();
    executor_contract();
    container_contract<false>();
    container_contract<true>();
    histories<false>();
    histories<true>();
    concurrent_close();
    if (mode != "native" && carriers == 1) age_order(mode == "age");
    if (mode != "native" && carriers == 1) ready_age_excludes_donation();
    if (mode != "native") {
        pinning_contract();
        std::vector<boost::fibers::fiber> fibers;
        for (int i = 0; i < 32; ++i) fibers.emplace_back([] {
            set_role(Role::Client);
            auto since = now_ns();
            InheritAge inherited(since);
            for (int j = 0; j < 30; ++j) {
                boost::this_fiber::yield();
                assert(current_properties()->inherited_since == since);
                assert(current_properties()->owner);
            }
        });
        for (auto& f : fibers) f.join();
        auto stats = group->end_measurement();
        assert(stats.client_ready.count() && stats.service_ready.count());
        if (carriers > 1) assert(stats.steals > 0);
        std::cout << "steals=" << stats.steals << '\n';
    }
    stop.set_value();
    for (auto& worker : workers) worker.join();
    std::cout << mode << ": " << carriers << " carriers: OK\n";
}
