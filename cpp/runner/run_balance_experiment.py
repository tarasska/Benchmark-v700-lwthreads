#!/usr/bin/env python3
"""Measure how cooperative schedulers handle a burst of long-lived clients on Linux."""
import argparse
import csv
from datetime import datetime
import itertools
import json
import math
import os
from pathlib import Path
import random
import shutil
import statistics
import subprocess
import sys

from run_fiber_fc_experiment import CPP, parse_cpus, positive
from run_fiber_fc_mailbox_experiment import runtime_environment, write_json


SCHEDULERS = {"argobots": ("basic", "single", "control"), "boost": ("native", "shared", "control")}
DEFAULT_WORKLOADS = ("compute", "mcs_queue_fc", "treiber_stack_fc_opt", "mcs_queue_lf")
WORKLOADS = (*DEFAULT_WORKLOADS, "treiber_stack_lf")
# Full-sized arrivals can take over a second on a heavily oversubscribed host.
SMOKE_MS = dict(warmup_ms=100, before_ms=200, after_ms=2500)
SMOKE_SECONDS = sum(SMOKE_MS.values()) / 1000


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtimes", nargs="+", choices=SCHEDULERS, default=list(SCHEDULERS))
    parser.add_argument("--workloads", nargs="+", choices=WORKLOADS, default=list(DEFAULT_WORKLOADS))
    parser.add_argument("--periods", nargs="+", type=positive, default=[16, 64, 256],
                        help="Dispatch intervals for proactive balancing, in addition to controls")
    parser.add_argument("--carriers", type=positive, default=16)
    parser.add_argument("--cpus", help="One CPU per carrier, e.g. 16-31")
    parser.add_argument("--initial", type=positive, help="Initial clients (default: 4 per carrier)")
    parser.add_argument("--added", type=positive, default=1024)
    parser.add_argument("--warmup-ms", type=int, default=500)
    parser.add_argument("--before-ms", type=positive, default=2000)
    parser.add_argument("--after-ms", type=positive, default=6000)
    parser.add_argument("--window-ms", type=positive, default=100)
    parser.add_argument("--yield-every", type=positive, default=100)
    parser.add_argument("--repeats", type=positive, default=5)
    parser.add_argument("--seed", type=int, default=20261213)
    parser.add_argument("--jobs", type=positive, default=4)
    parser.add_argument("--timeout", type=positive, default=120, help="Per-process timeout in seconds")
    parser.add_argument("--nasl-root", type=Path, default=CPP / "nasl-tools")
    parser.add_argument("--boost-root", type=Path)
    parser.add_argument("--results-dir", type=Path,
                        default=CPP / "runner/sweep_results" / datetime.now().strftime("balance_%Y%m%d_%H%M%S_%f"))
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--smoke-only", action="store_true")
    parser.add_argument("--dry-run", action="store_true", help="Print settings without writing files or building")
    a = parser.parse_args(argv)
    for key in ("runtimes", "workloads", "periods"):
        setattr(a, key, list(dict.fromkeys(getattr(a, key))))
    a.initial = a.initial or 4 * a.carriers
    if a.carriers < 2 or a.initial + a.added > 2048 or a.initial % a.carriers or a.added % a.carriers:
        parser.error("need at least 2 carriers and two positive multiples of --carriers totaling at most 2048")
    if a.warmup_ms < 0 or max(a.warmup_ms, a.before_ms, a.after_ms) > 3600000:
        parser.error("phase durations must be between 0 and 3600000 ms")
    if (a.before_ms % a.window_ms or a.after_ms % a.window_ms or a.after_ms < 4 * a.window_ms
            or (a.before_ms + a.after_ms) // a.window_ms > 4096):
        parser.error("use whole windows, at least 4 after arrival and at most 4096 overall")
    if max(a.periods + [a.yield_every]) > 2147483647:
        parser.error("intervals must be at most 2147483647")
    if a.timeout <= max(SMOKE_SECONDS, (a.warmup_ms + a.before_ms + a.after_ms) / 1000):
        parser.error("timeout must allow warmup, measurement and shutdown")
    try:
        a.cpus = parse_cpus(a.cpus, a.carriers)
    except ValueError as e:
        parser.error(str(e))
    if not a.dry_run and hasattr(os, "sched_getaffinity") and not set(a.cpus) <= os.sched_getaffinity(0):
        parser.error("requested CPUs are outside the process affinity mask")
    a.results_dir = a.results_dir.resolve()
    a.build_root = (a.build_root or CPP / "build/balance" / a.results_dir.name).resolve()
    return a


def plan(a, smoke=False):
    jobs = []
    for runtime in a.runtimes:
        variants = [(name, 0) for name in SCHEDULERS[runtime]]
        variants += [("balance", p) for p in (a.periods[:1] if smoke else a.periods)]
        for (scheduler, period), workload, placement, repeat in itertools.product(
                variants, a.workloads, ("spread", "burst"), range(1, 2 if smoke else a.repeats + 1)):
            jobs.append(dict(runtime=runtime, scheduler=scheduler, period=period, workload=workload,
                             placement=placement, repeat=repeat))
    random.Random(a.seed + int(smoke)).shuffle(jobs)
    return jobs


def configuration(a, job, smoke):
    timing = SMOKE_MS if smoke else dict(warmup_ms=a.warmup_ms, before_ms=a.before_ms, after_ms=a.after_ms)
    return dict(cpu_ids=a.cpus, initial=a.initial, added=a.added,
                scheduler=job["scheduler"], period=job["period"], placement=job["placement"],
                window_ms=100 if smoke else a.window_ms, **timing)


def build(a, runtime):
    build_dir = a.build_root / runtime
    abt = runtime == "argobots"
    options = ["-G", "Unix Makefiles", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_BALANCE_EXPERIMENT=ON",
               f"-DUSE_ARGOBOTS={'ON' if abt else 'OFF'}", f"-DUSE_BOOST_FIBERS={'OFF' if abt else 'ON'}",
               f"-DBENCH_YIELD_EVERY={a.yield_every}", f"-DNASL_ROOT={a.nasl_root.resolve()}"]
    if not abt and a.boost_root:
        options.append(f"-DBoost_ROOT={a.boost_root.resolve()}")
    with (a.results_dir / f"build_{runtime}.log").open("w") as log:
        for cmd in (["cmake", "-S", str(CPP), "-B", str(build_dir), *options],
                    ["cmake", "--build", str(build_dir), "-j", str(a.jobs), "--target",
                     *["balance_" + name for name in a.workloads]]):
            print(*cmd, file=log, flush=True)
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True)


