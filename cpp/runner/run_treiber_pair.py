#!/usr/bin/env python3
"""Paired Treiber stack replication of the 8-carrier queue experiment."""
import argparse
import os
from pathlib import Path
import shutil
from statistics import median
import tarfile

import run_balance_experiment as bench

WORKLOAD = "treiber_stack_lf"
ORDERS = "AB AB BA BA AB AB AB BA BA BA".split()  # Same block order as the queue.
ADDED = {"A": 512, "B": 256}
N, W, K = 576, 8, 100
EQUAL_SECONDS = 3.55
CALIBRATIONS = 5


def periods(rate):
    # Invert t_equal = (W-1) * added * K * P / R. Round only the first period.
    p = max(1, round(EQUAL_SECONDS * rate / ((W-1) * ADDED["A"] * K)))
    return {"A": p, "B": 2*p}


def forecast_ms(rate, added, period):
    """Same finite-window model as for the queue, evaluated before the main trials."""
    budget = rate * .1 / (W * K)
    consecutive = 0
    for i in range(1, 60):
        moved = min(added * (W-1)/W, rate * (i+.5) * .1 / (W*K*period))
        high = (N-added)/W + added - moved
        second = 0
        for size in [high] + [(N-high)/(W-1)]*(W-1):
            q = budget/size
            fraction = q % 1
            second += size * (q*q + fraction*(1-fraction))
        jain = (W*budget)**2 / (N*second)
        consecutive = consecutive + 1 if jain >= .9 else 0
        if consecutive == 3:
            return (i+1)*100
    return None


