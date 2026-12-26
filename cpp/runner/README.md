# Sweep plots

`plot_sweep.py` plots a single sweep; `plot_sweep_v3.py` also aggregates repeated
sweeps (`v1/`, `v2/`, etc.). Both require `matplotlib` and `numpy`.

```sh
python3 plot_sweep.py --results-dir sweep_results \
  --stat throughput latency zero_progress_percent jain_fairness \
  --ds-styles ds_styles.example.json --output-dir plots

python3 plot_sweep_v3.py --results-dir sweep_results --repeats auto --agg median \
  --stat latency_p95 latency_p99 zero_progress_percent jain_fairness \
  --latency-operations all push pop --ds-styles ds_styles.example.json \
  --output-dir plots
```

## Names, colors and markers

Copy `ds_styles.example.json` and use the exact benchmark directory identifiers
as keys. All properties are optional:

```json
{
  "treiber_stack": {
    "label": "Treiber stack",
    "color": "#4C8EDA",
    "marker": "o"
  },
  "treiber_stack_fc": {
    "label": "Flat combining",
    "color": "darkorange",
    "marker": null
  }
}
```

`null` or `""` disables the marker; omitted marker selects a default. Colors accept
Matplotlib color names and hex strings. Marker examples: `o`, `s`, `^`, `D`, `x`.
Settings apply to old and new plots, titles and legends. `--ds` still selects the
original identifiers; labels do not rename result directories or output files.
Configured appearance is independent of filtering, ordering and repeat count.
Unconfigured targets receive distinct colors allocated in sorted identifier order
from the full set of result directories, before `--ds` filtering. All explicitly
configured colors are reserved first. The palette is extended instead of wrapping
when it runs out. Explicitly assigning the same color to two targets is allowed.
Adding/removing result directories or changing the set of compared setups can
change automatic colors; use the JSON file to keep colors fixed across different
experiments. Distinct RGB values do not guarantee easy visual distinction for
very large numbers of lines.

Edit `AXIS_LABELS` in `sweep_plot_common.py` to change X and Y labels for both
scripts. X remains the `N` from `result_cops<N>.json`, as in the original scripts;
changing a label does not convert per-thread counts into total logical workers.

## New metrics

- `--stat latency`: three separate mean/p95/p99 plots, each with one line per DS.
- `--stat latency_mean latency_p95 latency_p99`: select individual latency plots.
- `--latency-operations all`: combined operation latency (default).
  Use e.g. `--latency-operations push pop` for separate operation plots.
  Other choices: `insert remove get contains range_query`.
- `--stat zero_progress_percent`: percentage of logical workers without completed
  operations, Y = 0–100%; lower is better.
- `--stat jain_fairness`: fairness index, Y = 0–1; higher is better.
- `--stat zero_progress_workers worker_count`: absolute worker counts.

Latency is in nanoseconds. Example output filenames:
`latency_all_p99_ns_vs_coroutines.png`, `latency_pop_mean_ns_vs_coroutines.png`,
`zero_progress_percent_vs_coroutines.png`, `jain_fairness_vs_coroutines.png`.
Omitting `--stat` generates existing plots plus the new metrics when available.

Missing metrics and JSON `null` (including latency percentiles above the histogram
range) create gaps, never zeros. Plots with no finite points are skipped with a
warning. Existing result files still support their original plots. Latency cannot
be reconstructed from throughput. Fairness can be reconstructed from operation
counters if `worker_count` is available; otherwise it stays missing because
GSTATS trims trailing zero counters. With a known count these zeros are also
restored for the existing distribution plot.

In v3, each new scalar is aggregated across runs using `--agg`, with the same
standard-deviation/IQR bands as throughput. Fairness is computed per run, never
from pooled operation counts. Aggregated p99 means the mean/median/etc. of each
run's p99, **not** the p99 of all pooled operations (raw histograms are unavailable).
If any contributing run lacks a finite metric, that point is missing rather than
silently averaging only the successful measurements. Bands are clipped to the
metric's physical range. Existing `summary.txt` remains a throughput table.

Tests (from repository root):