def validate(data, job, cfg, interval):
    if (data["config"] != cfg or data["runtime"] != job["runtime"] or data["workload"] != job["workload"]
            or data["bench_yield_every"] != interval):
        raise ValueError("wrong binary or trial configuration")
    cpus = cfg["cpu_ids"]
    producers = len(cpus) if cfg["placement"] == "spread" else 1
    if len(data["producer_cpus"]) != producers or not set(data["producer_cpus"]) <= set(cpus):
        raise ValueError("wrong producer count or CPU assignment")
    if data["creation_to_first_run_ns"]["count"] != cfg["added"]:
        raise ValueError("incomplete first dispatch samples")
    if not 0 <= data["proactive_moves"] <= data["probes"] or (not cfg["period"] and data["probes"]):
        raise ValueError("inconsistent balancing counters")
    window = cfg["window_ms"]
    if len(data["windows"]) != (cfg["before_ms"] + cfg["after_ms"]) // window:
        raise ValueError("incomplete timeline")
    for i, row in enumerate(data["windows"]):
        t = i * window
        phase = ("before" if t < cfg["before_ms"] else
                 "transition" if t <= cfg["before_ms"] + data["submission_ms"] else "after")
        if row["start_ms"] != t or row["phase"] != phase or len(row["clients_by_cpu"]) != len(cpus):
            raise ValueError("wrong window boundaries or CPU count")
        if phase == "transition":
            if row["jain"] is not None:
                raise ValueError("fairness must exclude partial arrivals")
            continue
        n = cfg["initial"] + (cfg["added"] if phase == "after" else 0)
        if row["clients"] != n or sum(row["clients_by_cpu"]) + row["zero_progress"] != n:
            raise ValueError("lost clients, including zero-progress clients")
    for phase in ("before", "after"):
        ops = sum(r["operations"] for r in data["windows"] if r["phase"] == phase)
        if ops <= 0 or ops != data[phase]["operations"]:
            raise ValueError(f"inconsistent {phase} operation counts")
    counts = data["after_operations_by_client"]
    if len(counts) != cfg["initial"] + cfg["added"] or sum(counts) != data["after"]["operations"]:
        raise ValueError("incomplete post-arrival counters")
    jain = sum(counts) ** 2 / (len(counts) * sum(x * x for x in counts))
    if not math.isclose(jain, data["after"]["jain"]):
        raise ValueError("wrong post-arrival Jain index")


