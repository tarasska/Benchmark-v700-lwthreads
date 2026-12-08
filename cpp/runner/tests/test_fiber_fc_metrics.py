import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import sweep_plot_common as common
import plot_compare
import plot_sweep_v3


class FiberMetricsTests(unittest.TestCase):
    def test_metrics_survive_loading_aggregation_and_plotting(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for repeat, batch in (("v1", 4), ("v2", 8)):
                folder = root / "results" / repeat / "stack_fiber_fc"
                folder.mkdir(parents=True)
                for clients in (4, 16):
                    (folder / f"result_cops{clients}.json").write_text(json.dumps({
                        "fiber_scheduler": {"background_ready_ns": {"mean": 50, "p95": 80, "p99": None},
                                            "successful_steals": 17},
                        "fiber_fc": {"publication_to_execution_ns": {"mean": 200, "p95": 250, "p99": 300},
                                     "mean_batch_size": batch, "shortened_batches": 12}}))
            records = plot_compare.load_setup(root / "results", set(), "mean")["stack_fiber_fc"]
            self.assertEqual(records[0]["mean_batch_size"], 6)
            self.assertTrue(math.isnan(records[0]["background_ready_p99_ns"]))
            self.assertTrue(math.isnan(records[0]["completion_to_return_mean_ns"]))
            self.assertEqual(records[0]["successful_steals"], 17)
            metrics = ["publication_to_execution_p99_ns", "mean_batch_size"]
            commands = [
                [sys.executable, plot_compare.__file__, "--run", f"Test {root / 'results'}",
                 "--plot", *metrics, "--output-dir", str(root / "compare")],
                [sys.executable, plot_sweep_v3.__file__, "--results-dir", str(root / "results"),
                 "--repeats", "auto", "--stat", *metrics, "--output-dir", str(root / "sweep")],
            ]
            for command in commands:
                completed = subprocess.run(command, capture_output=True, text=True, timeout=60)
                self.assertEqual(completed.returncode, 0, completed.stderr)
            for field in metrics:
                self.assertTrue((root / "compare" / f"compare_{field}.png").is_file())
                self.assertTrue((root / "sweep" / f"{field}_vs_coroutines.png").is_file())

    def test_old_results_have_gaps_and_groups_do_not_duplicate_fields(self):
        data = {}
        common.enrich_metrics(data)
        self.assertTrue(all(math.isnan(data[field]) for field in common.FIBER_FIELDS))
        fields = common.selected_metric_fields({"fiber_scheduler", "fiber_fc", "background_ready_p99_ns"}, ["all"])
        self.assertEqual(len(fields), len(common.FIBER_FIELDS))
        self.assertEqual({field for field, _ in fields}, set(common.FIBER_FIELDS))


if __name__ == "__main__":
    unittest.main()
