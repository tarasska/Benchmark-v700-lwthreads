#!/usr/bin/env python3
"""Build and run the Boost work-stealing / delegated-FC comparisons on Linux."""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import re
import subprocess
import sys

CPP = Path(__file__).resolve().parents[1]
TARGETS = ["treiber_stack_fc_opt", "mcs_queue_fc", "stack_fiber_fc", "queue_fiber_fc"]


def positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("must be positive")
    return number


def parse_cpus(specification, carriers):
    if specification is None:
        return list(range(carriers))
    cpus = []
    for token in specification.split(","):
        token = token.strip()
        if not re.fullmatch(r"[0-9]+(?:-[0-9]+)?", token):
            raise ValueError("--cpus expects CPU IDs or inclusive ranges, e.g. 16-31 or 16,18,20-23")
        endpoints = [int(value) for value in token.split("-")]
        first, last = endpoints[0], endpoints[-1]
        if last < first or last > 2147483647:
            raise ValueError("invalid CPU range")
        if last - first + 1 > carriers - len(cpus):
            raise ValueError("--cpus must contain exactly --carriers CPU IDs")
        cpus.extend(range(first, last + 1))
    if len(cpus) != carriers:
        raise ValueError("--cpus must contain exactly --carriers CPU IDs")
    if len(set(cpus)) != len(cpus):
        raise ValueError("duplicate CPU IDs are not allowed")
    return cpus


