cmake_minimum_required(VERSION 3.16)
project(Benchmark-v700)

set(CMAKE_CXX_STANDARD 20)
set(BENCH_DIR "microbench")
set(DS_DIR "ds")
set(BUILD_DIR "bin/")
set(RECLAIM ".debra")

option(ABT_SINGLE_POOL "Use one shared FIFO pool for all Argobots execution streams" OFF)
option(BOOST_FIBERS_SHARED_WORK "Use one shared work queue for Boost fibers" OFF)
set(FIBER_FC_SCHEDULER "native" CACHE STRING "Boost scheduler: native, control, age")
set_property(CACHE FIBER_FC_SCHEDULER PROPERTY STRINGS native control age)
set(FIBER_FC_EXECUTOR "promise" CACHE STRING "Delegation transport: promise or mailbox")
set_property(CACHE FIBER_FC_EXECUTOR PROPERTY STRINGS promise mailbox)
option(FIBER_FC_PIN_SERVICE "Keep a busy mailbox service fiber on its current carrier" OFF)
option(FIBER_FC_DETAILED_STATS "Measure executor and scheduler latency histograms" ON)
set(FIBER_FC_BATCH_SIZE "32" CACHE STRING "Maximum actions per service-fiber batch")
set(FIBER_FC_CHECK_EVERY "4" CACHE STRING "Check ready-fiber age after this many actions")
set(FIBER_FC_READY_WAIT_NS "50000" CACHE STRING "Ready-fiber age that ends an adaptive batch (ns)")
option(FIBER_FC_ADAPTIVE "Shorten batches when another local fiber has waited too long" OFF)
set(BENCH_BACKGROUND_FIBERS "0" CACHE STRING "Independent CPU-work fibers (Boost only)")
option(BUILD_FIBER_FC_TESTS "Build delegated FC correctness tests" OFF)

if (NOT FIBER_FC_SCHEDULER MATCHES "^(native|control|age)$")
    message(FATAL_ERROR "FIBER_FC_SCHEDULER must be native, control or age")
endif ()
if (NOT FIBER_FC_SCHEDULER STREQUAL "native" AND (NOT USE_BOOST_FIBERS OR BOOST_FIBERS_SHARED_WORK))
    message(FATAL_ERROR "The FC scheduler requires Boost fibers with shared_work disabled")
endif ()
if (FIBER_FC_ADAPTIVE AND FIBER_FC_SCHEDULER STREQUAL "native")
    message(FATAL_ERROR "Adaptive batches require the control or age scheduler")
endif ()
if (NOT FIBER_FC_EXECUTOR MATCHES "^(promise|mailbox)$")
    message(FATAL_ERROR "FIBER_FC_EXECUTOR must be promise or mailbox")
endif ()
if (FIBER_FC_PIN_SERVICE AND (NOT FIBER_FC_EXECUTOR STREQUAL "mailbox" OR FIBER_FC_SCHEDULER STREQUAL "native"))
    message(FATAL_ERROR "Service pinning requires the mailbox executor and control or age scheduler")
endif ()
foreach (limit FIBER_FC_BATCH_SIZE FIBER_FC_CHECK_EVERY FIBER_FC_READY_WAIT_NS)
    if (NOT "${${limit}}" MATCHES "^[1-9][0-9]*$" OR ${limit} GREATER 2147483647)
        message(FATAL_ERROR "${limit} must be a positive integer <= 2147483647")
    endif ()
endforeach ()
if (NOT BENCH_BACKGROUND_FIBERS MATCHES "^(0|[1-9][0-9]*)$" OR BENCH_BACKGROUND_FIBERS GREATER 8192)
    message(FATAL_ERROR "BENCH_BACKGROUND_FIBERS must be an integer in [0,8192]")
endif ()
set(FIBER_FC_SCHEDULER_MODE 0)
if (FIBER_FC_SCHEDULER STREQUAL "control")
    set(FIBER_FC_SCHEDULER_MODE 1)
elseif (FIBER_FC_SCHEDULER STREQUAL "age")
    set(FIBER_FC_SCHEDULER_MODE 2)
endif ()

