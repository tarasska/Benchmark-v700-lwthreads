#!/usr/bin/env python3
"""Build, smoke-test and compare promise delegation with parked mailbox clients."""
import argparse
from dataclasses import asdict, dataclass
from datetime import datetime
import hashlib
import itertools
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys

from run_fiber_fc_experiment import CPP, configuration, parse_cpus, positive


@dataclass(frozen=True)
class Case:
    scheduler: str = "control"
    executor: str = "mailbox"
    batch: int = 64
    pin: bool = False
    adaptive: bool = False
    detailed: bool = True
    ds: tuple = ("stack_fiber_fc", "queue_fiber_fc")


CASES = {
    "baseline": Case(scheduler="native", executor="promise", ds=("treiber_stack_fc_opt", "mcs_queue_fc")),
    "promise": Case(scheduler="native", executor="promise"),
    "mailbox": Case(scheduler="native"),
    "mailbox_control": Case(),
    "mailbox_local16": Case(batch=16, pin=True),
    "mailbox_local64": Case(pin=True),
    "mailbox_adaptive64": Case(pin=True, adaptive=True),
    "mailbox_local64_light": Case(pin=True, detailed=False),
}


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, default=str) + "\n")


def runtime_environment(args):
    env = os.environ.copy()
    if args.boost_root:
        root = args.boost_root.resolve()
        directories = [str(root / name) for name in ("lib", "lib64", "stage/lib") if (root / name).is_dir()]
        if directories:
            env["LD_LIBRARY_PATH"] = os.pathsep.join(directories + ([env["LD_LIBRARY_PATH"]] if env.get("LD_LIBRARY_PATH") else []))
    return env


def plan(args, smoke=False):
    clients = list(dict.fromkeys([min(args.clients), max(args.clients)])) if smoke else args.clients
    jobs = [dict(background=bg, case=name, ds=ds, clients=n, repeat=repeat)
            for bg, name in itertools.product(args.background_fibers, args.cases)
            for ds, n, repeat in itertools.product(CASES[name].ds, clients, range(1, (1 if smoke else args.repeats) + 1))]
    random.Random(args.seed + int(smoke)).shuffle(jobs)
    return jobs


def cmake_options(args, case, background):
    options = ["-DUSE_BOOST_FIBERS=ON", "-DUSE_ARGOBOTS=OFF", "-DUSE_OS=OFF",
               "-DBOOST_FIBERS_SHARED_WORK=OFF", "-DUSE_FIBERS_NUMA=OFF", "-DCMAKE_BUILD_TYPE=Release",
               f"-DFIBER_FC_SCHEDULER={case.scheduler}", f"-DFIBER_FC_EXECUTOR={case.executor}",
               f"-DFIBER_FC_BATCH_SIZE={case.batch}", f"-DFIBER_FC_CHECK_EVERY={args.check_every}",
               f"-DFIBER_FC_READY_WAIT_NS={args.ready_wait_ns}",
               f"-DFIBER_FC_PIN_SERVICE={'ON' if case.pin else 'OFF'}",
               f"-DFIBER_FC_ADAPTIVE={'ON' if case.adaptive else 'OFF'}",
               f"-DFIBER_FC_DETAILED_STATS={'ON' if case.detailed else 'OFF'}",
               f"-DBENCH_YIELD_EVERY={args.yield_every}", f"-DBENCH_BACKGROUND_FIBERS={background}",
               "-DBUILD_FIBER_FC_TESTS=OFF"]
    if args.nasl_root:
        options.append(f"-DNASL_ROOT={args.nasl_root.resolve()}")
    if args.boost_root:
        options.append(f"-DBoost_ROOT={args.boost_root.resolve()}")
    return options