```sh
python3 -m unittest discover -s cpp/runner/tests -v
```

## Comparing named setups

`plot_compare.py` supports the same metrics and DS style JSON. Color and marker
identify a data structure; solid/dashed/etc. lines identify the named setup.
Each setup may contain a single run or automatically discovered `v1/`, `v2/`, etc.

```sh
python3 plot_compare.py \
  --run "yield /results/with-yield" \
  --run "no-yield /results/without-yield" \
  --plot throughput latency zero_progress_percent jain_fairness \
  --latency-operations all push pop \
  --ds-styles ds_styles.example.json --agg median --output-dir compare_plots
```

`--stat` is an alias for `--plot`. All new metrics, missing-value rules and
per-run aggregation semantics described above apply. Outputs include
`compare_latency_all_p99_ns.png`, `compare_zero_progress_percent.png` and
`compare_jain_fairness.png`. Existing throughput, combined and summary outputs
remain available. Setup labels must be unique.

Edit `AXIS_LABELS["compare_x"]` for the comparison X axis;
`AXIS_LABELS["work_throughput"]` controls the work-throughput Y label. Other
Y labels are shared with the sweep scripts. Setup line styles remain editable
in `SETUP_STYLES` inside `plot_compare.py`.


## CPU core reference line

`plot_sweep_v3.py` and `plot_compare.py` accept `--cores 16` to draw a gray
dashed vertical line at X=16 with a `Число ядер: 16` annotation. Omit the option to
leave the graphs unchanged. The value must be a positive integer.

```sh
python3 plot_sweep_v3.py --results-dir sweep_results --cores 16 --stat throughput latency
python3 plot_compare.py --run "A /results/a" --run "B /results/b" --cores 16
```

The reference is included on numeric-X charts (throughput, latency, progress,
scatter and combined plots); the categorical per-thread boxplot is unchanged.
It marks the supplied X value directly: no conversion from coroutines per
carrier to total logical workers is performed.


## Publication export

`plot_sweep_v3.py` and `plot_compare.py` save PNG figures at 300 dpi, including
latency and worker-progress charts. A 9 × 5 inch figure produces 2700 × 1500
pixels (tight bounding-box cropping may change the dimensions). PNG preserves
text and lines without JPEG compression artifacts. Keep the placed image size
no larger than its export size to retain at least 300 effective dpi.


## Russian publication labels

The sweep and comparison plots use Russian axis and legend labels. X is
`Число потоков`; the DS legend is `Структура данных` and the setup legend is
`Вид потоков`. Figure and subplot titles are omitted for use with article captions.
DS display names still come from the style JSON, and setup names from `--run`;
these user-provided names are preserved. Edit `AXIS_LABELS`, `OPERATION_LABELS`
and `LATENCY_LABELS` in `sweep_plot_common.py` to customize metric labels.

## Comparison grid

Use `plot_compare_strip.py` to create rows of two or three comparison panels.
The metric, aggregation, DS selection and style file are shared CLI options.
Result paths, core counts and thread-type labels may differ per panel.

Copy `compare_strip.example.json` and edit its paths:

```json
{
  "thread_types": ["Boost Fibers", "Argobots"],
  "rows": [
    [
      {"cores": 4, "paths": ["results/row1/4cores/boost", "results/row1/4cores/argobots"]},
      {"cores": 8, "paths": ["results/row1/8cores/boost", "results/row1/8cores/argobots"]},
      {"cores": 16, "paths": ["results/row1/16cores/boost", "results/row1/16cores/argobots"]}
    ],
    [
      {"cores": 4, "thread_types": ["Boost shared_work", "Argobots single pool"], "paths": ["results/row2/4cores/boost", "results/row2/4cores/argobots"]},
      {"cores": 8, "thread_types": ["Boost shared_work"], "paths": ["results/row2/8cores/boost"]}
    ]
  ]
}
```

The root `thread_types` supplies default legend labels. A panel can override
them with its own `thread_types`; the root field can be omitted when every panel
defines its own. Each panel's `paths` must match its effective `thread_types`
in length and order. Line styles follow this order within each panel. Paths are relative to the JSON file's
directory (absolute paths also work). Each path supports either single results
or `v1/`, `v2/`, etc. repeats. Every row contains two or three panels. The old
top-level `panels` array with exactly three panels remains supported.

