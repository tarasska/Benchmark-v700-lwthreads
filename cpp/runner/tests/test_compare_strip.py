import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import plot_compare_strip as strip
from sweep_plot_common import load_styles


class StripTests(unittest.TestCase):
    def fixture(self, root):
        panels = []
        for i, cores in enumerate((4, 8, 16)):
            paths = []
            for backend in ("boost", "argobots"):
                paths.append(f"panel{i}/{backend}")
                for repeat in (1, 2):
                    folder = root / paths[-1] / f"v{repeat}" / "stack"
                    folder.mkdir(parents=True)
                    for cops in (2 ** (i + 1), 32):
                        data = {"sum_num_operations_total": (i + 1) * repeat * 100,
                                "max_time_thread_terminate_total": 1000000,
                                "latency_ns": {"all": {"mean": 100 * repeat, "p95": 200, "p99": None}},
                                "worker_count": cops, "sum_num_operations_by_thread": [100]}
                        (folder / f"result_cops{cops}.json").write_text(json.dumps(data))
            panels.append(dict(cores=cores, paths=paths))
        path = root / "panels.json"
        path.write_text(json.dumps(dict(thread_types=["Boost", "Argobots"], panels=panels)))
        return path

    def test_axes_markers_and_export(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = self.fixture(root)
            load_styles(None)
            panels = strip.load_panels(config, set(), "mean")
            fig = strip.draw_strip(panels, "throughput_ops_per_sec", "Пропускная способность")
            axes = fig.axes
            self.assertEqual(len(axes), 3)
            for ax, cores in zip(axes, (4, 8, 16)):
                self.assertEqual(ax.get_xlim(), axes[0].get_xlim())
                self.assertEqual(ax.get_ylim(), axes[0].get_ylim())
                np.testing.assert_array_equal(ax.get_xticks(), axes[0].get_xticks())
                np.testing.assert_array_equal(ax.get_yticks(), axes[0].get_yticks())
                self.assertEqual(ax.get_xlabel(), "Число потоков")
                self.assertEqual(ax.get_title(), "")
                self.assertEqual(list(ax.lines[-1].get_xdata()), [cores, cores])
                self.assertEqual(ax.lines[0].get_color(), axes[0].lines[0].get_color())
                self.assertEqual(ax.lines[1].get_linestyle(), "--")
            # Third panel mean=450, sample stddev~=212: band must fit too.
            self.assertGreater(axes[0].get_ylim()[1], 660)
            strip.plt.close(fig)
            self.assertIsNone(strip.draw_strip(panels, "latency_all_p99_ns", "p99"))
            result = subprocess.run([sys.executable, str(Path(strip.__file__)),
                "--panels-config", str(config), "--output-dir", str(root / "out"),
                "--plot", "throughput", "latency_mean", "jain_fairness"],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            for field in ("throughput_ops_per_sec", "latency_all_mean_ns", "jain_fairness"):
                with Image.open(root / "out" / f"compare_strip_{field}.png") as image:
                    self.assertEqual(image.size, (6300, 1650))
                    self.assertAlmostEqual(image.info["dpi"][0], 300, places=2)
            # Existing single-figure entry point continues to work after refactoring.
            result = subprocess.run([sys.executable, str(Path(strip.__file__).with_name("plot_compare.py")),
                "--run", f"Boost {root / 'panel0/boost'}", "--plot", "throughput",
                "--output-dir", str(root / "single")], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_panel_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = self.fixture(root)
            config = json.loads(path.read_text())
            config["panels"][0]["paths"] = ["panel0/boost"]
            path.write_text(json.dumps(config))
            with self.assertRaisesRegex(ValueError, "paths must match"):
                strip.load_panels(path, set(), "mean")
            config["panels"][0]["cores"] = 0
            path.write_text(json.dumps(config))
            with self.assertRaisesRegex(ValueError, "positive integer"):
                strip.load_panels(path, set(), "mean")


if __name__ == "__main__":
    unittest.main()
