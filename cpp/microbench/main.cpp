//
// Created by Ravil Galiev on 27.07.2023.
//

#include <fstream>
#include <thread>
#include <limits>
#include <cstring>
#include <ctime>
#include <thread>
#include <atomic>
#include <chrono>
#include <cassert>
#include <parallel/algorithm>
#include <omp.h>
#include <perftools.h>
#include <regex>

#include "global.h"

#include "random_xoshiro256p.h"

int g_max_threads;

#define MAIN_BENCH

#ifdef PRINT_JEMALLOC_STATS
#include <jemalloc/jemalloc.h>
#define DEBUG_PRINT_ARENA_STATS malloc_stats_print(printCallback, NULL, "ag")
void printCallback(void* nothing, const char* data) {
    std::cout << data;
}
#else
#define DEBUG_PRINT_ARENA_STATS
#endif

/******************************************************************************
 * Configure global statistics tracking & output using GSTATS (common/gstats)
 * Note: it is crucial that this import occurs before any user headers
 * (that might use GSTATS) are included.
 *
 * This is because it define the macro GSTATS_HANDLE_STATS, which is
 * (read: should be) used by all user includes to determine whether to perform
 * any GSTATS_ calls.
 *
 * Thus, including this before all other user headers ENABLES GSTATS in them.
 *****************************************************************************/
#include "define_global_statistics.h"
#include "gstats_global.h"  // include the GSTATS code and macros (crucial this happens after GSTATS_HANDLE_STATS is defined)
// Note: any statistics trackers created by headers included below have to be handled separately...
// we do this below.

#ifdef KEY_DEPTH_TOTAL_STAT
int64_t key_depth_total_sum__;
int64_t key_depth_total_cnt__;
#endif

#ifdef KEY_DEPTH_STAT
int64_t* key_depth_sum__ = nullptr;
int64_t* key_depth_cnt__ = nullptr;
#endif

#ifdef KEY_SEARCH_TOTAL_STAT
int64_t key_search_total_iters_cnt__;
int64_t key_search_total_cnt__;
#endif

// each thread saves its own thread-id (should be used primarily within this file--could be
// eliminated to improve software engineering)
__thread int tid = 0;

#include "plaf.h"

#include "globals_extern.h"
#include "json/single_include/nlohmann/json.hpp"
#include "binding.h"
#include "papi_util_impl.h"
#include "rq_provider.h"

#include "adapter.h" /* data structure adapter header (selected according to the "ds/..." subdirectory in the -I include paths */
#include "tree_stats.h"

#ifdef USE_RCU
#include "eer_prcu_impl.h"
#define __RCU_INIT_THREAD urcu::registerThread(tid);
#define __RCU_DEINIT_THREAD urcu::unregisterThread();
#define __RCU_INIT_ALL urcu::init(TOTAL_THREADS);
#define __RCU_DEINIT_ALL urcu::deinit(TOTAL_THREADS);
#else
#define __RCU_INIT_THREAD
#define __RCU_DEINIT_THREAD
#define __RCU_INIT_ALL
#define __RCU_DEINIT_ALL
#endif
#ifdef USE_RLU
#include "rlu.h"
PAD;
__thread rlu_thread_data_t* rlu_self;
PAD;
rlu_thread_data_t* rlu_tdata = NULL;
#define __RLU_INIT_THREAD       \
    rlu_self = &rlu_tdata[tid]; \
    RLU_THREAD_INIT(rlu_self);
#define __RLU_DEINIT_THREAD RLU_THREAD_FINISH(rlu_self);
#define __RLU_INIT_ALL                                   \
    rlu_tdata = new rlu_thread_data_t[MAX_THREADS_POW2]; \
    RLU_INIT(RLU_TYPE_FINE_GRAINED, 1);
#define __RLU_DEINIT_ALL \
    RLU_FINISH();        \
    delete[] rlu_tdata;
#else
#define __RLU_INIT_THREAD
#define __RLU_DEINIT_THREAD
#define __RLU_INIT_ALL
#define __RLU_DEINIT_ALL
#endif

#define INIT_ALL    \
    __RCU_INIT_ALL; \
    __RLU_INIT_ALL;
#define DEINIT_ALL    \
    __RLU_DEINIT_ALL; \
    __RCU_DEINIT_ALL;

/******************************************************************************
 * Define global variables to store the numerical IDs of all GSTATS global
 * statistics trackers that have been defined over all files #included.
 *
 * It is CRUCIAL that this occurs AFTER ALL user #includes (so we catch ALL
 * GSTATS statistics trackers/counters/timers defined by those #includes).
 *
 * This includes the statistics trackers defined in define_global_statistics.h
 * as well any that were setup by a particular data structure / allocator /
 * reclaimer / pool / library that was #included above.
 *
 * This is a manually constructed list that you are free to add to if you
 * create, e.g., your own data structure specific statistics trackers.
 * They will only be included / printed when your data structure is active.
 *
 * If you add something here, you must also add to a few similar code blocks
 * below. Search this file for "GSTATS_" and you'll see where...
 *****************************************************************************/
GSTATS_DECLARE_ALL_STAT_IDS;
#ifdef GSTATS_HANDLE_STATS_BROWN_EXT_IST_LF
GSTATS_HANDLE_STATS_BROWN_EXT_IST_LF(__DECLARE_STAT_ID);
#endif
#ifdef GSTATS_HANDLE_STATS_POOL_NUMA
GSTATS_HANDLE_STATS_POOL_NUMA(__DECLARE_STAT_ID);
#endif
#ifdef GSTATS_HANDLE_STATS_RECLAIMERS_WITH_EPOCHS
GSTATS_HANDLE_STATS_RECLAIMERS_WITH_EPOCHS(__DECLARE_STAT_ID);
#endif
#ifdef GSTATS_HANDLE_STATS_USER
GSTATS_HANDLE_STATS_USER(__DECLARE_STAT_ID);
#endif
// Create storage for the CONTENTS of gstats counters (for MAX_THREADS_POW2 threads)
GSTATS_DECLARE_STATS_OBJECT(MAX_THREADS_POW2);
// Create storage for the IDs of all global counters defined in define_global_statistics.h