```sh
python3 plot_compare_strip.py \
  --panels-config compare_strip.example.json \
  --ds-styles ds_styles.example.json \
  --plot throughput latency_p99 jain_fairness \
  --latency-operations all --agg median --output-dir strip_plots
```

Each selected metric produces a separate grid, e.g.
`compare_strip_throughput_ops_per_sec.png`. Supported metrics: throughput,
work throughput, latency mean/p95/p99 and the progress/fairness scalars.
The single-plot `combined` and text `summary` options are not part of this mode.

Each panel retains its axes, tick labels and legends, without a title. X uses
base-2 log scaling; Y is linear. X/Y limits and tick positions are identical
across all panels and include all data, uncertainty bands and core markers.
Colors and thread-type line styles are consistent throughout the grid. Missing
metrics remain gaps; a metric missing from all panels is skipped.

Each tile is 2100 × 1650 pixels at 300 dpi; a row with two panels leaves the
last cell empty when another row has three. Russian labels and JSON-configured
DS appearance are shared with `plot_compare.py`.

## Overnight yield-period sweep

`build_and_run_yield_sweep.sh` runs the Argobots, Boost Fibers and OS builds for
each compile-time `BENCH_YIELD_EVERY` value. Run it from any directory:

```sh
./cpp/runner/build_and_run_yield_sweep.sh \
  --periods "0 16 64 256" --results-root sweep_results \
  --repeats 5 --threads 16 --time-ms 20000 \
  --nasl-dir /path/to/nasl-tools --boost-dir /path/to/boost \
  --dry-run

nohup ./cpp/runner/build_and_run_yield_sweep.sh \
  --periods "0 16 64 256" --results-root sweep_results \
  --repeats 5 --threads 16 --time-ms 20000 \
  --nasl-dir /path/to/nasl-tools --boost-dir /path/to/boost \
  > overnight.log 2>&1 &
```

Paths under a relative `--results-root` are relative to `cpp/runner/`. For
K=64, results live in `sweep_results/yield_period=64/abt/output/v1/<ds>/`,
`fibers/output/v1/<ds>/` and `os/output/v1/<ds>/`. Pass the backend's `output`
directory to `plot_compare.py`. Each K gets its own three build directories and
`yield_period=K/run.log`. The OS build also receives the same K.

The wrapper rejects duplicate K values and existing result directories before
starting. It checks that all expected JSON files exist and contain the selected
`bench_yield_every` value after each period, then
continues to the next K even if one period fails. A nonzero final exit code
signals incomplete results. Other supported options include `--ds`,
`--coroutines`, `--allocator` (name without `.so`) and `--projects-root`.

## Delegated FC with Boost work-stealing

`stack_fiber_fc` and `queue_fiber_fc` delegate operations to one service fiber per
container. By default clients park on Boost futures. The sequential storage is `vector` for
the stack and `deque` for the queue, as in `treiber_stack_fc_opt` and `mcs_queue_fc`.
The selected baselines now publish requests/results with acquire/release atomics;
the stack also performs at least one combining pass with a single client.

The reusable marker is `fiber_fc::Executor` in `common/fiber_fc/executor.hpp`:

```cpp
std::vector<int> values;
fiber_fc::Executor marker; // declare after the resource, so it is destroyed first
auto result = marker.submit([&] { values.push_back(42); return values.size(); });
auto size = result.get();
marker.invoke([&] { values.pop_back(); });
marker.close(); // drains accepted actions; call before shutting down carriers
```

All access to a marked resource must go through its executor. Actions run FIFO in
the order of publication under its queue mutex; simultaneous calls have no other
defined order. Each marker has its own queue and service fiber. Captured references
must outlive execution. Callable exceptions reach `get()`/`invoke()`. Futures can
outlive the executor. `close()` is idempotent and rejects later submissions.
An action must not wait for its own executor or create a cycle across executors;
direct self-waits throw. Use short actions: cooperative scheduling cannot preempt
an action, so a batch limit is not a hard deadline. There is no automatic method
interception or global registry of resource addresses.