def placement_ms(data):
    consecutive = 0
    cfg = data["config"]
    for row in data["windows"]:
        good = (row["phase"] == "after" and row["zero_progress"] == 0
                and all(abs(n - N//W) <= 1 for n in row["clients_by_cpu"]))
        consecutive = consecutive + 1 if good else 0
        if consecutive == 3:
            return row["start_ms"] + cfg["window_ms"] - cfg["before_ms"]
    return None


def job(runtime, repeat, variant="control", period=0):
    added = ADDED["A" if variant == "control" else variant]
    return dict(runtime=runtime, repeat=repeat, workload=WORKLOAD, variant=variant,
                initial=N-added, added=added, period=period, scheduler="balance" if period else "control",
                placement="burst" if period else "spread")


def pairs(rates):
    runtimes = list(bench.SCHEDULERS)
    return [job(rt, block, v, periods(rates[rt])[v])
            for block, order in enumerate(ORDERS, 1) for v in order
            for rt in (runtimes if block % 2 else reversed(runtimes))]


def run_phase(args, phase, jobs):
    results = []
    for i, trial in enumerate(jobs, 1):
        print(f"{phase} {i}/{len(jobs)} {trial['runtime']} {trial['variant']} P={trial['period']}", flush=True)
        args.initial, args.added = trial["initial"], trial["added"]
        d = bench.run_trial(args, trial, phase == "smoke")
        expected = args.cpus if trial["placement"] == "spread" else args.cpus[:1]
        if d["producer_cpus"] != expected or d["submission_ms"] >= args.window_ms:
            raise ValueError(f"Unexpected source CPU or arrival duration: {trial}, "
                             f"CPUs={d['producer_cpus']}, arrival={d['submission_ms']} ms")
        results.append(dict(**trial, **bench.metrics(d), placement_ms=placement_ms(d)))
    bench.write_rows(args.results_dir / (phase + ".csv"), results)
    return results


def comparison(rows, runtime):
    samples = {v: [x for x in rows if x["runtime"] == runtime and x["variant"] == v] for v in ADDED}

    def med(v, key):
        values = [x[key] for x in samples[v]]
        return median(values) if None not in values else None

    ta, tb = (med(v, "recovery_ms") for v in ADDED)
    ua, ub = (med(v, "placement_ms") for v in ADDED)
    gain = ta - tb if None not in (ta, tb) else None
    change = ub - ua if None not in (ua, ub) else None
    return dict(runtime=runtime, t_a_ms=ta, t_b_ms=tb, u_a_ms=ua, u_b_ms=ub,
                gain_ms=gain, placement_change_ms=change,
                on_time_a=sum(x["recovery_ms"] is not None and x["recovery_ms"] <= 3000 for x in samples["A"]),
                on_time_b=sum(x["recovery_ms"] is not None and x["recovery_ms"] <= 3000 for x in samples["B"]),
                passed=None if None in (gain, change) else gain >= 400 and abs(change) <= 200)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpus", default="16-23")
    parser.add_argument("--nasl-root", type=Path, default=bench.CPP / "nasl-tools")
    parser.add_argument("--results-dir", type=Path, required=True)
    parser.add_argument("--dry-run", action="store_true")
    opts = parser.parse_args(argv)
    args = bench.arguments(["--workloads", WORKLOAD, "--cpus", opts.cpus, "--carriers", str(W),
                            "--nasl-root", str(opts.nasl_root), "--boost-root", str(opts.nasl_root/"external/boost"),
                            "--results-dir", str(opts.results_dir), "--yield-every", str(K),
                            "--warmup-ms", "500", "--before-ms", "2000", "--after-ms", "6000", "--window-ms", "100"]
                           + (["--dry-run"] if opts.dry_run else []))
    root = args.results_dir
    smoke = [job(rt, 1, v, p) for rt in args.runtimes for v, p in (("control", 0), ("A", 68), ("B", 136))]
    controls = [job(rt, i) for i in range(1, CALIBRATIONS+1) for rt in args.runtimes]
    count = len(ORDERS) * len(ADDED) * len(args.runtimes)
    timed = (len(controls) + count) * (args.warmup_ms + args.before_ms + args.after_ms) / 1000
    timed += len(smoke) * bench.SMOKE_SECONDS
    print(f"Results: {root} | CPUs {args.cpus} | {len(smoke)} smoke, {len(controls)} calibration, "
          f"{count} paired trials | {timed/60:.1f} min timed", flush=True)
    if args.dry_run:
        return
    if not hasattr(os, "sched_getaffinity"):
        parser.error("use the Linux benchmark host for measurements")
    archive = Path(str(root) + ".tar.gz")
    part = Path(str(archive) + ".part")
    if archive.exists() or root.exists() or part.exists():
        raise SystemExit(f"Results or archive already exist: {root}")
    root.mkdir(parents=True)
    original = os.sched_getaffinity(0)
    try:
        settings = {k: v for k, v in vars(args).items() if k not in ("initial", "added", "periods", "seed", "repeats")}
        bench.write_json(root/"experiment.json", dict(**settings, orders=ORDERS, added=ADDED, equal_seconds=EQUAL_SECONDS,
                         allocator=os.environ.get("LD_PRELOAD", ""), malloc_conf=os.environ.get("MALLOC_CONF", ""),
                         min_gain_ms=400, max_abs_change_ms=200, threshold=.9, consecutive=3, deadline_ms=3000))
        bench.metadata(args)
        shutil.copyfile(__file__, root/"source/runner/run_treiber_pair.py")
        for rt in args.runtimes:
            print(f"Building {rt}", flush=True)
            bench.build(args, rt)
        os.sched_setaffinity(0, args.cpus)
        run_phase(args, "smoke", smoke)
        calibration = run_phase(args, "calibration", controls)
        rates = {rt: median(x["after_ops_s"] for x in calibration if x["runtime"] == rt) for rt in args.runtimes}
        forecast = [dict(runtime=rt, variant=v, rate=rate, period=p, t_ms=forecast_ms(rate, ADDED[v], p))
                    for rt, rate in rates.items() for v, p in periods(rate).items()]
        bench.write_rows(root/"forecast.csv", forecast)
        for row in forecast:
            print("Forecast", row, flush=True)
        trials = pairs(rates)
        bench.write_json(root/"plan.json", dict(smoke=smoke, calibration=controls, main=trials))
        results = run_phase(args, "main", trials)
        summary = [comparison(results, rt) for rt in args.runtimes]
        bench.write_rows(root/"summary.csv", summary)
        for row in summary:
            print(row, flush=True)
    except (Exception, KeyboardInterrupt) as exc:
        bench.write_json(root/"failures.json", [repr(exc)])
        (root/"exit-code.txt").write_text("1\n")
        raise
    finally:
        os.sched_setaffinity(0, original)
    bench.write_json(root/"failures.json", [])
    (root/"exit-code.txt").write_text("0\n")
    with tarfile.open(part, "x:gz") as tar:
        tar.add(root, arcname=".")
    part.rename(archive)
    print(f"DONE {archive}", flush=True)


if __name__ == "__main__":
    main()