def validate_result(data, job, args):
    def require(condition, message):
        if not condition:
            raise ValueError(message)
    require(isinstance(data, dict), "result must be a JSON object")
    case = CASES[job["case"]]
    total = data.get("sum_num_operations_total", 0)
    counts = data.get("sum_num_operations_by_thread", [])
    require(total > 0 and sum(counts) == total, "inconsistent operation counters")
    # GSTATS can omit trailing zero counters; starvation is a valid observation.
    require(len(counts) <= job["clients"] == data.get("worker_count"), "wrong client count")
    ends = data.get("first_time_thread_terminate_by_thread", [])
    require(len(ends) == job["clients"] and all(t > 0 for t in ends), "missing termination timestamps")
    require(max(ends) == data.get("max_time_thread_terminate_total"), "inconsistent termination time")
    require(data.get("latency_ns", {}).get("all", {}).get("count") == total, "missing operation latency samples")
    require(data.get("bench_yield_every") == args.yield_every, "wrong yield interval")
    scheduler = data.get("fiber_scheduler", {})
    require(scheduler.get("mode") == case.scheduler and scheduler.get("cpu_ids") == args.cpus,
            "wrong scheduler or CPU mapping")
    require(scheduler.get("carriers") == args.carriers and scheduler.get("background_fibers") == job["background"],
            "wrong carrier/background count")
    require(scheduler.get("detailed_stats") == case.detailed, "wrong instrumentation mode")
    if job["ds"] in ("stack_fiber_fc", "queue_fiber_fc"):
        fc = data.get("fiber_fc", {})
        require(fc.get("executor") == case.executor and fc.get("service_pinned") == case.pin,
                "wrong executor or service pinning")
        require(fc.get("adaptive") == case.adaptive and fc.get("max_batch_size") == case.batch, "wrong batch policy")
        require(fc.get("check_every") == args.check_every and fc.get("ready_wait_ns") == args.ready_wait_ns,
                "wrong adaptive threshold")
        require(fc.get("adaptive_wait_source") == "local_ready_since", "old adaptive feedback implementation")
        require(fc.get("detailed_stats") == case.detailed and fc.get("operations") == total, "wrong executor counters")
        for field in ("publication_to_execution_ns", "completion_to_return_ns"):
            require(fc.get(field, {}).get("count") == (total if case.detailed else 0), f"wrong {field} sample count")


def run_job(args, job, smoke):
    root = args.results_dir / "smoke" if smoke else args.results_dir
    output = root / f"bg{job['background']}" / job["case"]
    config = output / "config" / f"config_cops{job['clients']}.json"
    config.parent.mkdir(parents=True, exist_ok=True)
    if not config.exists():
        write_json(config, configuration(args.carriers, job["clients"], 500 if smoke else args.time_ms,
                                         200 if smoke else args.warmup_ms))
    dest = output / "output" / f"v{job['repeat']}" / job["ds"]
    dest.mkdir(parents=True, exist_ok=True)
    result = dest / f"result_cops{job['clients']}.json"
    build = args.build_root / f"bg{job['background']}" / job["case"]
    command = [str(build / (job["ds"] + ".debra")), "-json-file", str(config), "-result-file", str(result),
               "-fiber-cpus", ",".join(map(str, args.cpus))]
    try:
        with (dest / f"run_cops{job['clients']}.log").open("w") as log:
            subprocess.run(command, check=True, timeout=args.timeout, stdout=log, stderr=subprocess.STDOUT,
                           env=runtime_environment(args))
        validate_result(json.loads(result.read_text()), job, args)
    except (subprocess.SubprocessError, OSError, ValueError):
        if result.exists():
            result.rename(result.with_name(f"failed_cops{job['clients']}.json"))
        raise