CMake controls (Boost only; other schedulers retain their default):

| Setting | Default | Meaning |
| --- | --- | --- |
| `FIBER_FC_SCHEDULER` | `native` | `native`: stock Boost work-stealing; `control`: instrumented FIFO work-stealing; `age`: same queues with inherited waiting-age priority |
| `FIBER_FC_EXECUTOR` | `promise` | `promise`: generic callable/future API; `mailbox`: preallocated push/pop/find requests indexed by logical client ID |
| `FIBER_FC_PIN_SERVICE` | `OFF` | Keep a busy mailbox service fiber in its carrier's local-only ready queue; requires `mailbox` and `control` or `age` |
| `FIBER_FC_DETAILED_STATS` | `ON` | Executor and scheduler latency histograms; disabling these retains adapter latency, throughput, Jain and operation/batch counters |
| `FIBER_FC_BATCH_SIZE` | `32` | Maximum actions before service-fiber yield |
| `FIBER_FC_ADAPTIVE` | `OFF` | End a batch early if another locally ready fiber has waited too long; requires `control` or `age` |
| `FIBER_FC_CHECK_EVERY` | `4` | Check scheduling pressure after this many actions |
| `FIBER_FC_READY_WAIT_NS` | `50000` | Waiting-age threshold in nanoseconds |
| `BENCH_BACKGROUND_FIBERS` | `0` | Independent fibers doing 1000 xorshift steps then yielding |
| `BUILD_FIBER_FC_TESTS` | `OFF` | Build the executor/scheduler correctness tests |

In age mode the service inherits the oldest pending action's publication time
when yielding between batches. A waiting client carries the publication time
through completion until `get()` returns. Metadata travels with the fiber during
stealing. Priority is local: an idle carrier steals, but busy carriers do not find
the globally oldest fiber. Adaptive feedback uses a separate FIFO of actual
ready timestamps, not inherited request ages; checking its head is O(1).
Main/dispatcher contexts are never stolen. Both custom
modes use mutex-protected heaps and polling, so comparison with `native` is needed
to quantify scheduler overhead. The promise executor also allocates action/future state
per operation; the queue contains only outstanding actions, not operation history.

Only the test phase is summarized in JSON. `fiber_scheduler` contains ready-to-run
mean/p95/p99 for clients, background and service fibers, plus successful steals.
Native Boost does not expose these metrics; they are absent, not zero.
`fiber_fc` contains publication-to-execution and completion-to-client-return
mean/p95/p99, operation/batch counts, mean batch size and early batch endings.
For asynchronous callers, completion-to-return includes any deliberate delay before
`get()`. Histograms are not serialized. Scheduling/configuration parameters are
saved alongside the measurements. Per-client throughput/Jain exclude service and
background fibers. All Boost clients wait at a common start gate before the timer
starts; background work also starts at that gate.

Build and run a pilot (from any working directory; initialized benchmark submodules,
NASL and Boost Fiber/NUMA are required as for the existing benchmark):

```sh
python3 cpp/runner/run_fiber_fc_experiment.py \
  --nasl-root /path/to/nasl-tools --boost-root /path/to/boost \
  --carriers 4 --clients 4 32 256 --time-ms 5000 --repeats 3 \
  --batch-sizes 4 16 32 64 --background-fibers 1 \
  --results-dir /path/to/new-results
```

This builds `native`, `control`, `age` and `adaptive` (age + adaptive batches) in
separate directories. Use `--variants`, `--ds` and `--batch-sizes` to narrow a run.
Repeat with `--background-fibers 0` in a new result directory for the unmixed load.
`--yield-every` defaults to 100 for all variants; no allocator is preloaded.
`--cmake-arg=-DNAME=value` adds dependency/build options. Each process has a
`--timeout`; failed runs retain logs, are excluded from plotting and produce a
nonzero exit code. Existing result roots are rejected to avoid mixing experiments.

To place the 16 carriers on CPUs 16–31, pass `--carriers 16 --cpus 16-31`:

