#include "fiber_fc/mailbox.hpp"
#include <cassert>
#include <iostream>
#include <thread>

using namespace fiber_fc;

template<bool Queue>
void commands(BatchPolicy policy, bool expect_shortening) {
    constexpr int clients = 32, per_client = 128;
    std::atomic<bool> stop_background{false};
    boost::fibers::fiber background;
    if (current_properties()) background = boost::fibers::fiber([&] {
        set_role(Role::Background);
        while (!stop_background.load()) boost::this_fiber::yield();
    });
    MailboxContainer<int, Queue> container(clients, policy);
    assert(!container.pop(0));
    container.push(0, 17);
    container.push(0, 23);
    assert(container.find(0, 17) == 17 && !container.find(0, 99));
    assert(container.pop(0) == (Queue ? 17 : 23));
    assert(container.pop(0) == (Queue ? 23 : 17));
    assert(!container.pop(0));
    try { container.pop(clients); assert(false); } catch (const std::out_of_range&) {}

    container.begin_measurement();
    std::vector<std::vector<int>> popped(clients);
    std::vector<boost::fibers::fiber> fibers;
    for (int i = 0; i < clients; ++i) fibers.emplace_back([&, i] {
        set_role(Role::Client);
        for (int j = 0; j < per_client; ++j) {
            assert(container.push(i, i * per_client + j) == i * per_client + j);
            auto value = container.pop(i);
            assert(value);
            popped[i].push_back(*value);
            if (j % 7 == 0) boost::this_fiber::yield();
        }
    });
    for (auto& fiber : fibers) fiber.join();
    auto stats = container.end_measurement();
    assert(stats.operations == 2 * clients * per_client);
    assert(stats.batches && stats.batches <= stats.operations);
    assert(stats.shortened_batches <= stats.batches);
    if (expect_shortening) assert(stats.shortened_batches > 0);
    assert(stats.publication_to_execution.count() == (policy.detailed_stats ? stats.operations : 0));
    assert(stats.completion_to_return.count() == (policy.detailed_stats ? stats.operations : 0));
    std::vector<int> values;
    for (const auto& row : popped) values.insert(values.end(), row.begin(), row.end());
    std::sort(values.begin(), values.end());
    for (int i = 0; i < clients * per_client; ++i) assert(values[i] == i);
    assert(!container.pop(0));

    // Publication order within each client must survive batching and a shortened
    // batch's suffix being put back ahead of newly published requests.
    fibers.clear();
    for (int i = 0; i < clients; ++i) fibers.emplace_back([&, i] {
        for (int j = 0; j < 16; ++j) container.push(i, i * 16 + j);
    });
    for (auto& fiber : fibers) fiber.join();
    std::vector<int> next(clients, Queue ? 0 : 15);
    for (int n = 0; n < clients * 16; ++n) {
        auto value = container.pop(0);
        assert(value && *value % 16 == next[*value / 16]);
        next[*value / 16] += Queue ? 1 : -1;
    }
    assert(!container.pop(0));

    container.begin_measurement();
    for (int n = 0; n < 100; ++n) {
        container.push(0, n);
        boost::this_fiber::yield(); // repeatedly exercise idle -> publication
        assert(container.pop(0) == n);
    }
    stats = container.end_measurement();
    assert(stats.operations == 200); // no prefill/earlier-epoch contamination
    assert(stats.completion_to_return.count() == (policy.detailed_stats ? 200 : 0));
    container.close();
    container.close();
    try { container.push(0, 1); assert(false); } catch (const std::logic_error&) {}
    stop_background.store(true);
    if (background.joinable()) background.join();
}

void independent_markers(bool pin) {
    BatchPolicy policy{4, 1, 1, true, false, pin};
    MailboxContainer<int, false> stack(8, policy);
    MailboxContainer<int, true> queue(8, policy);
    std::vector<boost::fibers::fiber> clients;
    for (int i = 0; i < 8; ++i) clients.emplace_back([&, i] {
        for (int j = 0; j < 100; ++j) {
            stack.push(i, 10000 + i);
            queue.push(i, 20000 + i);
            auto a = stack.pop(i), b = queue.pop(i);
            assert(a && *a >= 10000 && *a < 10008);
            assert(b && *b >= 20000 && *b < 20008);
        }
    });
    for (auto& client : clients) client.join();
    stack.close();
    assert(queue.push(0, 7) == 7 && queue.pop(0) == 7);
}

void close_race(bool pin) {
    for (int round = 0; round < 20; ++round) {
        MailboxContainer<int, false> container(16, {4, 1, 1, true, true, pin});
        container.begin_measurement();
        boost::fibers::promise<void> start;
        auto gate = start.get_future().share();
        std::atomic<int> completed{0};
        std::vector<boost::fibers::fiber> fibers;
        for (int i = 0; i < 16; ++i) fibers.emplace_back([&, i] {
            gate.wait();
            try { assert(container.push(i, i) == i); ++completed; }
            catch (const std::logic_error&) {}
        });
        for (int i = 0; i < 2; ++i) fibers.emplace_back([&] { gate.wait(); container.close(); });
        start.set_value();
        for (auto& fiber : fibers) fiber.join();
        assert(container.end_measurement().operations == size_t(completed.load()));
    }
}

int main(int argc, char** argv) {
    assert(argc == 3);
    const size_t carriers = std::stoul(argv[1]);
    const std::string mode = argv[2];
    auto group = std::make_shared<SchedulerGroup>(carriers, mode == "age");
    boost::fibers::promise<void> stop;
    auto stopped = stop.get_future().share();
    auto configure = [&](size_t id) {
        if (mode == "native") boost::fibers::use_scheduling_algorithm<boost::fibers::algo::work_stealing>(carriers);
        else boost::fibers::use_scheduling_algorithm<WorkStealing>(group, id);
    };
    std::vector<std::thread> workers;
    for (size_t i = 1; i < carriers; ++i) workers.emplace_back([&, i] { configure(i); stopped.wait(); });
    configure(0);
    // Construct before the main context's first yield: Boost has not necessarily
    // attached its scheduler properties yet (the benchmark uses this path).
    if (mode != "native") {
        MailboxContainer<int, false> first_marker(1, {4, 1, 1, false, false, true});
        assert(first_marker.push(0, 42) == 42 && first_marker.pop(0) == 42);
    } else {
        try { MailboxContainer<int, false> invalid(1, {4, 1, 1, false, false, true}); assert(false); }
        catch (const std::invalid_argument&) {}
    }
    for (bool pin : {false, true}) {
        if (pin && mode == "native") continue;
        for (bool detailed : {false, true}) {
            BatchPolicy policy{16, 4, 1, true, detailed, pin};
            commands<false>(policy, mode != "native" && carriers == 1);
            commands<true>(policy, mode != "native" && carriers == 1);
        }
        independent_markers(pin);
        close_race(pin);
    }
    stop.set_value();
    for (auto& worker : workers) worker.join();
    std::cout << mode << ": " << carriers << " carriers: mailbox OK\n";
}