# Application-level cooperative scheduling: 0 disables external yielding.
set(BENCH_YIELD_EVERY "0" CACHE STRING "Yield after K completed adapter operations per logical worker (0 disables)")
string(LENGTH "${BENCH_YIELD_EVERY}" BENCH_YIELD_EVERY_LENGTH)
if (NOT BENCH_YIELD_EVERY MATCHES "^(0|[1-9][0-9]*)$"
        OR BENCH_YIELD_EVERY_LENGTH GREATER 10
        OR BENCH_YIELD_EVERY GREATER 2147483647)
    message(FATAL_ERROR "BENCH_YIELD_EVERY must be an integer between 0 and 2147483647")
endif ()
message(STATUS "Benchmark external yield interval: ${BENCH_YIELD_EVERY}")

option(BUILD_BALANCE_EXPERIMENT "Build only the dynamic lightweight-thread load experiment" OFF)
if (BUILD_BALANCE_EXPERIMENT)
    include(microbench/balance/targets.cmake)
    return()
endif ()

#set(SOURCE_EXE main.cpp)
#set(CMAKE_CXX_FLAGS "-lpthread -ldl -mrtm")
list(APPEND CMAKE_CXX_FLAGS_LIST "-lpthread -ldl -mrtm ")
list(APPEND CXX_LIBS_LIST "pthread" "dl")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE INTERNAL "")
if(CMAKE_EXPORT_COMPILE_COMMANDS)
    set(CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES
      ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
endif()

### if libpapi is installed but you do not want to use it, invoke make with extra argument "has_libpapi=0"
execute_process(COMMAND "./${BENCH_DIR}/_check_lib.sh papi" OUTPUT_VARIABLE has_libpapi)
if (NOT ${has_libpapi} MATCHES "0")
    add_definitions("-DUSE_PAPI")
    list(APPEND CXX_LIBS_LIST "papi")
endif ()

### if libnuma is installed but you do not want to use it, invoke make with extra argument "has_libnuma=0"
execute_process(COMMAND "./${BENCH_DIR}/_check_lib.sh numa" OUTPUT_VARIABLE has_libnuma)
if (NOT ${has_libnuma} MATCHES "0")
    add_definitions("-DUSE_LIBNUMA")
    list(APPEND CXX_LIBS_LIST "numa")
endif ()

option(USE_ASAN "USE_ASAN" OFF)
if (USE_ASAN)
    add_definitions("-fsanitize=address" "-static-libasan")
endif ()

option(USE_ASSERTS "USE_ASSERTS" ON)
if (USE_ASSERTS)
    add_definitions("-DNDEBUG")
endif ()

option(USE_FOPENMP "USE_FOPENMP" ON)
if (USE_FOPENMP)
    find_package(OpenMP)
    list(APPEND CXX_LIBS_LIST "${OpenMP_CXX_FLAGS}")
endif ()

option(USE_TIMELINES "USE_TIMELINES" OFF)
if (USE_TIMELINES)
    add_definitions("-DMEASURE_TIMELINE_STATS")
endif ()

option(NO_OPTIMIZE "NO_OPTIMIZE" OFF)
if (NO_OPTIMIZE)
    add_definitions("-O0" "-fno-inline-functions" "-fno-inline")
else ()
    add_definitions("-O3")
endif ()

option(SKIP_VALIDATION "SKIP_VALIDATION" OFF)
if (SKIP_VALIDATION)
    add_definitions("-DSKIP_VALIDATION")
endif ()

if (USE_ARGOBOTS)
    add_compile_options(-ftls-model=initial-exec)
endif ()

# if (USE_STACK_OPERATIONS)
    # add_definitions("-DUSE_STACK_OPERATIONS")
# endif ()
# if (USE_QUEUE_OPERATIONS)
    # add_definitions("-DUSE_QUEUE_OPERATIONS")
# endif ()
set(QUEUE_DS
    # treiber_stack_fc_sleep
    # treiber_stack_fc_sleep_mcs
    # treiber_stack_sleep_mcs
    treiber_stack
    treiber_stack_yield_only
    treiber_stack_spin_only
    # treiber_stack_fast
    treiber_stack_fc
    treiber_stack_4fc
    treiber_stack_16fc
    treiber_stack_4fc_opt
    treiber_stack_fc_opt
    treiber_stack_fc_opt_comb_yield
    treiber_stack_fc_opt_backoff
    treiber_stack_fc_opt_backoff_4step
    treiber_stack_fc_opt_backoff_4step_comb_yield
    # stack_nasl_mcs
    stack_global_lock
    elimination_stack
    elimination_stack_opt
    
    queue_global_lock
    mcs_queue_fc
    mcs_queue_lf
    # michael_scott_queue_fc
    # michael_scott_queue_lf
)
if (USE_BOOST_FIBERS)
    list(APPEND QUEUE_DS stack_fiber_fc queue_fiber_fc)
endif ()

add_definitions("-DMAX_THREADS_POW2=2048"
        "-DMAX_COROUTINES_POW2=8192"
        "-DCPU_FREQ_GHZ=2.1"
        "-DMEMORY_STATS=if\(1\)"
        "-DMEMORY_STATS2=if\(0\)"
        "-std=c++20 -mcx16 -gdwarf"
        "-fno-omit-frame-pointer"
        "-DDEBRA_ORIGINAL_FREE"
        "-DKEY_DEPTH_TOTAL_STAT"
        "-DKEY_SEARCH_TOTAL_STAT"
        "-Wno-volatile"
        #"-DUSE_COROUTINES"
        "-DBENCH_CORES=16"
)

set(CMAKE_CXX_FLAGS ${CMAKE_CXX_FLAGS_LIST})
message(CMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS})