```sh
python3 cpp/runner/run_fiber_fc_experiment.py \
  --nasl-root /path/to/nasl-tools --boost-root /path/to/boost \
  --carriers 16 --cpus 16-31 --clients 1 16 64 256 1024 2048 \
  --variants native control age adaptive --batch-sizes 4 16 32 64 \
  --time-ms 5000 --repeats 3 --background-fibers 1 \
  --results-dir /path/to/new-results
```

CPU selection is a runtime setting; changing it does not require recompilation.
Lists and inclusive ranges can be mixed, for example `--cpus 16,18,20-23` for six
carriers. Order is preserved: the first CPU hosts the main carrier. The main thread
is pinned before benchmark-state initialization. Scheduler IDs stay contiguous
regardless of CPU IDs. The default remains CPUs `0..carriers-1`. Duplicates,
unavailable CPUs (including restrictions from `taskset`/cpusets), and a list whose
length differs from `--carriers` are rejected before building/running experiments.
This works for the native, control, age and adaptive variants.

When running a Boost benchmark binary directly, the option is `-fiber-cpus 16-31`;
the list must match the maximum carrier count across prefill, warmup and test.
The actual mapping is saved as `fiber_scheduler.cpu_ids` in each result and as
`cpus` in `experiment.json`. CPU binding does not set a NUMA memory policy. If
explicit memory placement is needed, use `numactl --membind=<node>` when launching
the runner, with a node matching the selected CPUs (check `lscpu -e=CPU,NODE`).

Compare two variants using their `output` directories:

```sh
python3 cpp/runner/plot_compare.py \
  --run "Control /path/to/new-results/control_batch32/output" \
  --run "Adaptive /path/to/new-results/adaptive_batch32/output" \
  --plot throughput background_ready_p99_ns latency_p99 mean_batch_size \
  --ds stack_fiber_fc --cores 4 --output-dir /path/to/plots
```

The same fields work in `plot_sweep_v3.py --stat` and `plot_compare_strip.py --plot`.
Groups `fiber_scheduler` and `fiber_fc` select all metrics in that JSON section;
individual names include `client_ready_p99_ns`, `service_ready_p95_ns`,
`publication_to_execution_mean_ns`, `completion_to_return_p99_ns`,
`successful_steals` and `shortened_batches`.

Portable correctness checks, independent of the full benchmark dependencies:

```sh
cmake -S cpp/common/fiber_fc/tests -B /tmp/fiber-fc-tests
cmake --build /tmp/fiber-fc-tests
ctest --test-dir /tmp/fiber-fc-tests --output-on-failure
```

These cover FIFO publication, stack/queue models and short-history linearizability,
concurrent submissions and close, early/late completion, exceptions, independent
markers, preserved age, and one/four carriers for all three schedulers. Performance
improvement remains an experimental question; compare adaptive batches with the
best fixed batch sizes, not only with one fixed default.

## Mailbox experiment

`common/fiber_fc/mailbox.hpp` is the small synchronous variant for stack/queue
commands. A marker owns an intrusive FIFO of preallocated client slots containing
an operation code, key, result and waiting context. Publication and suspension use
the same Boost spinlock, so completion cannot race ahead of parking. Suspended
clients cannot be stolen. The service detaches up to B requests under one lock,
executes the commands, then wakes completed clients. An adaptive batch puts its
unprocessed suffix before newer requests, preserving FIFO publication order.
There is no action/future allocation or shared statistics mutex per operation;
the sequential storage and the benchmark adapter retain their allocation behavior.

With service pinning, the custom scheduler keeps the busy service fiber local
across bounded batches. It releases this restriction when the request queue is
empty. Completed clients return to ordinary work-stealing. This does not reserve
an OS thread or execute user code inside `pick_next()`. A permanently nonempty
queue still yields after each batch. One client ID permits one outstanding call;
join callers before measurement boundaries or destruction. This command API is
intentionally synchronous; use the existing `Executor` for arbitrary asynchronous
callables and futures that outlive a marker.

`run_fiber_fc_mailbox_experiment.py` runs the following controlled comparisons:

