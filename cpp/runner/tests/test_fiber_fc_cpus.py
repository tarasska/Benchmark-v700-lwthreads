import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_fiber_fc_experiment as runner


class CpuSelectionTests(unittest.TestCase):
    def test_ranges_and_order(self):
        self.assertEqual(runner.parse_cpus("16-31", 16), list(range(16, 32)))
        self.assertEqual(runner.parse_cpus("31, 16-18", 4), [31, 16, 17, 18])
        self.assertEqual(runner.parse_cpus(None, 4), [0, 1, 2, 3])

    def test_invalid_inputs(self):
        for cpus in ("", "16-19", "16,16", "31-16", "16,", ",16", "-1", "+1", "a",
                     "16--17", "16-2147483647", "9999999999999"):
            with self.subTest(cpus=cpus), self.assertRaises(ValueError):
                runner.parse_cpus(cpus, 2)

    def test_cpu_ids_reach_every_process_and_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            result_root = Path(tmp) / "results"
            argv = ["runner", "--cpus", "31,16-18", "--carriers", "4",
                    "--variants", "native", "control", "age", "adaptive",
                    "--ds", "stack_fiber_fc", "--clients", "8", "--repeats", "1",
                    "--results-dir", str(result_root), "--build-root", str(Path(tmp) / "build")]
            invocations = []

            def run(command, **kwargs):
                if "-result-file" in command:
                    invocations.append(command)
                    result = Path(command[command.index("-result-file") + 1])
                    result.write_text('{"sum_num_operations_total": 123}')

            with patch.object(sys, "argv", argv), patch.object(runner.subprocess, "run", side_effect=run), \
                 patch.object(runner.os, "sched_getaffinity", return_value=set(range(16, 32)), create=True):
                self.assertFalse(runner.main())
            self.assertEqual(len(invocations), 4)
            for command in invocations:
                self.assertEqual(command[command.index("-fiber-cpus") + 1], "31,16,17,18")
            self.assertEqual(json.loads((result_root / "experiment.json").read_text())["cpus"], [31, 16, 17, 18])

    def test_unavailable_cpu_fails_before_building(self):
        with patch.object(sys, "argv", ["runner", "--cpus", "16-19"]), \
             patch.object(runner.os, "sched_getaffinity", return_value={0, 1, 2, 3}, create=True), \
             patch.object(runner.subprocess, "run") as run, self.assertRaises(SystemExit) as error:
            runner.main()
        self.assertEqual(error.exception.code, 2)
        run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