def recovery_ms(data):
    consecutive = 0
    cfg = data["config"]
    for row in data["windows"]:
        if row["phase"] == "after" and (row["jain"] or 0) >= 0.9:
            consecutive += 1
            if consecutive == 3:
                return row["start_ms"] + cfg["window_ms"] - cfg["before_ms"]
        else:
            consecutive = 0
    return None


def run_trial(a, job, smoke):
    cfg = configuration(a, job, smoke)
    name = job["scheduler"] + (f"_{job['period']}" if job["period"] else "")
    dest = (a.results_dir / ("smoke" if smoke else "runs") / job["runtime"] / name
            / job["workload"] / job["placement"] / f"v{job['repeat']}")
    dest.mkdir(parents=True)
    write_json(dest / "config.json", cfg)
    exe = a.build_root / job["runtime"] / ("balance_" + job["workload"])
    result = dest / "result.json"
    log_path = dest / "run.log"
    with log_path.open("w") as log:
        process = subprocess.run([str(exe), str(dest / "config.json"), str(result)], timeout=a.timeout,
                                 stdout=log, stderr=subprocess.STDOUT, env=runtime_environment(a))
    if process.returncode:
        detail = log_path.read_text(errors="replace").strip()[-512:]
        raise ValueError(f"trial exited with {process.returncode} ({log_path}): {detail}")
    data = json.loads(result.read_text())
    validate(data, job, cfg, a.yield_every)
    return data


def metrics(data):
    counts = data["after_operations_by_client"]
    added = data["config"]["added"]
    after = data["after"]
    return dict(before_jain=data["before"]["jain"], after_jain=after["jain"],
                before_ops_s=data["before"]["throughput_ops_s"], after_ops_s=after["throughput_ops_s"],
                zero_progress=after["zero_progress"], top_w_minus_one_percent=after["top_w_minus_one_percent"],
                new_clients_percent=100 * sum(counts[-added:]) / sum(counts),
                submission_ms=data["submission_ms"], recovery_ms=recovery_ms(data),
                first_run_p99_ns=data["creation_to_first_run_ns"]["p99"],
                yield_p99_ns=data["external_yield_ns"]["p99"], probes=data["probes"],
                proactive_moves=data["proactive_moves"], producer_cpus=len(set(data["producer_cpus"])))


def write_rows(path, rows):
    if not rows:
        return
    with path.open("w", newline="") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def summarize(root, runs):
    write_rows(root / "runs.csv", runs)
    groups = {}
    keys = ("runtime", "scheduler", "period", "workload", "placement")
    for row in runs:
        groups.setdefault(tuple(row[k] for k in keys), []).append(row)
    summary = []
    for key, samples in sorted(groups.items()):
        entry = dict(zip(keys, key))
        entry["runs"] = len(samples)
        entry["recovered_runs"] = sum(s["recovery_ms"] is not None for s in samples)
        for field in samples[0]:
            if field not in keys and field != "repeat":
                values = [s[field] for s in samples if s[field] is not None]
                entry[field] = statistics.median(values) if values else None
        summary.append(entry)
    write_rows(root / "summary.csv", summary)