| Case | Purpose |
| --- | --- |
| `baseline` | Original FC stack/queue on native Boost WS |
| `promise` | Previous delegated implementation on native Boost WS, B=64 |
| `mailbox` | Compact requests on native Boost WS, B=64 |
| `mailbox_control` | Same requests with the custom scheduler, B=64 |
| `mailbox_local16` | Custom scheduler and local service, B=16 |
| `mailbox_local64` | Custom scheduler and local service, B=64 |
| `mailbox_adaptive64` | Same local service, adaptive B<=64, actual-ready threshold 10 us |
| `mailbox_local64_light` | Same fixed B=64 with detailed internal histograms disabled |

Defaults: CPUs 0–15 (override with `--cpus`), 16 carriers, clients 1/16/256/2048,
background counts 0/16, external yield every 100 operations, five repetitions,
1 s warmup plus 5 s measurement per process. This is 640 main runs / 64 minutes
of warmup and measurement, plus builds, 64 smoke runs and process startup/drain.
The scheduler is `control` for the local-service cases; request-age donation is
not mixed into this comparison. Fixed B=16/64 provide controls for adaptation.

The runner first runs the C++ correctness tests and builds all configurations.
It then runs a short smoke campaign; a smoke failure stops the main campaign.
The main order is shuffled across cases, background counts, client counts and
repetitions with a recorded seed. Each result is validated against its selected
configuration and operation counts; failed results are renamed `failed_copsN.json`.
An existing result directory is rejected. The old runner's defaults are unchanged.

From `cpp/`, inspect the plan or start the full campaign on CPUs 16–31:

```sh
python3 runner/run_fiber_fc_mailbox_experiment.py --carriers 16 --cpus 16-31 --dry-run

FC_NASL=/home/tskazhenik/tskazhenik/nasl-tools
FC_BOOST="$FC_NASL/external/boost"
FC_MAILBOX_OUT="$PWD/runner/sweep_results/fc_mailbox_$(date +%Y%m%d_%H%M%S)"
mkdir -p runner/sweep_results
nohup python3 -u runner/run_fiber_fc_mailbox_experiment.py \
  --nasl-root "$FC_NASL" --boost-root "$FC_BOOST" \
  --carriers 16 --cpus 16-31 --results-dir "$FC_MAILBOX_OUT" \
  > "$FC_MAILBOX_OUT.console.log" 2>&1 < /dev/null &
printf 'Results: %s\n' "$FC_MAILBOX_OUT"
```

The runner inherits the allocator environment and records `LD_PRELOAD` and
`MALLOC_CONF` in `allocator.json`; it does not automatically enable jemalloc.
For a custom `--boost-root`, its existing `lib`, `lib64` and `stage/lib` directories
are prepended to the child process's `LD_LIBRARY_PATH`, including during CTest.
This also resolves transitive Fiber NUMA dependencies such as Boost.Filesystem.
It also saves the CPU description, source revision/status, relevant source files
and hashes, test/build logs, exact randomized plan, `failures.json`, and
`exit-code.txt` (0 means the entire campaign passed). Archive the result directory
after completion. Submodules `cpp/json` and `cpp/common/recordmgr` must already be
initialized, and Boost must provide both Fiber and Fiber NUMA libraries.

Main results are under `bg0/<case>/output/v<repeat>/<ds>/result_cops<N>.json`
and `bg16/...`; smoke results are separate under `smoke/`. For example:

```sh
python3 runner/plot_compare.py \
  --run "Mailbox $FC_MAILBOX_OUT/bg16/mailbox/output" \
  --run "Local $FC_MAILBOX_OUT/bg16/mailbox_local64/output" \
  --run "Adaptive $FC_MAILBOX_OUT/bg16/mailbox_adaptive64/output" \
  --ds stack_fiber_fc --cores 16 \
  --plot throughput latency_p99 background_ready_p99_ns mean_batch_size \
  --output-dir "$FC_MAILBOX_OUT/plots"
```

