#include "trial.h"
#include <abt.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>

namespace balance {
const char* const runtime = "argobots";

// C callbacks cannot propagate exceptions. Fail this trial and preserve the API error.
static void check(int code, const char* call) {
    if (code == ABT_SUCCESS) return;
    std::fprintf(stderr, "%s failed with Argobots error %d\n", call, code);
    std::exit(EXIT_FAILURE);
}
#define ABT_CHECK(call) check((call), #call)

struct Scheduler {
    std::vector<ABT_pool> pools;
    microbench::PeriodicBalance* balance;

    static void run(ABT_sched sched) {
        void* data = nullptr;
        ABT_CHECK(ABT_sched_get_data(sched, &data));
        auto& self = *static_cast<Scheduler*>(data);
        auto& pools = self.pools;
        size_t victim = 1;
        for (unsigned iteration = 0; ; ++iteration) {
            if (iteration % 32 == 0) {
                ABT_CHECK(ABT_xstream_check_events(sched));
                ABT_bool stop;
                ABT_CHECK(ABT_sched_has_to_stop(sched, &stop));
                if (stop == ABT_TRUE) break;
            }
            ABT_thread thread = ABT_THREAD_NULL;
            ABT_pool destination = ABT_POOL_NULL;
            if (self.balance && self.balance->due()) {
                size_t local, remote;
                ABT_CHECK(ABT_pool_get_size(pools.front(), &local));
                ABT_CHECK(ABT_pool_get_size(pools[victim], &remote));
                if (local && remote > local + 1) {
                    ABT_CHECK(ABT_pool_pop_thread(pools[victim], &thread));
                    if (thread != ABT_THREAD_NULL) {
                        // Otherwise the next yield puts the ULT back in the overloaded pool.
                        destination = pools.front();
                        ++self.balance->moves;
                    }
                }
                if (++victim == pools.size()) victim = 1;
            }
            // Same ordered search as BASIC, including its original pool on ordinary steals.
            if (thread == ABT_THREAD_NULL) {
                for (auto pool : pools) {
                    ABT_CHECK(ABT_pool_pop_thread(pool, &thread));
                    if (thread != ABT_THREAD_NULL) break;
                }
            }
            if (thread != ABT_THREAD_NULL) {
                ABT_CHECK(ABT_self_schedule(thread, destination));
                if (self.balance) self.balance->dispatched();
            }
        }
    }
};

void Trial::execute() {
    const bool custom = scheduler == "control" || scheduler == "balance";
    if (!custom && scheduler != "basic" && scheduler != "single")
        throw std::invalid_argument("unknown Argobots scheduler");

    // The primary thread only sets up, sleeps and joins. Only the W pinned
    // secondary streams can execute clients or migrate them between pools.
    ABT_CHECK(ABT_init(0, nullptr));
    std::vector<ABT_pool> pools(scheduler == "single" ? 1 : carriers());
    for (auto& pool : pools)
        ABT_CHECK(ABT_pool_create_basic(ABT_POOL_FIFO, ABT_POOL_ACCESS_MPMC, ABT_TRUE, &pool));

    std::vector<Scheduler> states(carriers());
    std::vector<ABT_sched> schedulers(carriers());
    std::vector<ABT_xstream> streams(carriers());
    ABT_sched_def def{};
    def.type = ABT_SCHED_TYPE_ULT;
    def.run = Scheduler::run;
    for (int i = 0; i < carriers(); ++i) {
        auto& state = states[i];
        state.balance = period ? &balances[i] : nullptr;
        for (size_t j = 0; j < pools.size(); ++j)
            state.pools.push_back(pools[(i + j) % pools.size()]);
        if (custom) {
            ABT_CHECK(ABT_sched_create(&def, carriers(), state.pools.data(), ABT_SCHED_CONFIG_NULL, &schedulers[i]));
            ABT_CHECK(ABT_sched_set_data(schedulers[i], &state));
        } else {
            ABT_CHECK(ABT_sched_create_basic(ABT_SCHED_BASIC, state.pools.size(), state.pools.data(),
                                             ABT_SCHED_CONFIG_NULL, &schedulers[i]));
        }
    }

    std::vector<ABT_thread> handles(total(), ABT_THREAD_NULL);
    spawn = [&](int id, int owner) {
        ABT_CHECK(ABT_thread_create(pools[owner % pools.size()],
            [](void* arg) { static_cast<Client*>(arg)->run(); }, &clients[id],
            ABT_THREAD_ATTR_NULL, &handles[id]));
    };
    for (int id = 0; id < initial; ++id) spawn(id, id % carriers());
    for (int i = 0; i < carriers(); ++i) {
        ABT_CHECK(ABT_xstream_create(schedulers[i], &streams[i]));
        ABT_CHECK(ABT_xstream_set_cpubind(streams[i], cpus[i]));
        int cpu;
        ABT_CHECK(ABT_xstream_get_cpubind(streams[i], &cpu));
        if (cpu != static_cast<int>(cpus[i])) throw std::runtime_error("wrong Argobots CPU binding");
    }
    release();
    std::this_thread::sleep_until(stop);
    // Join all initial producers before reading any handles they published.
    for (auto& thread : handles)
        if (thread != ABT_THREAD_NULL) ABT_CHECK(ABT_thread_free(&thread));
    for (auto& stream : streams) ABT_CHECK(ABT_xstream_join(stream));
    for (auto& stream : streams) ABT_CHECK(ABT_xstream_free(&stream));
    if (custom) {
        for (auto& sched : schedulers) ABT_CHECK(ABT_sched_free(&sched));
    }
    ABT_CHECK(ABT_finalize());
}
} // namespace balance