def configuration(carriers, clients, time_ms, warmup_ms=0):
    def phase(loop, stop, map_type):
        return {"numThreads": carriers, "coroutines": clients, "stopCondition": stop,
                "threadLoopBuilders": [{"quantity": carriers, "coroutines": clients,
                    "threadLoopBuilder": {"ClassName": loop,
                        "argsGeneratorBuilder": {"ClassName": "DefaultArgsGeneratorBuilder",
                            "dataMapBuilder": {"ClassName": map_type, "id": 1},
                            "distributionBuilder": {"ClassName": "UniformDistributionBuilder"}},
                        "numberOfAttempts": 1,
                        "parameters": {"pushRatio": 0.5, "popRatio": 0.5,
                                       "insertRatio": 0.5, "removeRatio": 0.5, "rqRatio": 0.0}}}]}
    return {"range": 2048,
            "prefill": phase("PrefillInsertThreadLoopBuilder",
                             {"ClassName": "OperationCounter", "commonOperationLimit": 1024}, "IdDataMapBuilder"),
            "warmUp": phase("StackThreadLoopBuilder", {"ClassName": "Timer", "workTime": warmup_ms}, "ArrayDataMapBuilder")
                      if warmup_ms else {"numThreads": 0, "coroutines": 0,
                                         "stopCondition": {"ClassName": "Timer", "workTime": 0}},
            "test": phase("StackThreadLoopBuilder", {"ClassName": "Timer", "workTime": time_ms}, "ArrayDataMapBuilder")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--variants", nargs="+", choices=["native", "control", "age", "adaptive"],
                        default=["native", "control", "age", "adaptive"])
    parser.add_argument("--batch-sizes", nargs="+", type=positive, default=[32])
    parser.add_argument("--ds", nargs="+", choices=TARGETS, default=TARGETS)
    parser.add_argument("--clients", nargs="+", type=positive, default=[1, 4, 16, 64, 256])
    parser.add_argument("--carriers", type=positive, default=4)
    parser.add_argument("--cpus", help="Carrier CPUs in order, e.g. 16-31 or 16,18,20-23 (default: 0..carriers-1)")
    parser.add_argument("--time-ms", type=positive, default=5000)
    parser.add_argument("--repeats", type=positive, default=3)
    parser.add_argument("--yield-every", type=int, default=100)
    parser.add_argument("--background-fibers", type=int, default=1)
    parser.add_argument("--check-every", type=positive, default=4)
    parser.add_argument("--ready-wait-ns", type=positive, default=50000)
    parser.add_argument("--timeout", type=positive, default=120, help="Timeout of each benchmark process, seconds")
    parser.add_argument("--jobs", type=positive, default=4)
    parser.add_argument("--nasl-root", type=Path)
    parser.add_argument("--boost-root", type=Path)
    parser.add_argument("--cmake-arg", action="append", default=[], help="Extra CMake option; use --cmake-arg=-DNAME=value")
    parser.add_argument("--build-root", type=Path, default=CPP / "build_fiber_fc")
    parser.add_argument("--results-dir", type=Path,
                        default=CPP / "runner/sweep_results/fiber_fc" / datetime.now().strftime("%Y%m%d_%H%M%S_%f"))
    args = parser.parse_args()
    if not 0 <= args.yield_every <= 2147483647 or not 0 <= args.background_fibers <= 8192:
        parser.error("invalid yield interval or background fiber count")
    if max(args.clients) > 2048:
        parser.error("the selected FC baselines support at most 2048 clients")
    if args.timeout <= args.time_ms / 1000:
        parser.error("--timeout must leave time for startup and drain after --time-ms")
    if args.carriers > 2048:
        parser.error("--carriers must not exceed 2048")
    try:
        args.cpus = parse_cpus(args.cpus, args.carriers)
    except ValueError as error:
        parser.error(str(error))
    if hasattr(os, "sched_getaffinity"):
        unavailable = set(args.cpus) - os.sched_getaffinity(0)
        if unavailable:
            parser.error(f"CPUs outside the process affinity mask: {sorted(unavailable)}; select available CPUs with --cpus")
    args.results_dir = args.results_dir.resolve()
    args.build_root = args.build_root.resolve()
    # Every invocation has a distinct result root; never mix or overwrite trials.
    args.results_dir.mkdir(parents=True, exist_ok=False)
    (args.results_dir / "experiment.json").write_text(json.dumps(vars(args), default=str, indent=2))
    failures = []
    try:
        for variant in dict.fromkeys(args.variants):
            for batch in dict.fromkeys(args.batch_sizes):
                name = f"{variant}_batch{batch}"
                build = args.build_root / name
                output = args.results_dir / name
                output.mkdir()
                cmake = ["cmake", "-S", str(CPP), "-B", str(build), *args.cmake_arg,
                         "-DUSE_BOOST_FIBERS=ON", "-DUSE_ARGOBOTS=OFF", "-DUSE_OS=OFF",
                         "-DBOOST_FIBERS_SHARED_WORK=OFF", "-DCMAKE_BUILD_TYPE=Release",
                         f"-DFIBER_FC_SCHEDULER={'age' if variant == 'adaptive' else variant}",
                         f"-DFIBER_FC_ADAPTIVE={'ON' if variant == 'adaptive' else 'OFF'}",
                         f"-DFIBER_FC_BATCH_SIZE={batch}", f"-DFIBER_FC_CHECK_EVERY={args.check_every}",
                         f"-DFIBER_FC_READY_WAIT_NS={args.ready_wait_ns}",
                         f"-DBENCH_YIELD_EVERY={args.yield_every}",
                         f"-DBENCH_BACKGROUND_FIBERS={args.background_fibers}"]
                if args.nasl_root:
                    cmake.append(f"-DNASL_ROOT={args.nasl_root.resolve()}")
                if args.boost_root:
                    cmake.append(f"-DBoost_ROOT={args.boost_root.resolve()}")
                print(f"Building {name}", flush=True)
                try:
                    with (output / "build.log").open("w") as log:
                        subprocess.run(cmake, check=True, stdout=log, stderr=subprocess.STDOUT)
                        subprocess.run(["cmake", "--build", str(build), "-j", str(args.jobs), "--target",
                                        *[ds + ".debra" for ds in args.ds]], check=True, stdout=log, stderr=subprocess.STDOUT)
                except (subprocess.SubprocessError, OSError) as error:
                    failures.append({"variant": name, "stage": "build", "error": str(error)})
                    print(f"FAILED to build {name}: {error}", file=sys.stderr, flush=True)
                    continue
                configs = output / "config"
                configs.mkdir()
                for clients in dict.fromkeys(args.clients):
                    config = configs / f"config_cops{clients}.json"
                    config.write_text(json.dumps(configuration(args.carriers, clients, args.time_ms), indent=2))
                    for repeat in range(1, args.repeats + 1):
                        for ds in dict.fromkeys(args.ds):
                            dest = output / "output" / f"v{repeat}" / ds
                            dest.mkdir(parents=True, exist_ok=True)
                            result = dest / f"result_cops{clients}.json"
                            command = [str(build / (ds + ".debra")), "-json-file", str(config), "-result-file", str(result),
                                       "-fiber-cpus", ",".join(map(str, args.cpus))]
                            print(f"{name}: {ds}, clients={clients}, repeat={repeat}", flush=True)
                            try:
                                with (dest / f"run_cops{clients}.log").open("w") as log:
                                    subprocess.run(command, check=True, timeout=args.timeout,
                                                   stdout=log, stderr=subprocess.STDOUT)
                                data = json.loads(result.read_text())
                                if not data.get("sum_num_operations_total", 0):
                                    raise ValueError("benchmark completed no operations")
                            except (subprocess.SubprocessError, OSError, ValueError) as error:
                                failures.append({"variant": name, "ds": ds, "clients": clients,
                                                 "repeat": repeat, "error": str(error)})
                                # Failed runs must not appear as valid points in plots.
                                if result.exists():
                                    result.rename(dest / f"failed_cops{clients}.json")
                                print(f"FAILED: {error}", file=sys.stderr, flush=True)
    finally:
        (args.results_dir / "failures.json").write_text(json.dumps(failures, indent=2))
    print(f"Results: {args.results_dir}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