Use `--cases`, `--clients`, `--background-fibers` and `--repeats` to narrow the
campaign. `--ready-wait-ns` changes the adaptive threshold. Operation mean/p95/p99
and Jain remain available in the `light` case; internal histogram counts are zero
and their summaries null, explicitly marked by `detailed_stats=false`.

## Load balancing after a burst of lightweight threads

`run_balance_experiment.py` builds a separate Linux x86-64 driver with
`BUILD_BALANCE_EXPERIMENT=ON`. The usual benchmark targets and their JSON
format are unchanged. Each trial starts in a new process with the selected
CPU mask before allocating the collection and per-client storage. Each carrier
then binds to its assigned CPU. The driver calls the existing containers
directly. Compare results within this experiment because the workload and
timing differ from the older adapter sweeps.

From `cpp/`, use GCC with C++20 support, CMake, GNU Make, autoconf, automake,
libtool, Boost.Fiber and Boost.Context. Initialize `argobots` and `json` if
missing. NASL only supplies the yield declaration. The runner uses Python's
standard library and inherits the allocator environment.

```sh
git submodule update --init -- argobots json
NASL=/home/tskazhenik/tskazhenik/nasl-tools
python3 runner/run_balance_experiment.py --cpus 16-31 --dry-run

mkdir -p runner/sweep_results
OUT="$PWD/runner/sweep_results/balance_$(date +%Y%m%d_%H%M%S)"
nohup python3 -u runner/run_balance_experiment.py \
  --nasl-root "$NASL" --boost-root "$NASL/external/boost" \
  --carriers 16 --cpus 16-31 --results-dir "$OUT" \
  > "$OUT.console.log" 2>&1 < /dev/null &
printf 'Results: %s\n' "$OUT"
```

The default run takes about 71 minutes of timed work plus compilation,
initialization and cleanup. It starts with 64 smoke trials of 2.8 s each and then
runs 480 trials in a seeded random order (five repeats). A failed smoke
trial stops the campaign. Check `exit-code.txt` for 0 and `failures.json`
for an empty list. Each invocation needs a new results directory. Copy the
directory back after completion. On a machine with Matplotlib and NumPy run

```sh
python3 runner/plot_balance.py --results-dir "$OUT"
```

For a short pilot add `--workloads compute mcs_queue_fc --periods 64 --repeats 1`
to the launch command. Use `--runtimes argobots` or `--runtimes boost` to run
one backend. `--smoke-only` writes reports under `$OUT/smoke`. To reproduce
the earlier W−1 scenario on 16 carriers, use `--initial 16 --added 2032`.
Both counts must be multiples of the carrier count, with at most 2048 clients
in total. The lock-free queue retains all allocated nodes until process exit.
Allow several GiB per trial or select the other workloads on smaller machines.

### Design

* `--initial 64` clients start across 16 pinned carriers. After 500 ms warmup
  and 2000 ms measurement, `--added 1024` clients arrive and the experiment
  continues for 6000 ms. Change these intervals with `--warmup-ms`,
  `--before-ms`, `--after-ms` and `--window-ms` (100 ms by default).
* In `burst`, one client creates the entire wave. In `spread`, one initial
  client per carrier creates an equal share. Boost posts on the current
  carrier. Argobots explicitly targets the producer's original pool. The
  producer CPU samples reveal migrations. Shared-queue variants always use
  one queue, including in the multi-producer case.
* `compute` uses independent xorshift calculations. `mcs_queue_fc`,
  `treiber_stack_fc_opt` and `mcs_queue_lf` use 1024 prefilled items and
  random 50/50 push/pop operations. FC scans the same final slot range
  throughout. Each client yields every K completed operations
  (`--yield-every 100`, positive), in addition to any internal yields.
* Compare native Boost WS (`native`) and Argobots Basic (`basic`) with
  Boost `shared` and Argobots `single`. Compare `balance` directly with
  `control` to isolate the effect of the extra probes in each custom
  scheduler. Only `balance` probes a rotating peer every P client dispatches
  (`--periods 16 64 256`). A busy carrier takes one movable client if the
  observed peer queue is at least two clients longer. Argobots reassigns
  its pool so the next yield preserves the move. P counts dispatches, K
  counts operations. The two intervals are independent.