def save_metadata(root):
    # Record only the allocator-related environment, never an environment dump.
    write_json(root / "allocator.json", {"LD_PRELOAD": os.environ.get("LD_PRELOAD", ""),
                                         "MALLOC_CONF": os.environ.get("MALLOC_CONF", "")})
    commands = {"cpu.txt": ["lscpu"], "revision.txt": ["git", "-C", str(CPP), "rev-parse", "HEAD"],
                "source-status.txt": ["git", "-C", str(CPP), "status", "--short"],
                "submodules.txt": ["git", "-C", str(CPP.parent), "submodule", "status", "--",
                                    "cpp/json", "cpp/common/recordmgr", "cpp/nasl-tools"]}
    for filename, command in commands.items():
        with (root / filename).open("w") as log:
            completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
            if completed.returncode:
                log.write(f"\nMetadata command exited with {completed.returncode}\n")
    files = [CPP / "CMakeLists.txt", CPP / "microbench/main.cpp", CPP / "microbench/latency.h",
             CPP / "runner/run_fiber_fc_experiment.py", Path(__file__).resolve(),
             CPP / "common/fiber_fc/tests/CMakeLists.txt"]
    files += sorted((CPP / "common/fiber_fc").glob("*.hpp"))
    files += sorted((CPP / "common/fiber_fc/tests").glob("*.cpp"))
    for ds in ("treiber_stack_fc_opt", "mcs_queue_fc", "stack_fiber_fc", "queue_fiber_fc"):
        files += sorted((CPP / "ds" / ds).glob("*.h"))
    hashes = {}
    for source in files:
        relative = source.relative_to(CPP)
        destination = root / "source" / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
        hashes[str(relative)] = hashlib.sha256(source.read_bytes()).hexdigest()
    write_json(root / "source-sha256.json", hashes)


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=list(CASES))
    parser.add_argument("--clients", nargs="+", type=positive, default=[1, 16, 256, 2048])
    parser.add_argument("--background-fibers", nargs="+", type=int, default=[0, 16])
    parser.add_argument("--carriers", type=positive, default=16)
    parser.add_argument("--cpus", help="Exact carrier CPU IDs/ranges, e.g. 16-31")
    parser.add_argument("--time-ms", type=positive, default=5000)
    parser.add_argument("--warmup-ms", type=positive, default=1000)
    parser.add_argument("--repeats", type=positive, default=5)
    parser.add_argument("--seed", type=int, default=20261209)
    parser.add_argument("--yield-every", type=int, default=100)
    parser.add_argument("--check-every", type=positive, default=4)
    parser.add_argument("--ready-wait-ns", type=positive, default=10000)
    parser.add_argument("--timeout", type=positive, default=120)
    parser.add_argument("--jobs", type=positive, default=4)
    parser.add_argument("--nasl-root", type=Path)
    parser.add_argument("--boost-root", type=Path)
    parser.add_argument("--results-dir", type=Path,
                        default=CPP / "runner/sweep_results" / datetime.now().strftime("fc_mailbox_%Y%m%d_%H%M%S_%f"))
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--dry-run", action="store_true", help="Show matrix size/settings without writing or running anything")
    args = parser.parse_args()
    for name in ("cases", "clients", "background_fibers"):
        setattr(args, name, list(dict.fromkeys(getattr(args, name))))
    if max(args.clients) > 2048 or args.carriers > 2048:
        parser.error("client and carrier counts must not exceed 2048")
    if any(not 0 <= bg <= 8192 for bg in args.background_fibers) or not 0 <= args.yield_every <= 2147483647:
        parser.error("invalid background count or yield interval")
    if max(args.check_every, args.ready_wait_ns) > 2147483647:
        parser.error("adaptive settings must not exceed 2147483647")
    if args.timeout <= max(0.7, (args.time_ms + args.warmup_ms) / 1000):
        parser.error("timeout must leave time for warmup, measurement and drain")
    try:
        args.cpus = parse_cpus(args.cpus, args.carriers)
    except ValueError as error:
        parser.error(str(error))
    if hasattr(os, "sched_getaffinity") and not set(args.cpus) <= os.sched_getaffinity(0):
        parser.error("requested CPUs are outside the process affinity mask")
    args.results_dir = args.results_dir.resolve()
    args.build_root = (args.build_root or CPP / "build_fiber_fc_mailbox" / args.results_dir.name).resolve()
    return args