#define TIMING_START(s)                                      \
    std::cout << "timing_start " << s << "..." << std::endl; \
    GSTATS_TIMER_RESET(tid, timer_duration);
#define TIMING_STOP                                                                           \
    std::cout << "timing_elapsed " << (GSTATS_TIMER_SPLIT(tid, timer_duration) / 1000000000.) \
              << "s" << std::endl;
#ifndef OPS_BETWEEN_TIME_CHECKS
#define OPS_BETWEEN_TIME_CHECKS 100
#endif
#ifndef RQS_BETWEEN_TIME_CHECKS
#define RQS_BETWEEN_TIME_CHECKS 10
#endif

#if defined(USE_STACK_OPERATIONS) || defined(USE_QUEUE_OPERATIONS)
#include "workloads/thread_loops/queue/thread_loop_impl.h"
#else
#include "workloads/thread_loops/map/thread_loop_impl.h"
#endif

#include "workloads/bench_parameters.h"

#include "globals_t_impl.h"
#include "statistics.h"
#include "worker_progress.h"
#include "parse_argument.h"

using namespace microbench;
using namespace microbench::workload;

void bind_threads(int nthreads) {
    // setup thread pinning/binding

    binding_configurePolicy(nthreads);
    std::cout << "ACTUAL_THREAD_BINDINGS=";
    for (int i = 0; i < nthreads; ++i) {
        std::cout << (i ? "," : "") << binding_getActualBinding(i);
    }
    std::cout << std::endl;
    //    if (!binding_isInjectiveMapping(nthreads)) {
    //        std::cout << "ERROR: thread binding maps more than one thread to a single logical
    //        processor" << std::endl; exit(-1);
    //    }
}

void create_data_structure(globals_t* g) {
    g->dsAdapter = new DS_ADAPTER_T(g->benchParameters->get_max_threads(), g->KEY_MIN, g->KEY_MAX,
                                    g->NO_VALUE, g->rngs);
}

Statistic get_statistic(int64_t elapsed_millis) {
    return Statistic(elapsed_millis / 1000.);
}

volatile uint64_t g_coro_work_iterations = 0;

#ifdef USE_BOOST_FIBERS
#include <boost/fiber/all.hpp>
#include <boost/fiber/algo/shared_work.hpp>
#include <boost/fiber/numa/all.hpp>
#include "fiber_cpu_affinity.h"
#include "fiber_fc/work_stealing.hpp"
#include "fiber_fc/metrics_json.hpp"
#ifdef USE_FIBER_FC
#include "fiber_fc/executor.hpp"
#endif

std::shared_ptr<fiber_fc::SchedulerGroup> fiber_scheduler_group;
std::string fiber_cpu_specification;
std::vector<uint32_t> fiber_cpu_ids;
fiber_fc::SchedulerStats test_scheduler_stats;
#ifdef USE_FIBER_FC
fiber_fc::ExecutorStats test_executor_stats;
#endif
#endif

#include <vector>

#ifdef USE_ARGOBOTS
#ifdef ABT_SINGLE_POOL
#include "abt_helpers/single_pool_task_runner.hpp"
using AbtTaskRunner = SinglePoolTaskRunner;
#else
#include "abt_helpers/shared_pool_task_runner.hpp"
using AbtTaskRunner = SharedPoolTaskRunner;
#endif

void abt_thread_routine(void* args_ptr) {
    auto* thread_loop = reinterpret_cast<ThreadLoop*>(args_ptr);
    thread_loop->run();
}
#endif

// Only the test phase is retained; histogram storage is never serialized.
LatencyHistograms test_latency;

