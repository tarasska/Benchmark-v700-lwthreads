#include "trial.h"
#include "fiber_fc/work_stealing.hpp"
#include <boost/fiber/algo/shared_work.hpp>
#include <boost/fiber/algo/work_stealing.hpp>
#include <sched.h>
#include <thread>

namespace balance {
const char* const runtime = "boost";

static void bind_cpu(unsigned cpu) {
    const auto bytes = CPU_ALLOC_SIZE(cpu + 1);
    auto* mask = CPU_ALLOC(cpu + 1);
    if (!mask) throw std::bad_alloc();
    CPU_ZERO_S(bytes, mask);
    CPU_SET_S(cpu, bytes, mask);
    const auto error = sched_setaffinity(0, bytes, mask);
    CPU_FREE(mask);
    if (error || sched_getcpu() != static_cast<int>(cpu))
        throw std::runtime_error("cannot pin Boost carrier to CPU " + std::to_string(cpu));
}

void Trial::execute() {
    namespace bf = boost::fibers;
    std::shared_ptr<fiber_fc::SchedulerGroup> group;
    if (scheduler == "control" || scheduler == "balance")
        group = std::make_shared<fiber_fc::SchedulerGroup>(carriers(), false, false);
    else if (scheduler != "native" && scheduler != "shared")
        throw std::invalid_argument("unknown Boost scheduler");

    std::vector<bf::fiber> handles(total());
    spawn = [&](int id, int) {
        // launch::post enqueues on the calling carrier without yielding.
        handles[id] = bf::fiber(bf::launch::post, &Client::run, &clients[id]);
    };
    std::barrier start_gate(carriers(), [&]() noexcept { release(); });
    bf::barrier finished(carriers());
    std::vector<std::thread> workers;
    for (int i = 0; i < carriers(); ++i) {
        workers.emplace_back([&, i] {
            bind_cpu(cpus[i]);
            if (group)
                bf::use_scheduling_algorithm<fiber_fc::WorkStealing>(group, i, period ? &balances[i] : nullptr);
            else if (scheduler == "shared")
                bf::use_scheduling_algorithm<bf::algo::shared_work>();
            else
                bf::use_scheduling_algorithm<bf::algo::work_stealing>(carriers());

            for (int id = i; id < initial; id += carriers()) spawn(id, i);
            start_gate.arrive_and_wait();
            for (int id = i; id < initial; id += carriers()) handles[id].join();
            // Client i has finished publishing its children before its join returns.
            if (i < producers()) {
                for (int id = initial + i; id < total(); id += producers())
                    if (handles[id].joinable()) handles[id].join();
            }
            // A carrier can still own clients that were spawned elsewhere.
            finished.wait();
        });
    }
    for (auto& worker : workers) worker.join();
}
} // namespace balance