### Reading the results

Start with `compute` to isolate scheduling from collection contention. With
equal carrier speeds, equal service within a queue and no migration, W queues
of sizes nᵢ give Jain = W² / (Σ nᵢ × Σ 1/nᵢ). The default `burst` would leave
1028 clients on one carrier and four on each of the other 15, giving about
0.063 even if every client progresses. With `spread` each carrier would have
68 clients and Jain would be 1. Check placement and progress samples before
interpreting deviations. Compare recovery against the throughput cost of
probes on `spread`, where there should be little work to move.

* `summary.csv` contains medians over successful repeats. `runs.csv` retains
  individual measurements. `timeline.csv` contains one row per window per run.
  The plots show per-window medians, with a dashed line at the scheduled arrival.
* `after_jain` includes every admitted client, even clients with zero operations.
  Windows overlapping creation have throughput and CPU samples but no Jain
  index. Phase totals exclude those windows. `recovery_ms` is the end of the
  first three consecutive complete post-arrival windows with Jain ≥ 0.90,
  measured from scheduled arrival. Its median uses only recovered runs.
  Always report `recovered_runs` alongside `runs`.
* `clients_by_cpu` assigns each progressing client to the CPU of its first
  completion in that window, in `cpu_ids` order. It is a placement sample.
  `probes` and `proactive_moves` exclude warmup and shutdown.
* `first_run_p99_ns` covers the creation call through first execution of a new
  client. `yield_p99_ns` covers completed external yields after scheduled
  arrival, including rescheduling and any time spent waiting in the ready queue.
  Quantiles use the benchmark's latency histogram. A missing quantile can
  indicate no samples or overflow above one second.
* `runs/<runtime>/<scheduler[_P]>/<workload>/<placement>/vN/` contains the
  configuration, log and result JSON. Check `after_operations_by_client`,
  `producer_cpus`, `submission_ms` and the window samples for individual trials.

### Paired replication with a Treiber stack

From `cpp/` on the same Linux server, run

```bash
mkdir -p runner/sweep_results &&
OUT="$PWD/runner/sweep_results/balance_treiber_$(date +%Y%m%d_%H%M%S)_$$" && {
  nohup env -u LD_PRELOAD -u MALLOC_CONF python3 -u runner/run_treiber_pair.py \
    --nasl-root /home/tskazhenik/tskazhenik/nasl-tools \
    --cpus 16-23 --results-dir "$OUT" > "$OUT.log" 2>&1 < /dev/null &
  printf 'PID %s\nLog %s.log\nArchive %s.tar.gz\n' "$!" "$OUT" "$OUT"
}
```

The optional `treiber_stack_lf` workload uses a single Treiber stack with one
atomic head and no internal yields. Its per-client storage retains nodes until
all clients have joined. Allow several GiB per process. The ordinary sweep
keeps its existing workloads by default.

The paired runner builds both runtimes once. Six smoke trials, ten calibration
trials and forty target trials take 7.4 minutes of timed work plus setup and
cleanup. For each runtime, R is the median post-arrival throughput in five
`control + spread` runs with 64 + 512 clients. The target is 3.55 s to equalize
client counts in the continuous model. Before measuring recovery, the script
writes the following periods and predicted recovery times to `forecast.csv`.

* A uses 64 + 512 clients and P = max(1, round(3.55 R / (7 × 512 × 100))).
* B uses 320 + 256 clients and twice the period of A.

Both use eight carriers and an external yield every 100 operations. There are
five AB and five BA blocks. In `main.csv`, match observations by runtime and
repeat (block). T is the end of three consecutive full 100 ms windows with
Jain's index at least 0.90. U requires three such windows with progress by
every client and 71–73 clients per CPU. A client's first completed operation
in a window determines its CPU. The main criteria per runtime are a reduction
of median T by at least 400 ms and an absolute change of median U of at most
200 ms. If any required time is unobserved, the respective median and the
overall verdict remain empty. A completed run prints `DONE` with the archive
path. The archive includes `plan.json`, raw JSON results and `summary.csv`.