void execute(globals_t* g, Parameters* parameters) {
    std::thread** threads = new std::thread*[MAX_THREADS_POW2]; 
    ThreadLoop** thread_loops = parameters->get_workload(g, g->rngs);
    const bool measure_latency = LATENCY_ENABLED && parameters == g->benchParameters->test;
    if (measure_latency) {
        test_latency = {};
        for (size_t i = 0; i < parameters->get_num_threads(); ++i) {
            thread_loops[i]->measureLatency = true;
            for (auto& histogram : thread_loops[i]->latency) histogram.prepare();
        }
    }

#if defined(USE_BOOST_FIBERS) || defined(USE_ARGOBOTS) 
    const int total_fibers = parameters->get_num_threads();
    const int g_num_os_threads = parameters->get_num_os_threads();
    const int num_os_threads    = g_num_os_threads;
    // const int fibers_per_thread = (num_os_threads > 0)
    //                                  ? (total_fibers / num_os_threads)
    //                                  : total_fibers;
    const int fibers_per_thread = (num_os_threads > 1)
                                    ? (total_fibers / num_os_threads)
                                    : total_fibers;

    std::cout << "execute: total_fibers=" << total_fibers
             << " num_os_threads=" << num_os_threads
             << " fibers_per_thread=" << fibers_per_thread << "\n";

    g_max_threads = total_fibers;         
#endif

    std::cout << "MAX_THREADS=" << g_max_threads << std::endl;
    ////////////////////////////////////

#ifndef USE_BOOST_FIBERS
    SOFTWARE_BARRIER;
    g->startTime = std::chrono::high_resolution_clock::now();
    g->startClockTicks = get_server_clock();
    SOFTWARE_BARRIER;
    printUptimeStampForPERF("START");
#ifdef MEASURE_TIMELINE_STATS
    ___timeline_use = 1;
#endif
#endif

#ifdef USE_BOOST_FIBERS
    std::cout << "BOOST_FIBERS WILL BE USED...\n";

    std::atomic<bool> stop_background{false};
    std::atomic<size_t> background_ready{0};
    std::vector<uint64_t> background_iterations(BENCH_BACKGROUND_FIBERS, 0);
    std::vector<uint64_t> background_checksums(BENCH_BACKGROUND_FIBERS, 0);
    std::vector<boost::fibers::fiber> background;
    for (size_t i = 0; i < BENCH_BACKGROUND_FIBERS; ++i) {
        background.emplace_back([&, i] {
            fiber_fc::set_role(fiber_fc::Role::Background);
            background_ready.fetch_add(1);
            g->wait_for_start();
            uint64_t state = i + 1;
            while (!stop_background.load(std::memory_order_relaxed)) {
                // Fixed nonzero work, independent of previous aggregate results.
                for (size_t j = 0; j < 1000; ++j) {
                    state ^= state << 13;
                    state ^= state >> 7;
                    state ^= state << 17;
                }
                ++background_iterations[i];
                boost::this_fiber::yield();
            }
            background_checksums[i] = state;
        });
    }
    std::vector<boost::fibers::fiber> fibers;
    fibers.reserve(total_fibers);
    for (int i = 0; i < total_fibers; ++i) {
        fibers.emplace_back([&, i] {
            fiber_fc::set_role(fiber_fc::Role::Client);
            thread_loops[i]->run();
        });
    }
    while (g->running.load() < total_fibers || background_ready.load() < BENCH_BACKGROUND_FIBERS)
        boost::this_fiber::yield();

    const bool test_phase = parameters == g->benchParameters->test;
    if (test_phase && fiber_scheduler_group) fiber_scheduler_group->begin_measurement();
#ifdef USE_FIBER_FC
    if (test_phase) g->dsAdapter->begin_measurement();
#endif
    // Initialization and fiber creation are outside the measured interval.
    g->startTime = std::chrono::high_resolution_clock::now();
    g->startClockTicks = get_server_clock();
    printUptimeStampForPERF("START");
#ifdef MEASURE_TIMELINE_STATS
    ___timeline_use = 1;
#endif
    parameters->stopCondition->start(total_fibers);
    g->release_start();
    for (auto& fiber : fibers) fiber.join();
    stop_background.store(true, std::memory_order_relaxed);
    for (auto& fiber : background) fiber.join();
    g_coro_work_iterations = 0;
    uint64_t background_checksum = 0;
    for (size_t i = 0; i < background.size(); ++i) {
        g_coro_work_iterations += background_iterations[i];
        background_checksum ^= background_checksums[i];
    }
    std::cout << "background_checksum=" << background_checksum << std::endl;
    if (test_phase && fiber_scheduler_group) test_scheduler_stats = fiber_scheduler_group->end_measurement();
#ifdef USE_FIBER_FC
    if (test_phase) test_executor_stats = g->dsAdapter->end_measurement();
#endif

#endif

#ifdef USE_ARGOBOTS
    std::cout << "ARGOBOTS WILL BE USED...\n";

    parameters->stopCondition->start(parameters->get_num_threads());
    g->start = true;
    __sync_synchronize();
    SOFTWARE_BARRIER;


    std::cout << "initing " << num_os_threads << " OS threads × " << fibers_per_thread << " fibers each...\n";

    AbtTaskRunner task_runner(BENCH_CORES, num_os_threads, static_cast<int>(parameters->get_num_threads()));
    task_runner.run_threads(abt_thread_routine, thread_loops);

    std::cout << "done initiating...\n";
    task_runner.join_all_threads([&](int i) {
    });

    g_coro_work_iterations = 0;
    std::cout << "finished (multi-thread mode)\n";   
#endif

#ifdef USE_OS
    g_max_threads = parameters->get_num_threads(); 
    std::cout << "OS THREADS (" << parameters->get_num_threads() << ") WILL BE USED...\n";
    // std::cout << "binding threads...\n";
    // binding_setCustom(parameters->get_pin());
    // bind_threads(parameters->get_num_threads());

    std::cout << "creating threads...\n";
    
    for (int i = 0; i < parameters->get_num_threads(); ++i) {
        threads[i] = new std::thread(&ThreadLoop::run, thread_loops[i]);
    }

    std::cout << "All threads created...\n";

    while (g->running < parameters->get_num_threads()) {
        TRACE COUTATOMIC("main thread: waiting for threads to START running=" << g->running
                                                                              << std::endl);
    }  // wait for all threads to be ready

    std::cout << "All threads are ready...\n";

    parameters->stopCondition->start(parameters->get_num_threads());
    g->start = true;
    SOFTWARE_BARRIER;

    std::cout << "Joining OS threads\n";
    for (size_t i = 0; i < parameters->get_num_threads(); ++i) {
        threads[i]->join();
    }    
#endif

    SOFTWARE_BARRIER;
    g->done = true;
    __sync_synchronize();
    g->endTime = std::chrono::high_resolution_clock::now();
    __sync_synchronize();
    printUptimeStampForPERF("END")

    // TODO TIME_IS_UP
#if defined TIME_IS_UP
        DEBUG_PRINT_ARENA_STATS;
    COUTATOMIC(std::endl);
    COUTATOMIC(toStringBigStage("TIME IS UP"))
    COUTATOMIC(std::endl);

    const long MAX_NAPPING_MILLIS = (parameters->MAXKEY > 5e7 ? 120000 : 30000);
    g->elapsedMillis = duration_cast<milliseconds>(g->endTime - g->startTime).count();
    g->elapsedMillisNapping = 0;
    while (g->running > 0 && g->elapsedMillisNapping < MAX_NAPPING_MILLIS) {
        nanosleep(&tsNap, NULL);
        g->elapsedMillisNapping =
            duration_cast<milliseconds>(high_resolution_clock::now() - g->startTime).count() -
            g->elapsedMillis;
    }

    if (g->running > 0) {
        COUTATOMIC(std::endl);
        COUTATOMIC("Validation FAILURE: "
                   << g->running
                   << " non-terminating thread(s) [did we exhaust physical memory and experience "
                      "excessive slowdown due to swap mem?]"
                   << std::endl);
        COUTATOMIC(std::endl);
        COUTATOMIC("elapsedMillis=" << g->elapsedMillis << " elapsedMillisNapping="
                                    << g->elapsedMillisNapping << std::endl);

        if (g->dsAdapter->validateStructure()) {
            std::cout << "Structural validation OK" << std::endl;
        } else {
            std::cout << "Structural validation FAILURE." << std::endl;
        }

#if defined USE_GSTATS && defined OVERRIDE_PRINT_STATS_ON_ERROR
        GSTATS_PRINT;
        std::cout << std::endl;
#endif

        g->dsAdapter->printSummary();
#ifdef RQ_DEBUGGING_H
        DEBUG_VALIDATE_RQ(TOTAL_THREADS);
#endif
        exit(-1);
    }
#endif

    g->elapsedMillis =
        std::chrono::duration_cast<std::chrono::milliseconds>(g->endTime - g->startTime).count();

    if (measure_latency) {
        for (size_t i = 0; i < parameters->get_num_threads(); ++i) {
            for (size_t kind = 0; kind < test_latency.size(); ++kind)
                test_latency[kind].merge(thread_loops[i]->latency[kind]);
            thread_loops[i]->latency = {}; // Release per-worker storage after joining.
        }
    }

    parameters->stopCondition->clean();
    delete[] threads;
    delete[] thread_loops;
    binding_deinit();

    g->start = false;
    g->done = false;
}