def metadata(a):
    for filename, cmd in (("cpu.txt", ["lscpu"]), ("revision.txt", ["git", "rev-parse", "HEAD"]),
                          ("status.txt", ["git", "status", "--short"]),
                          ("submodules.txt", ["git", "submodule", "status", "--", "argobots", "json", "nasl-tools"])):
        if shutil.which(cmd[0]):
            with (a.results_dir / filename).open("w") as f:
                subprocess.run(cmd, cwd=CPP, stdout=f, stderr=subprocess.STDOUT)
    sources = [Path(__file__).resolve(), CPP / "CMakeLists.txt", CPP / "common/fiber_fc/work_stealing.hpp",
               CPP / "microbench/periodic_balance.h", CPP / "runner/run_fiber_fc_experiment.py",
               CPP / "runner/run_fiber_fc_mailbox_experiment.py",
               CPP / "microbench/worker_progress.h", CPP / "microbench/periodic_yield.h",
               CPP / "microbench/latency.h", CPP / "microbench/fiber_cpu_affinity.h"]
    sources += [p for p in (CPP / "microbench/balance").glob("*") if p.suffix in (".cpp", ".h", ".cmake")]
    for ds in a.workloads:
        if ds != "compute":
            sources.append(CPP / "ds" / ds / ("stack.h" if "stack" in ds else "queue.h"))
    for path in sources:
        copy = a.results_dir / "source" / path.relative_to(CPP)
        copy.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(path, copy)


def main(argv=None):
    a = arguments(argv)
    smoke, trials = plan(a, True), [] if a.smoke_only else plan(a)
    seconds = len(smoke) * SMOKE_SECONDS + len(trials) * (a.warmup_ms + a.before_ms + a.after_ms) / 1000
    settings = dict(**vars(a), smoke_runs=len(smoke), main_runs=len(trials),
                    timed_minutes=round(seconds / 60, 2), allocator=os.environ.get("LD_PRELOAD", ""),
                    malloc_conf=os.environ.get("MALLOC_CONF", ""))
    if a.dry_run:
        print(json.dumps(settings, indent=2, default=str))
        return 0
    if a.results_dir.exists():
        raise SystemExit(f"Results directory already exists: {a.results_dir}")
    a.results_dir.mkdir(parents=True)
    write_json(a.results_dir / "experiment.json", settings)
    write_json(a.results_dir / "plan.json", dict(smoke=smoke, main=trials))
    failures = []
    status = 1
    original_affinity = None

    def log(message):
        print(message, flush=True)
        with (a.results_dir / "run.log").open("a") as f:
            print(message, file=f)

    try:
        log(f"Results: {a.results_dir} | {len(smoke)} smoke, {len(trials)} main | timed {seconds / 60:.1f} min")
        metadata(a)
        for runtime in a.runtimes:
            log(f"Building {runtime}")
            build(a, runtime)
        # Child processes inherit this mask before allocating the collection,
        # samples and stacks. Individual workers bind to one CPU afterwards.
        if hasattr(os, "sched_setaffinity"):
            original_affinity = os.sched_getaffinity(0)
            os.sched_setaffinity(0, a.cpus)
        for phase, jobs in (("smoke", smoke), ("main", trials)):
            if not jobs:
                continue
            root = a.results_dir / "smoke" if phase == "smoke" else a.results_dir
            root.mkdir(exist_ok=True)
            runs, timeline = [], []
            for i, job in enumerate(jobs, 1):
                log(f"{phase} {i}/{len(jobs)} " + " ".join(map(str, job.values())))
                try:
                    data = run_trial(a, job, phase == "smoke")
                    runs.append({**job, **metrics(data)})
                    for row in data["windows"]:
                        timeline.append({**job, **row, "clients_by_cpu": json.dumps(row["clients_by_cpu"])})
                except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as e:
                    failures.append(dict(phase=phase, **job, error=str(e)))
                    write_json(a.results_dir / "failures.json", failures)
                    log(f"FAILED {e}")
                    if phase == "smoke":
                        return 1
            summarize(root, runs)
            write_rows(root / "timeline.csv", timeline)
        status = int(bool(failures))
        log(f"Finished with {len(failures)} failed trials. Results: {a.results_dir}")
        return status
    except (OSError, ValueError, subprocess.SubprocessError) as e:
        failures.append(dict(phase="setup", error=str(e)))
        log(f"FAILED {e}")
        return 1
    except KeyboardInterrupt:
        failures.append(dict(phase="interrupted"))
        status = 130
        return status
    finally:
        write_json(a.results_dir / "failures.json", failures)
        (a.results_dir / "exit-code.txt").write_text(f"{status}\n")
        if original_affinity is not None:
            os.sched_setaffinity(0, original_affinity)


if __name__ == "__main__":
    sys.exit(main())