def main():
    args = parse_args()
    jobs, smoke = plan(args), plan(args, smoke=True)
    settings = {**vars(args), "case_settings": {name: asdict(CASES[name]) for name in args.cases},
                "main_runs": len(jobs), "smoke_runs": len(smoke),
                "runtime_library_path": runtime_environment(args).get("LD_LIBRARY_PATH", ""),
                "measurement_and_warmup_minutes": len(jobs) * (args.time_ms + args.warmup_ms) / 60000}
    if args.dry_run:
        print(json.dumps(settings, indent=2, default=str))
        return 0
    args.results_dir.mkdir(parents=True, exist_ok=False)
    write_json(args.results_dir / "experiment.json", settings)
    write_json(args.results_dir / "plan.json", {"smoke": smoke, "main": jobs})
    failures = []
    status = 1

    def report(message):
        print(message, flush=True)
        with (args.results_dir / "run.log").open("a") as log:
            log.write(message + "\n")

    try:
        save_metadata(args.results_dir)
        report(f"Results: {args.results_dir}\nMain runs: {len(jobs)}, smoke runs: {len(smoke)}")
        test_build = args.build_root / "tests"
        test_command = ["cmake", "-S", str(CPP / "common/fiber_fc/tests"), "-B", str(test_build), "-DCMAKE_BUILD_TYPE=Release"]
        if args.boost_root:
            test_command += [f"-DBoost_ROOT={args.boost_root.resolve()}", "-DBoost_NO_SYSTEM_PATHS=ON"]
        with (args.results_dir / "tests.log").open("w") as log:
            for command in (test_command, ["cmake", "--build", str(test_build), "-j", str(args.jobs)],
                            ["ctest", "--test-dir", str(test_build), "--output-on-failure"]):
                subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT,
                               env=runtime_environment(args) if command[0] == "ctest" else None)
        for bg, name in itertools.product(args.background_fibers, args.cases):
            case = CASES[name]
            build = args.build_root / f"bg{bg}" / name
            output = args.results_dir / f"bg{bg}" / name
            output.mkdir(parents=True)
            report(f"Building bg{bg}/{name}")
            with (output / "build.log").open("w") as log:
                subprocess.run(["cmake", "-S", str(CPP), "-B", str(build), *cmake_options(args, case, bg)],
                               check=True, stdout=log, stderr=subprocess.STDOUT)
                subprocess.run(["cmake", "--build", str(build), "-j", str(args.jobs), "--target",
                                *[ds + ".debra" for ds in case.ds]], check=True, stdout=log, stderr=subprocess.STDOUT)
        # All variants are built before a randomized measurement schedule starts.
        for phase, schedule in (("smoke", smoke), ("main", jobs)):
            for i, job in enumerate(schedule, 1):
                report(f"{phase} {i}/{len(schedule)}: bg{job['background']}/{job['case']} "
                       f"{job['ds']} clients={job['clients']} repeat={job['repeat']}")
                try:
                    run_job(args, job, phase == "smoke")
                except (subprocess.SubprocessError, OSError, ValueError) as error:
                    failures.append({"phase": phase, **job, "error": str(error)})
                    write_json(args.results_dir / "failures.json", failures)
                    report(f"FAILED: {error}")
                    if phase == "smoke":
                        return 1
        status = int(bool(failures))
        return status
    except (subprocess.SubprocessError, OSError, ValueError) as error:
        failures.append({"phase": "setup", "error": str(error)})
        report(f"FAILED before main measurements: {error}")
        return 1
    except KeyboardInterrupt:
        status = 130
        failures.append({"phase": "interrupted", "error": "KeyboardInterrupt"})
        return status
    finally:
        write_json(args.results_dir / "failures.json", failures)
        (args.results_dir / "exit-code.txt").write_text(f"{status}\n")


if __name__ == "__main__":
    sys.exit(main())