#ifdef USE_BOOST_FIBERS
static std::vector<std::thread> workers;
static bool keep_alive = true;
static std::mutex mtx_count{};
static boost::fibers::condition_variable_any worker_terminate_cv{};
typedef std::unique_lock<std::mutex> lock_type;


void print_thread() {
    std::ostringstream buffer;
    buffer << "thread started " << std::this_thread::get_id() << std::endl;
    std::cout << buffer.str() << std::flush;    
}

void await_termintation() {
    lock_type lk(mtx_count);
    worker_terminate_cv.wait(lk, [](){ return !keep_alive; });
}

void configure_fiber_scheduler([[maybe_unused]] std::uint32_t thread_cnt, [[maybe_unused]] size_t worker_id) {
#if FIBER_FC_SCHEDULER_MODE != 0
    boost::fibers::use_scheduling_algorithm<fiber_fc::WorkStealing>(fiber_scheduler_group, worker_id);
#elif defined(BOOST_FIBERS_SHARED_WORK)
    boost::fibers::use_scheduling_algorithm<boost::fibers::algo::shared_work>();
#else
    boost::fibers::use_scheduling_algorithm< boost::fibers::algo::work_stealing >(thread_cnt);
#endif
}

void init_fiber_worker(std::uint32_t thread_cnt, size_t worker_id, std::uint32_t cpu_id) {
    print_thread();
    boost::fibers::numa::pin_thread(cpu_id);
    configure_fiber_scheduler(thread_cnt, worker_id);
    await_termintation();
}

void init_numa_work_stealing_thread(
    std::uint32_t cpu_id,
    std::uint32_t node_id,
    std::vector<boost::fibers::numa::node> const& topo
) {
    print_thread();
    // thread registers itself at work-stealing scheduler
    boost::fibers::use_scheduling_algorithm< boost::fibers::numa::algo::work_stealing>(cpu_id, node_id, topo);
    await_termintation();
}

void construct_fiber_workers(size_t fiber_workers_cnt) {
#if FIBER_FC_SCHEDULER_MODE != 0
    fiber_scheduler_group = std::make_shared<fiber_fc::SchedulerGroup>(fiber_workers_cnt,
        FIBER_FC_SCHEDULER_MODE == 2, FIBER_FC_DETAILED_STATS != 0);
#endif
#if defined(BOOST_FIBERS_SHARED_WORK)
    std::cout << "SHARED WORK SCHED WITH WORKERS=" << fiber_workers_cnt << std::endl;
#else
    std::cout << "WORK STEALING SCHED WITH WORKERS=" << fiber_workers_cnt << std::endl;
#endif
    std::cout << "FIBER_CPUS=" << nlohmann::json(fiber_cpu_ids).dump() << std::endl;
    for (size_t i = 1; i < fiber_workers_cnt; ++i) {
        workers.emplace_back(init_fiber_worker, fiber_workers_cnt, i, fiber_cpu_ids[i]);
    }
    configure_fiber_scheduler(fiber_workers_cnt, 0);
}

void construct_numa_work_stealing_workers() {
    std::cout << "NUMA WORK STEALING SCHED" << std::endl;
    
    // evaluate the NUMA topology
    std::vector<boost::fibers::numa::node> topo = boost::fibers::numa::topology();
    // start-thread runs on NUMA-node `0`
    auto node = topo[0];
    // start-thread is pinnded to first cpu ID in the list of logical cpus of NUMA-node `0`
    auto start_cpu_id = *node.logical_cpus.begin();
    for (auto& node : topo) {
        for (std::uint32_t cpu_id : node.logical_cpus) {
            // exclude start-thread
            if (start_cpu_id != cpu_id) {
                // spawn thread
                workers.emplace_back(init_numa_work_stealing_thread, cpu_id, node.id, std::cref(topo));
            }
        }
    }
    // start-thread registers itself on work-stealing scheduler
    boost::fibers::use_scheduling_algorithm<boost::fibers::numa::algo::work_stealing>(start_cpu_id, node.id, topo);
}


void destruct_workers() {
    {
        lock_type lk(mtx_count);
        keep_alive = false;
    }
    worker_terminate_cv.notify_all();
    for (auto& t : workers) {
        t.join();
    }
}
#endif