include_directories(.)
include_directories(common)
include_directories(common/atomic_ops)
include_directories(common/atomic_ops/atomic_ops)
include_directories(common/dcss)
include_directories(common/descriptors)
include_directories(common/kcas)
include_directories(common/papi)
include_directories(common/recordmgr)
include_directories(common/rlu)
include_directories(common/rq)
include_directories(common/rq/snapcollector)
include_directories(common/urcu)

include_directories(${BENCH_DIR})

find_package(Threads REQUIRED)

set(SOURCE_EXE ${BENCH_DIR}/main.cpp)

file(GLOB ADAPTERS ${DS_DIR}/*/adapter.h)
string(REGEX MATCHALL "\/[^\/]+\/adapter.h" RAW_DATA_STRUCTURES ${ADAPTERS})

foreach (DATA_STRUCTURE ${RAW_DATA_STRUCTURES})
    #    message(ADAPTER="${ADAPTER}")
    string(REPLACE "\/adapter.h" "" DS ${DATA_STRUCTURE})
    string(REPLACE "\/" "" DS ${DS})
    list(APPEND DATA_STRUCTURES ${DS})
endforeach ()

# Verlib
include_directories(ds/verlib_structs/include)

# ── LW THREADS ─────────────────────────────────────────────────────────────────────
if (USE_BOOST_FIBERS)
    # ── Boost ─────────────────────────────────────────────────────────────────────
    if (Boost_ROOT)
        message(STATUS "Boost: using custom path: ${Boost_ROOT}")
        set(Boost_NO_SYSTEM_PATHS ON)
    endif ()
    find_package(Boost REQUIRED COMPONENTS fiber fiber_numa)
    message(STATUS "Boost: found ${Boost_VERSION} at ${Boost_INCLUDE_DIRS}")
endif ()

if (USE_ARGOBOTS)
    include(external-cmake/argobots/argobots.cmake)
endif ()

# ── NASL ──────────────────────────────────────────────────────────────────────
if (NASL_ROOT)
    message(STATUS "NASL: using local path: ${NASL_ROOT}")
    set(NASL_LOCKS_INCLUDE_DIR        "${NASL_ROOT}/locks/include")
    set(NASL_FIBERS_BENCH_INCLUDE_DIR "${NASL_ROOT}/benchmarks/nasl-fibers-bench/include")

    foreach (_nasl_dir ${NASL_LOCKS_INCLUDE_DIR} ${NASL_FIBERS_BENCH_INCLUDE_DIR})
        if (NOT EXISTS "${_nasl_dir}")
            message(FATAL_ERROR "NASL: directory not found: ${_nasl_dir}\n"
                                "Check that NASL_ROOT points at the root of nasl-tools.")
        endif ()
    endforeach ()
else ()
    message(STATUS "NASL: NASL_ROOT not set — fetching from GitHub")
    include(FetchContent)
    FetchContent_Declare(
        nasl_tools
        GIT_REPOSITORY https://github.com/ITMO-PTDC-Team/nasl-tools.git
        GIT_TAG        main
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(nasl_tools)
    set(NASL_LOCKS_INCLUDE_DIR        "${nasl_tools_SOURCE_DIR}/locks/include")
    set(NASL_FIBERS_BENCH_INCLUDE_DIR "${nasl_tools_SOURCE_DIR}/benchmarks/nasl-fibers-bench/include")
endif ()
message(STATUS "NASL locks  : ${NASL_LOCKS_INCLUDE_DIR}")
message(STATUS "NASL fibers : ${NASL_FIBERS_BENCH_INCLUDE_DIR}")

add_subdirectory(${NASL_LOCKS_INCLUDE_DIR}/.. nasl)

foreach (DS ${QUEUE_DS})
    message(DS_DIR= "${DS_DIR}/${DS}")
    set(DS_RUN ${DS}${RECLAIM})

    if (USE_BOOST_FIBERS)
        add_executable(${DS_RUN} ${SOURCE_EXE} common/nasl/boost_fibers/yield.cpp)
        target_link_libraries(${DS_RUN} PUBLIC nasl Boost::fiber Boost::fiber_numa)
        target_compile_definitions(${DS_RUN} PRIVATE USE_BOOST_FIBERS)
        target_compile_definitions(${DS_RUN} PRIVATE
            FIBER_FC_SCHEDULER_MODE=${FIBER_FC_SCHEDULER_MODE}
            FIBER_FC_DETAILED_STATS=$<BOOL:${FIBER_FC_DETAILED_STATS}>
            BENCH_BACKGROUND_FIBERS=${BENCH_BACKGROUND_FIBERS})
        if (BOOST_FIBERS_SHARED_WORK)
            target_compile_definitions(${DS_RUN} PRIVATE BOOST_FIBERS_SHARED_WORK)
        endif ()
        if (USE_FIBERS_NUMA)
            target_compile_definitions(${DS_RUN} PRIVATE USE_FIBERS_NUMA)
        endif()
    elseif (USE_ARGOBOTS)
        add_executable(${DS_RUN} ${SOURCE_EXE} common/nasl/argobots/yield.cpp)
        target_link_libraries(${DS_RUN} PUBLIC nasl argobots)
        target_compile_definitions(${DS_RUN} PRIVATE USE_ARGOBOTS)
        if (ABT_SINGLE_POOL)
            target_compile_definitions(${DS_RUN} PRIVATE ABT_SINGLE_POOL)
        endif ()
    elseif (USE_OS)
        add_executable(${DS_RUN} ${SOURCE_EXE} common/nasl/os/yield.cpp)
        target_link_libraries(${DS_RUN} PUBLIC nasl)
        target_compile_definitions(${DS_RUN} PRIVATE USE_OS)
    else ()
        message(FATAL_ERROR "Unexpected thread type")
    endif ()
    #target_include_directories(${DS_RUN} PUBLIC ${DS_DIR}/nasl_boost_fibers)

    # target_include_directories(${DS_RUN} PRIVATE ${Boost_INCLUDE_DIRS})
    # target_link_libraries(${DS_RUN} PRIVATE ${Boost_LIBRARIES})
    target_include_directories(${DS_RUN} PUBLIC ${DS_DIR}/${DS})
    target_link_libraries(${DS_RUN} PUBLIC ${CXX_LIBS_LIST})
    target_link_libraries(${DS_RUN} PUBLIC "-latomic")


    target_compile_definitions(${DS_RUN} PRIVATE USE_STACK_OPERATIONS USE_QUEUE_OPERATIONS
        BENCH_YIELD_EVERY=${BENCH_YIELD_EVERY})
    if (DS STREQUAL "stack_fiber_fc" OR DS STREQUAL "queue_fiber_fc")
        target_compile_definitions(${DS_RUN} PRIVATE USE_FIBER_FC
            FIBER_FC_MAILBOX=$<STREQUAL:${FIBER_FC_EXECUTOR},mailbox>
            FIBER_FC_PIN_SERVICE=$<BOOL:${FIBER_FC_PIN_SERVICE}>
            FIBER_FC_BATCH_SIZE=${FIBER_FC_BATCH_SIZE}
            FIBER_FC_CHECK_EVERY=${FIBER_FC_CHECK_EVERY}
            FIBER_FC_READY_WAIT_NS=${FIBER_FC_READY_WAIT_NS}
            FIBER_FC_ADAPTIVE=$<BOOL:${FIBER_FC_ADAPTIVE}>)
    endif ()
endforeach ()

if (BUILD_FIBER_FC_TESTS)
    enable_testing()
    add_subdirectory(common/fiber_fc/tests)
endif ()
