import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_fiber_fc_mailbox_experiment as runner


class MailboxExperimentTests(unittest.TestCase):
    def arguments(self, *extra):
        with patch.object(sys, "argv", ["runner", "--cpus", "16-31", *extra]), \
             patch.object(runner.os, "sched_getaffinity", return_value=set(range(16, 32)), create=True):
            return runner.parse_args()

    def test_matrix_is_complete_randomized_and_reproducible(self):
        args = self.arguments()
        jobs = runner.plan(args)
        self.assertEqual(len(jobs), 640)
        self.assertEqual(len(runner.plan(args, smoke=True)), 64)
        self.assertEqual(jobs, runner.plan(args))
        keys = [tuple(job.values()) for job in jobs]
        self.assertEqual(len(set(keys)), len(keys))
        self.assertGreater(sum(a["case"] != b["case"] for a, b in zip(jobs, jobs[1:])), 100)
        args.seed += 1
        changed = runner.plan(args)
        self.assertNotEqual(jobs, changed)
        self.assertEqual({tuple(job.values()) for job in changed}, set(keys))

    def test_warmup_and_case_flags_are_explicit(self):
        args = self.arguments()
        config = runner.configuration(16, 256, 5000, 1000)
        self.assertEqual(config["warmUp"]["coroutines"], 256)
        self.assertEqual(config["warmUp"]["stopCondition"]["workTime"], 1000)
        self.assertEqual(config["test"]["stopCondition"]["workTime"], 5000)
        self.assertEqual(runner.configuration(16, 256, 5000)["warmUp"]["coroutines"], 0)
        options = runner.cmake_options(args, runner.CASES["mailbox_adaptive64"], 16)
        for setting in ("-DFIBER_FC_EXECUTOR=mailbox", "-DFIBER_FC_SCHEDULER=control",
                        "-DFIBER_FC_PIN_SERVICE=ON", "-DFIBER_FC_ADAPTIVE=ON", "-DBENCH_BACKGROUND_FIBERS=16"):
            self.assertIn(setting, options)
        self.assertIn("-DFIBER_FC_DETAILED_STATS=OFF",
                      runner.cmake_options(args, runner.CASES["mailbox_local64_light"], 0))

    def test_timeout_includes_warmup_and_unavailable_cpu_is_rejected(self):
        with self.assertRaises(SystemExit):
            self.arguments("--warmup-ms", "10000", "--timeout", "10")
        with self.assertRaises(SystemExit):
            self.arguments("--cpus", "0-15")

    def test_custom_boost_transitive_libraries_are_visible_to_children(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lib").mkdir()
            args = self.arguments("--boost-root", tmp)
            with patch.dict(runner.os.environ, {"LD_LIBRARY_PATH": "/existing/lib"}):
                env = runner.runtime_environment(args)
                self.assertEqual(env["LD_LIBRARY_PATH"], str(root.resolve() / "lib") + ":/existing/lib")
                self.assertEqual(runner.os.environ["LD_LIBRARY_PATH"], "/existing/lib")

    def result(self, args, job):
        case = runner.CASES[job["case"]]
        n = job["clients"]
        return {"sum_num_operations_total": n * 7, "sum_num_operations_by_thread": [7] * n,
                "worker_count": n, "first_time_thread_terminate_by_thread": [100001] * n,
                "max_time_thread_terminate_total": 100001, "bench_yield_every": args.yield_every,
                "latency_ns": {"all": {"count": n * 7}},
                "fiber_scheduler": {"mode": case.scheduler, "cpu_ids": args.cpus, "carriers": args.carriers,
                                    "background_fibers": job["background"], "detailed_stats": case.detailed},
                "fiber_fc": {"executor": case.executor, "service_pinned": case.pin, "adaptive": case.adaptive,
                             "max_batch_size": case.batch, "check_every": args.check_every,
                             "ready_wait_ns": args.ready_wait_ns, "adaptive_wait_source": "local_ready_since",
                             "detailed_stats": case.detailed, "operations": n * 7,
                             "publication_to_execution_ns": {"count": n * 7 if case.detailed else 0},
                             "completion_to_return_ns": {"count": n * 7 if case.detailed else 0}}}

    def test_process_receives_cpus_and_bad_results_are_quarantined(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = self.arguments("--results-dir", tmp, "--build-root", str(Path(tmp) / "build"))
            job = dict(background=16, case="mailbox_local64", ds="stack_fiber_fc", clients=16, repeat=1)
            data = self.result(args, job)
            commands = []

            def run(command, **kwargs):
                commands.append(command)
                path = Path(command[command.index("-result-file") + 1])
                path.write_text(json.dumps(data))

            with patch.object(runner.subprocess, "run", side_effect=run):
                runner.run_job(args, job, smoke=False)
            self.assertEqual(commands[0][-2:], ["-fiber-cpus", ",".join(map(str, range(16, 32)))])
            config = json.loads(Path(commands[0][commands[0].index("-json-file") + 1]).read_text())
            self.assertEqual(config["warmUp"]["stopCondition"]["workTime"], 1000)
            data["fiber_fc"]["executor"] = "promise"
            with patch.object(runner.subprocess, "run", side_effect=run), self.assertRaisesRegex(ValueError, "executor"):
                runner.run_job(args, job, smoke=False)
            result = Path(commands[-1][commands[-1].index("-result-file") + 1])
            self.assertFalse(result.exists())
            self.assertTrue(result.with_name("failed_cops16.json").exists())

    def test_light_stats_and_trimmed_zero_progress_counters(self):
        args = self.arguments()
        job = dict(background=0, case="mailbox_local64_light", ds="queue_fiber_fc", clients=16, repeat=1)
        data = self.result(args, job)
        data["sum_num_operations_by_thread"] = [112]
        runner.validate_result(data, job, args)
        data["fiber_fc"]["completion_to_return_ns"]["count"] = 112
        with self.assertRaisesRegex(ValueError, "sample count"):
            runner.validate_result(data, job, args)

    def test_smoke_failure_prevents_main_measurements_and_records_exit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "results"
            args = self.arguments("--results-dir", str(root), "--build-root", str(Path(tmp) / "build"),
                                  "--cases", "mailbox", "--clients", "1", "--background-fibers", "0")
            with patch.object(runner, "parse_args", return_value=args), patch.object(runner, "save_metadata"), \
                 patch.object(runner.subprocess, "run"), \
                 patch.object(runner, "run_job", side_effect=subprocess.TimeoutExpired("benchmark", 120)) as run:
                self.assertEqual(runner.main(), 1)
            self.assertEqual(run.call_count, 1)
            self.assertTrue(run.call_args.args[2])
            self.assertEqual((root / "exit-code.txt").read_text().strip(), "1")
            self.assertEqual(json.loads((root / "failures.json").read_text())[0]["phase"], "smoke")


if __name__ == "__main__":
    unittest.main()