void run(globals_t* g) {
    int total_threads = g->benchParameters->get_total_threads();

    using namespace std::chrono;
    papi_init_program(total_threads);

    int max_os_threads = std::max({
        g->benchParameters->prefill->get_num_os_threads(),
        g->benchParameters->warmUp->get_num_os_threads(),
        g->benchParameters->test->get_num_os_threads()
    });
    std::cout << "MAX OS THREADS = " << max_os_threads << std::endl;
#ifdef USE_BOOST_FIBERS
// #ifdef USE_FIBERS_NUMA
//     construct_numa_work_stealing_workers();
// #else
    construct_fiber_workers(max_os_threads);
//#endif    
#endif

#ifdef USE_ARGOBOTS
    std::cout << "Argobots mode on. Work-stealing sched will be used\n";
#endif

#ifdef USE_OS
    std::cout << "OS sched will be used\n";
#endif    

#ifdef KEY_DEPTH_TOTAL_STAT
    key_depth_total_sum__ = 0;
    key_depth_total_cnt__ = 0;
#endif

#ifdef KEY_DEPTH_STAT
    key_depth_sum__ = new int64_t[g->KEY_MAX + 1];
    key_depth_cnt__ = new int64_t[g->KEY_MAX + 1];
#endif

#ifdef KEY_SEARCH_TOTAL_STAT
    key_search_total_iters_cnt__ = 0;
    key_search_total_cnt__ = 0;
#endif

    // create the actual data structure
    create_data_structure(g);

    INIT_ALL;

#ifdef CALL_DEBUG_GC
    g->dsAdapter->debugGCSingleThreaded();
#endif

    DEBUG_PRINT_ARENA_STATS;
    COUTATOMIC(std::endl);
    COUTATOMIC(to_string_big_stage("BEGIN RUNNING"))
    COUTATOMIC(std::endl);

    /**
     * PREFILL STAGE
     */
    if (g->benchParameters->prefill->get_num_threads() != 0) {
        COUTATOMIC(to_string_stage("Prefill stage"))

        execute(g, g->benchParameters->prefill);

        {
            // print prefilling status information
            using namespace std::chrono;
            const int64_t total_updates =
                GSTATS_OBJECT_NAME.get_sum<int64_t>(num_inserts) +
                GSTATS_OBJECT_NAME.get_sum<int64_t>(num_removes)
                #if defined(USE_STACK_OPERATIONS) || defined(USE_QUEUE_OPERATIONS)
                + GSTATS_OBJECT_NAME.get_sum<int64_t>(num_pops) 
                + GSTATS_OBJECT_NAME.get_sum<int64_t>(num_pushes)
                #endif
                ;
            g->curKeySum += GSTATS_OBJECT_NAME.get_sum<int64_t>(key_checksum);
            g->curSize += GSTATS_OBJECT_NAME.get_sum<int64_t>(num_successful_inserts) -
                          GSTATS_OBJECT_NAME.get_sum<int64_t>(num_successful_removes);
            auto elapsed_millis = duration_cast<milliseconds>(g->endTime - g->startTime).count();
            COUTATOMIC("finished prefilling to size "
                       << g->curSize  // << " for expected size "// << expectedSize
                       << " keysum=" << g->curKeySum << ", performing " << total_updates
                       << " updates; total_prefilling_elapsed_ms=" << elapsed_millis << " ms)"
                       << std::endl)
            std::cout << "prefill_millis=" << elapsed_millis << std::endl;
            GSTATS_CLEAR_ALL;

            // print total prefilling time
            g->dsAdapter->printSummary();  ///////// debug
        }

    } else {
        COUTATOMIC(to_string_stage("Without Prefill stage"))
    }

    /**
     * WARM UP STAGE
     */
    if (g->benchParameters->warmUp->get_num_threads() != 0) {
        COUTATOMIC(to_string_stage("WarmUp stage"))

        execute(g, g->benchParameters->warmUp);

        // print warm up status information
        using namespace std::chrono;
        const int64_t total_updates = GSTATS_OBJECT_NAME.get_sum<int64_t>(num_inserts) +
                                       GSTATS_OBJECT_NAME.get_sum<int64_t>(num_removes);
        g->curKeySum += GSTATS_OBJECT_NAME.get_sum<int64_t>(key_checksum);
        g->curSize += GSTATS_OBJECT_NAME.get_sum<int64_t>(num_successful_inserts) -
                      GSTATS_OBJECT_NAME.get_sum<int64_t>(num_successful_removes);
        auto now = high_resolution_clock::now();
        auto elapsed_millis = duration_cast<milliseconds>(g->endTime - g->startTime).count();
        COUTATOMIC("finished warm up to size "
                   << g->curSize  // << " for expected size "// << expectedSize
                   << " keysum=" << g->curKeySum << ", performing " << total_updates
                   << " updates; total_prefilling_elapsed_ms=" << elapsed_millis << " ms)"
                   << std::endl)
        std::cout << "warm up millis=" << elapsed_millis << std::endl;
        GSTATS_CLEAR_ALL;
    } else {
        COUTATOMIC(to_string_stage("Without WarmUp stage"))
    }

    /**
     * TEST STAGE
     */

    std::cout << to_string_stage("Test stage");

    execute(g, g->benchParameters->test);

    COUTATOMIC(std::endl);
    COUTATOMIC(to_string_big_stage("END RUNNING"))
    COUTATOMIC(std::endl);

    COUTATOMIC(((g->elapsedMillis + g->elapsedMillisNapping) / 1000.) << "s" << std::endl);

    papi_deinit_program();
    DEINIT_ALL;
}

void print_execution_time(globals_t* g) {
    auto program_execution_elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::high_resolution_clock::now() - g->programExecutionStartTime)
            .count();
    std::cout << "total_execution_walltime=" << (program_execution_elapsed / 1000.) << "s"
              << std::endl;
}

