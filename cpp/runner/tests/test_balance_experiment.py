import contextlib
import csv
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_balance_experiment as runner


class BalanceExperimentTests(unittest.TestCase):
    def test_matched_variants_and_reproducible_order(self):
        args = runner.arguments(["--cpus", "16-31", "--dry-run"])
        jobs = runner.plan(args)
        self.assertEqual(jobs, runner.plan(args))
        self.assertEqual(len(jobs), 480)
        self.assertEqual(len({tuple(j.values()) for j in jobs}), len(jobs))
        for job in jobs:
            cfg = runner.configuration(args, job, False)
            self.assertEqual(cfg["cpu_ids"], list(range(16, 32)))
            self.assertEqual((cfg["initial"], cfg["added"]), (64, 1024))
            self.assertEqual(cfg["period"] > 0, job["scheduler"] == "balance")
            self.assertIn({**job, "placement": "spread" if job["placement"] == "burst" else "burst"}, jobs)
        self.assertEqual(len(runner.plan(args, smoke=True)), 64)

    def test_invalid_trials_and_dry_run(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for extra in (["--carriers", "1"], ["--initial", "17"], ["--added", "1"], ["--added", "2048"],
                          ["--yield-every", "0"], ["--periods", "0"], ["--window-ms", "73"],
                          ["--after-ms", "300"], ["--timeout", "8"], ["--cpus", "16-30"]):
                with self.subTest(extra=extra), self.assertRaises(SystemExit):
                    runner.arguments(["--dry-run", *extra])
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            dest = Path(tmp) / "trial"
            self.assertEqual(runner.main(["--dry-run", "--results-dir", str(dest)]), 0)
            self.assertFalse(dest.exists())

    def test_smoke_time_in_budget_and_timeout(self):
        argv = ["--dry-run", "--warmup-ms", "0", "--before-ms", "100", "--after-ms", "400"]
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            runner.arguments([*argv, "--timeout", "2"])
        with contextlib.redirect_stdout(io.StringIO()) as output:
            runner.main([*argv, "--timeout", "4", "--smoke-only"])
        settings = json.loads(output.getvalue())
        a = runner.arguments(argv)
        cfg = runner.configuration(a, runner.plan(a, smoke=True)[0], True)
        duration_ms = sum(cfg[k] for k in ("warmup_ms", "before_ms", "after_ms"))
        self.assertEqual(settings["timed_minutes"], round(duration_ms * settings["smoke_runs"] / 60000, 2))

    def test_driver_failure_includes_diagnostic(self):
        def failed(cmd, **options):
            options["stdout"].write("no full window after submission\n")
            return subprocess.CompletedProcess(cmd, 1)

        with tempfile.TemporaryDirectory() as tmp, patch.object(runner.subprocess, "run", side_effect=failed):
            args = runner.arguments(["--dry-run", "--results-dir", tmp])
            with self.assertRaisesRegex(ValueError, "no full window after submission"):
                runner.run_trial(args, runner.plan(args, smoke=True)[0], True)

    def test_recovery_requires_consecutive_full_windows(self):
        data = {"config": {"window_ms": 100, "before_ms": 200}, "windows": [
            {"start_ms": i * 100, "phase": phase, "jain": value}
            for i, (phase, value) in enumerate([("before", 1), ("before", 1), ("transition", None),
                                                ("after", 1), ("after", 1), ("after", 0.89),
                                                ("after", 0.9), ("after", 1), ("after", 0.95)])]}
        self.assertEqual(runner.recovery_ms(data), 700)
        data["windows"][-2]["jain"] = None
        self.assertIsNone(runner.recovery_ms(data))

    def test_validate_includes_starved_clients_and_excludes_transition(self):
        cfg = dict(cpu_ids=[3, 2], initial=2, added=2, placement="burst", period=0,
                   window_ms=100, before_ms=100, after_ms=400)
        job = dict(runtime="boost", workload="compute")
        windows = [
            dict(start_ms=0, phase="before", jain=1, clients_by_cpu=[1, 1], operations=2, clients=2, zero_progress=0),
            dict(start_ms=100, phase="transition", jain=None, clients_by_cpu=[1, 2], operations=100),
            *[dict(start_ms=t, phase="after", jain=0.5, clients_by_cpu=[1, 1], operations=2,
                   clients=4, zero_progress=2) for t in (200, 300, 400)]]
        data = dict(**job, config=cfg, bench_yield_every=100, producer_cpus=[3], probes=0,
                    proactive_moves=0, windows=windows, after_operations_by_client=[3, 3, 0, 0],
                    submission_ms=7, before={"operations": 2}, after={"operations": 6, "jain": 0.5},
                    creation_to_first_run_ns={"count": 2})
        runner.validate(data, job, cfg, 100)
        for key, value in (("bench_yield_every", 1), ("after_operations_by_client", [3, 3]),
                           ("probes", 3), ("after", {"operations": 6, "jain": 1})):
            with self.subTest(key=key), self.assertRaises(ValueError):
                runner.validate({**data, key: value}, job, cfg, 100)
        windows[1]["jain"] = 1
        with self.assertRaises(ValueError):
            runner.validate(data, job, cfg, 100)

    def test_summary_keeps_nonrecoveries_visible(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = dict(runtime="boost", workload="compute", scheduler="balance", period=16, placement="burst")
            runner.summarize(root, [dict(**base, repeat=i, recovery_ms=ms)
                                    for i, ms in enumerate([400, None, 800])])
            with (root / "summary.csv").open() as f:
                row, = list(csv.DictReader(f))
            self.assertEqual((row["runs"], row["recovered_runs"], float(row["recovery_ms"])), ("3", "2", 600))

    def test_smoke_failure_stops_measurements_and_preserves_report(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(runner, "build"), patch.object(runner, "metadata"), \
                patch.object(runner.os, "sched_getaffinity", return_value={0, 1, 2, 3}, create=True), \
                patch.object(runner.os, "sched_setaffinity", create=True) as bind, \
                patch.object(runner, "run_trial", side_effect=subprocess.TimeoutExpired("trial", 1)) as execute, \
                contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp) / "reports"
            argv = ["--carriers", "2", "--cpus", "3,2", "--results-dir", str(root)]
            self.assertEqual(runner.main(argv), 1)
            execute.assert_called_once()
            self.assertEqual(bind.call_args_list, [call(0, [3, 2]), call(0, {0, 1, 2, 3})])
            self.assertEqual((root / "exit-code.txt").read_text().strip(), "1")
            self.assertEqual(json.loads((root / "failures.json").read_text())[0]["phase"], "smoke")
            with self.assertRaises(SystemExit):
                runner.main(argv)


if __name__ == "__main__":
    unittest.main()