void print_output(globals_t* g, bool detail_stats = true) {
    std::cout << "PRODUCING OUTPUT" << std::endl;

#ifdef KEY_DEPTH_TOTAL_STAT
    std::cout << "\nKEY_DEPTH_TOTAL_STAT START" << std::endl;
    if (key_depth_total_cnt__ > 0) {
        std::cout << "TOTAL_ACCESSES=" << key_depth_total_cnt__ << '\n';
        std::cout << "TOTAL_AVG_DEPTH="
                  << (key_depth_total_sum__ / static_cast<double>(key_depth_total_cnt__)) << '\n';
    }
    std::cout << "KEY_DEPTH_TOTAL_STAT END" << std::endl;
#endif

#ifdef KEY_DEPTH_STAT
    std::cout << "\nKEY_DEPTH_STAT START" << std::endl;
    for (int key = g->KEY_MIN; key <= g->KEY_MAX; ++key) {
        if (key_depth_cnt__[key] == 0) {
            continue;
        }
        std::cout << "KEY=" << key << "; ";
        std::cout << "ACCESSES=" << key_depth_cnt__[key] << "; ";
        std::cout << "AVG_DEPTH="
                  << (key_depth_sum__[key] / static_cast<double>(key_depth_cnt__[key])) << ";\n";
    }
    std::cout << "KEY_DEPTH_STAT END" << std::endl;
#endif

#ifdef KEY_SEARCH_TOTAL_STAT
    std::cout << "\nKEY_SEARCH_TOTAL_STAT START" << std::endl;
    if (key_search_total_cnt__ > 0) {
        std::cout << "TOTAL_SEARCH_ITERS=" << key_search_total_iters_cnt__ << '\n';
        std::cout << "TOTAL_SEARCH_CNT=" << key_search_total_cnt__ << '\n';
        std::cout << "AVG_SEARCH_ITERS="
                  << (key_search_total_iters_cnt__ / static_cast<double>(key_search_total_cnt__))
                  << '\n';
    }
    std::cout << "KEY_SEARCH_TOTAL_STAT END" << std::endl;
#endif

#ifdef USE_TREE_STATS
    auto timeBeforeTreeStats = std::chrono::high_resolution_clock::now();
    auto treeStats = g->dsAdapter->createTreeStats(g->KEY_MIN, g->KEY_MAX);
    auto timeAfterTreeStats = std::chrono::high_resolution_clock::now();
    auto elapsedTreeStats = std::chrono::duration_cast<std::chrono::milliseconds>(
                                timeAfterTreeStats - timeBeforeTreeStats)
                                .count();
    std::cout << std::endl;
    std::cout << "tree_stats_computeWalltime=" << (elapsedTreeStats / 1000.) << "s" << std::endl;
    std::cout << std::endl;
    // std::cout<<"size_nodes="<<
    if (treeStats)
        std::cout << treeStats->toString() << std::endl;
#endif
    g->dsAdapter->printSummary();  // can put this before GSTATS_PRINT to help some hacky debug code
                                   // in reclaimer_ebr_token route some information to GSTATS_ to be
                                   // printed. not a big deal, though.

#ifdef USE_GSTATS
    GSTATS_COMPUTE_STATS;
    if (detail_stats) {
        GSTATS_PRINT;
        std::cout << std::endl;
    }
#endif

    int64_t threads_key_sum = 0;
    int64_t threads_size = 0;

#ifdef USE_GSTATS
    {
        threads_key_sum = GSTATS_GET_STAT_METRICS(key_checksum, TOTAL)[0].sum + g->curKeySum;
//        threadsSize = GSTATS_GET_STAT_METRICS(size_checksum, TOTAL)[0].sum + g->curSize;
#ifdef USE_TREE_STATS
        int64_t dsKeySum = (treeStats) ? treeStats->getSumOfKeys() : threadsKeySum;
        int64_t dsSize = (treeStats) ? treeStats->getKeys() : -1;  // threadsSize;
#endif
        std::cout << "threads_final_keysum=" << threads_key_sum << std::endl;
//         std::cout<<"threads_final_size="<<threadsSize<<std::endl;
#ifdef USE_TREE_STATS
        std::cout << "final_keysum=" << dsKeySum << std::endl;
        std::cout << "final_size=" << dsSize << std::endl;
        if (threadsKeySum == dsKeySum) {  // && threadsSize == dsSize) {
            std::cout << "validate_result=success" << std::endl;
            std::cout << "Validation OK." << std::endl;
            if (treeStats == NULL)
                std::cout << "**** WARNING: VALIDATION WAS ACTUALLY _SKIPPED_ AS THIS DS DOES NOT "
                             "SUPPORT IT!"
                          << std::endl;
        } else {
            std::cout << "validate_result=fail" << std::endl;
            std::cout << "Validation FAILURE: threadsKeySum=" << threadsKeySum
                      << " dsKeySum=" << dsKeySum
                      << /*" threadsSize="<<threadsSize<<*/ " dsSize=" << dsSize << std::endl;
            // std::cout<<"Validation comment: data structure is "<<(dsSize > threadsSize ? "LARGER"
            // : "SMALLER")<<" than it should be according to the operation return
            // values"<<std::endl;
            printExecutionTime(g);
            exit(-1);
        }
#endif
    }
#endif

#if !defined SKIP_VALIDATION
    if (g->dsAdapter->validateStructure()) {
        std::cout << "Structural validation OK." << std::endl;
    } else {
        std::cout << "Structural validation FAILURE." << std::endl;
        print_execution_time(g);
        exit(-1);
    }
#endif

    int64_t total_all = 0;

#ifdef USE_GSTATS
    {
        Statistic statistic = get_statistic(g->elapsedMillis);
        statistic.print_total_statistic(true);
        total_all = statistic.totalAll;
    }
#endif

    COUTATOMIC(indented_title_with_data("elapsed milliseconds", g->elapsedMillis, 1, 32))
    COUTATOMIC(
        indented_title_with_data("napping milliseconds overtime", g->elapsedMillisNapping, 1, 32))
    COUTATOMIC(std::endl);

    //    g->dsAdapter->printSummary();

    // free ds
#if !defined NO_CLEANUP_AFTER_WORKLOAD
    std::cout << "begin delete ds..." << std::endl;
    if (g->benchParameters->range > 10000000) {
        std::cout << "    SKIPPING deletion of data structure to save time! (because key range is "
                     "so large)"
                  << std::endl;
    } else {
        delete g->dsAdapter;
    }
    std::cout << "end delete ds." << std::endl;
#endif
#ifdef KEY_DEPTH_STAT
    delete[] key_depth_sum__;
    delete[] key_depth_cnt__;
#endif
    papi_print_counters(total_all);
#ifdef USE_TREE_STATS
    if (treeStats)
        delete treeStats;
#endif

#if !defined NDEBUG
    std::cout << "WARNING: NDEBUG is not defined, so experiment results may be affected by "
                 "assertions and debug code."
              << std::endl;
#endif
#if defined MEASURE_REBUILDING_TIME || defined MEASURE_TIMELINE_STATS || defined RAPID_RECLAMATION
    std::cout << "WARNING: one or more of MEASURE_REBUILDING_TIME | MEASURE_TIMELINE_STATS | "
                 "RAPID_RECLAMATION are defined, which *may* affect experiments results."
              << std::endl;
#endif
}

template <typename T>
T* parse_json_file(const std::string& file_name) {
    std::ifstream fin;
    fin.open(file_name);

    nlohmann::json j = nlohmann::json::parse(fin);
    T* t = new T(j);

    fin.close();
    return t;
}

template <typename T>
void write_json_file(const std::string& file_name, T& t) {
    std::ofstream fout;
    fout.open(file_name);

    nlohmann::json j = t;

    fout << j.dump(4);

    fout.close();
}

int main(int argc, char** argv) {
    printUptimeStampForPERF("MAIN_START");

#ifdef USE_BOOST_FIBERS
    std::cout << "DEFINED USE_BOOST_FIBERS" << std::endl;
#endif 

#ifdef USE_ARGOBOTS
    std::cout << "DEFINED USE_ARGOBOTS" << std::endl;
#endif

#ifdef USE_OS
    std::cout << "DEFINED USE_ARGOBOTS" << std::endl;
#endif

    std::cout << "binary=" << argv[0] << std::endl;

    BenchParameters* bench_parameters = new BenchParameters();
    Parameters* test = nullptr;
    Parameters* warm_up = nullptr;
    Parameters* prefill = nullptr;
    int64_t range = -1;

    ParseArgument args = ParseArgument(argc, argv).next();
    bool detail_stats = false;
    bool create_default_prefill = false;
    bool result_statistic_to_file = false;
    std::string result_statistic_file_name;

    while (args.has_next()) {
        if (strcmp(args.get_current(), "-json-file") == 0) {
            delete bench_parameters;
            bench_parameters = parse_json_file<BenchParameters>(args.get_next());
        } else if (strcmp(args.get_current(), "-fiber-cpus") == 0) {
#ifdef USE_BOOST_FIBERS
            if (args.pointer + 1 >= args.length || !*args.args[args.pointer + 1]) {
                std::cerr << "-fiber-cpus requires a CPU list, e.g. 16-31" << std::endl;
                return 2;
            }
            fiber_cpu_specification = args.get_next();
#else
            std::cerr << "-fiber-cpus is only supported by the Boost Fiber build" << std::endl;
            return 2;
#endif
        } else if (strcmp(args.get_current(), "-result-file") == 0) {
            result_statistic_to_file = true;
            result_statistic_file_name = args.get_next();
        } else if (strcmp(args.get_current(), "-detail-stats") == 0) {
            detail_stats = true;
        } else if (strcmp(args.get_current(), "-prefill") == 0) {
            prefill = parse_json_file<Parameters>(args.get_next());
        } else if (strcmp(args.get_current(), "-warm-up") == 0) {
            warm_up = parse_json_file<Parameters>(args.get_next());
        } else if (strcmp(args.get_current(), "-test") == 0) {
            test = parse_json_file<Parameters>(args.get_next());
        } else if (strcmp(args.get_current(), "-range") == 0) {
            range = atoll(args.get_next());
        } else if (strcmp(args.get_current(), "-create-default-prefill") == 0) {
            create_default_prefill = true;
        } else {
            std::cerr << "Unexpected option: " << args.get_current() << "\nindex: " << args.pointer
                      << ". Ignoring..." << std::endl;
        }
        args.next();
    }

    if (prefill != nullptr) {
        bench_parameters->set_prefill(prefill);
    }
    if (test != nullptr) {
        bench_parameters->set_test(test);
    }
    if (warm_up != nullptr) {
        bench_parameters->set_warm_up(warm_up);
    }
    if (range != -1) {
        bench_parameters->set_range(range);
    }
    if (create_default_prefill) {
        if (prefill == nullptr) {
            bench_parameters->create_default_prefill();
        } else {
            std::cerr << "WARNING: The \'-prefill\' argument was already specified. Ignoring...\n";
        }
    }

#ifdef USE_BOOST_FIBERS
    try {
        const auto carriers = std::max({bench_parameters->prefill->get_num_os_threads(),
            bench_parameters->warmUp->get_num_os_threads(), bench_parameters->test->get_num_os_threads()});
        fiber_cpu_ids = fiber_affinity::select_cpus(fiber_cpu_specification, carriers,
                                                   fiber_affinity::allowed_cpus());
        // Pin before allocating benchmark state, then let each carrier select
        // its own CPU. Scheduler IDs remain dense: 0 .. carriers-1.
        boost::fibers::numa::pin_thread(fiber_cpu_ids.front());
    } catch (const std::exception& error) {
        std::cerr << "Invalid Boost Fiber CPU binding: " << error.what() << std::endl;
        return 2;
    }
#endif

    // print used args
    PRINTS(DS_TYPENAME)
    PRINTS(FIND_FUNC)
    PRINTS(INSERT_FUNC)
    PRINTS(ERASE_FUNC)
    PRINTS(GET_FUNC)
    PRINTS(RQ_FUNC)
    PRINTS(RECLAIM)
    PRINTS(ALLOC)
    PRINTS(POOL)
    PRINTS(MAX_THREADS_POW2)
    PRINTS(CPU_FREQ_GHZ)

    std::cout << "\ninitialization of parameters...\n";

    bench_parameters->init();

    std::cout << std::endl;

    COUTATOMIC(to_string_big_stage("BENCH PARAMETERS"))

    std::cout << std::endl;

    std::cout << bench_parameters->to_string();

    std::cout << std::endl;

    globals_t* g = new globals_t(bench_parameters);

    g->programExecutionStartTime = std::chrono::high_resolution_clock::now();

    // print object sizes, to help debugging/sanity checking memory layouts
    g->dsAdapter->printObjectSizes();

    /******************************************************************************
     * Perform the actual creation of all GSTATS global statistics trackers that
     * have been defined over all files #included.
     *
     * This includes the statistics trackers defined in define_global_statistics.h
     * as well any that were setup by a particular data structure / allocator /
     * reclaimer / pool / library that was #included above.
     *
     * This is a manually constructed list that you are free to add to if you
     * create, e.g., your own data structure specific statistics trackers.
     * They will only be included / printed when your data structure is active.
     *****************************************************************************/
    std::cout << std::endl;

#ifdef GSTATS_HANDLE_STATS_BROWN_EXT_IST_LF
    GSTATS_HANDLE_STATS_BROWN_EXT_IST_LF(__CREATE_STAT);
#endif
#ifdef GSTATS_HANDLE_STATS_POOL_NUMA
    GSTATS_HANDLE_STATS_POOL_NUMA(__CREATE_STAT);
#endif
#ifdef GSTATS_HANDLE_STATS_RECLAIMERS_WITH_EPOCHS
    GSTATS_HANDLE_STATS_RECLAIMERS_WITH_EPOCHS(__CREATE_STAT);
#endif
#ifdef GSTATS_HANDLE_STATS_USER
    GSTATS_HANDLE_STATS_USER(__CREATE_STAT);
#endif
    GSTATS_CREATE_ALL;
    std::cout << std::endl;

    run(g);
#ifdef USE_FIBER_FC
    g->dsAdapter->shutdown(); // also when print_output skips deleting a large DS
#endif
    print_output(g, detail_stats);

    if (result_statistic_to_file) {
        nlohmann::json json;
        GSTATS_JSON(json);
        json["bench_yield_every"] = BENCH_YIELD_EVERY;
#ifdef USE_BOOST_FIBERS
        auto& scheduler = json["fiber_scheduler"];
        if (fiber_scheduler_group) scheduler = fiber_fc::scheduler_json(test_scheduler_stats);
#if defined(BOOST_FIBERS_SHARED_WORK)
        scheduler["mode"] = "shared_work";
#else
        scheduler["mode"] = FIBER_FC_SCHEDULER_MODE == 0 ? "native" :
            (FIBER_FC_SCHEDULER_MODE == 1 ? "control" : "age");
#endif
        scheduler["carriers"] = workers.size() + 1;
        scheduler["cpu_ids"] = fiber_cpu_ids;
        scheduler["background_fibers"] = BENCH_BACKGROUND_FIBERS;
        scheduler["detailed_stats"] = FIBER_FC_DETAILED_STATS != 0;
#ifdef USE_FIBER_FC
        auto& fc = json["fiber_fc"];
        fc = fiber_fc::executor_json(test_executor_stats);
        fc["max_batch_size"] = FIBER_FC_BATCH_SIZE;
        fc["check_every"] = FIBER_FC_CHECK_EVERY;
        fc["ready_wait_ns"] = FIBER_FC_READY_WAIT_NS;
        fc["adaptive"] = FIBER_FC_ADAPTIVE != 0;
        fc["executor"] = FIBER_FC_MAILBOX ? "mailbox" : "promise";
        fc["service_pinned"] = FIBER_FC_PIN_SERVICE != 0;
        fc["detailed_stats"] = FIBER_FC_DETAILED_STATS != 0;
        fc["adaptive_wait_source"] = "local_ready_since";
#endif
#endif
        // Reuse completed-operation counters; no extra instrumentation or yields.
        std::vector<uint64_t> operations;
        if (json.contains("sum_num_operations_by_thread"))
            operations = json["sum_num_operations_by_thread"].get<std::vector<uint64_t>>();
        const auto progress = summarize_worker_progress(
            operations, g->benchParameters->test->get_num_threads());
        json["worker_count"] = progress.worker_count;
        json["zero_progress_workers"] = progress.zero_progress_workers;
        json["zero_progress_percent"] = std::isfinite(progress.zero_progress_percent)
            ? nlohmann::json(progress.zero_progress_percent) : nlohmann::json(nullptr);
        json["jain_fairness"] = std::isfinite(progress.jain_fairness)
            ? nlohmann::json(progress.jain_fairness) : nlohmann::json(nullptr);
        json["work_iteration"] = g_coro_work_iterations;
        if (LATENCY_ENABLED) {
            auto& latency = json["latency_ns"];
            auto summary = [](const LatencyHistogram& histogram) {
                nlohmann::json result;
                auto number = [](double value) -> nlohmann::json {
                    return std::isfinite(value) ? nlohmann::json(value) : nlohmann::json(nullptr);
                };
                result["mean"] = number(histogram.mean());
                result["p95"] = number(histogram.percentile(95));
                result["p99"] = number(histogram.percentile(99));
                result["count"] = histogram.count();
                result["below_min_count"] = histogram.below_min();
                result["above_max_count"] = histogram.above_max();
                return result;
            };
            LatencyHistogram total;
            for (size_t kind = 0; kind < test_latency.size(); ++kind) {
                latency[LATENCY_OPERATION_NAMES[kind]] = summary(test_latency[kind]);
                total.merge(test_latency[kind]);
            }
            latency["all"] = summary(total);
        }
        write_json_file(result_statistic_file_name, json);
    }
#ifdef USE_BOOST_FIBERS    
    destruct_workers();
#endif    
    printUptimeStampForPERF("MAIN_END");
}
