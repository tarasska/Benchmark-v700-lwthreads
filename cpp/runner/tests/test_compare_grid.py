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


class CompareGridTests(unittest.TestCase):
    def make_config(self, root, row_lengths):
        rows = []
        panel_index = 0
        for length in row_lengths:
            row = []
            for _ in range(length):
                directory = root / f"panel{panel_index}" / "stack"
                directory.mkdir(parents=True)
                result = {
                    "sum_num_operations_total": 100 * (panel_index + 1),
                    "max_time_thread_terminate_total": 1000000,
                    "worker_count": 2,
                    "sum_num_operations_by_thread": [50, 50],
                }
                (directory / "result_cops2.json").write_text(json.dumps(result))
                row.append({"cores": 2 ** (panel_index + 1),
                            "paths": [f"panel{panel_index}"]})
                panel_index += 1
            rows.append(row)
        config = root / "grid.json"
        config.write_text(json.dumps({"thread_types": ["Boost"], "rows": rows}))
        return config

    def test_mixed_rows_keep_equal_tile_sizes_and_shared_limits(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            load_styles(None)
            config = self.make_config(root, (3, 2))
            rows = strip.load_panels(config, set(), "mean")
            self.assertEqual([len(row) for row in rows], [3, 2])
            fig = strip.draw_strip(rows, "throughput_ops_per_sec", "Пропускная способность")
            try:
                self.assertEqual(len(fig.axes), 5)
                self.assertEqual(tuple(fig.get_size_inches()), (21, 11))
                for ax in fig.axes[1:]:
                    self.assertEqual(ax.get_xlim(), fig.axes[0].get_xlim())
                    self.assertEqual(ax.get_ylim(), fig.axes[0].get_ylim())
                    np.testing.assert_array_equal(ax.get_xticks(), fig.axes[0].get_xticks())
                    np.testing.assert_array_equal(ax.get_yticks(), fig.axes[0].get_yticks())
                self.assertAlmostEqual(fig.axes[0].get_position().width,
                                       fig.axes[3].get_position().width)
                self.assertAlmostEqual(fig.axes[0].get_position().x0,
                                       fig.axes[3].get_position().x0)
            finally:
                strip.plt.close(fig)
            output = root / "output"
            result = subprocess.run(
                [sys.executable, str(Path(strip.__file__)), "--panels-config", str(config),
                 "--output-dir", str(output), "--plot", "throughput"],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            with Image.open(output / "compare_strip_throughput_ops_per_sec.png") as image:
                self.assertEqual(image.size, (6300, 3300))
                self.assertAlmostEqual(image.info["dpi"][0], 300, places=2)

    def test_two_column_grid(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            load_styles(None)
            rows = strip.load_panels(self.make_config(root, (2, 2)), set(), "mean")
            fig = strip.draw_strip(rows, "throughput_ops_per_sec", "Пропускная способность")
            try:
                self.assertEqual(len(fig.axes), 4)
                self.assertEqual(tuple(fig.get_size_inches()), (14, 11))
            finally:
                strip.plt.close(fig)

    def test_thread_types_can_differ_per_panel(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = self.make_config(root, (2, 2))
            data = json.loads(config.read_text())
            data.pop("thread_types")
            for index, panel in enumerate(panel for row in data["rows"] for panel in row):
                panel["thread_types"] = [f"Setup {index}"]
            second = data["rows"][0][1]
            second["thread_types"].append("Another setup")
            second["paths"].append(second["paths"][0])
            config.write_text(json.dumps(data))

            load_styles(None)
            rows = strip.load_panels(config, set(), "mean")
            self.assertEqual([label for label, _ in rows[0][0][1]], ["Setup 0"])
            self.assertEqual([label for label, _ in rows[0][1][1]],
                             ["Setup 1", "Another setup"])
            fig = strip.draw_strip(rows, "throughput_ops_per_sec", "Пропускная способность")
            try:
                self.assertEqual([text.get_text() for text in fig.axes[1].get_legend().get_texts()],
                                 ["Setup 1", "Another setup"])
                self.assertEqual(len(fig.axes), 4)
            finally:
                strip.plt.close(fig)

            data["thread_types"] = ["Default setup"]
            del data["rows"][1][0]["thread_types"]
            config.write_text(json.dumps(data))
            rows = strip.load_panels(config, set(), "mean")
            self.assertEqual([label for label, _ in rows[1][0][1]], ["Default setup"])

    def test_missing_or_mismatched_panel_thread_types(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = self.make_config(root, (2,))
            data = json.loads(config.read_text())
            data.pop("thread_types")
            config.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "Row 1, panel 1: thread_types"):
                strip.load_panels(config, set(), "mean")
            data["rows"][0][0]["thread_types"] = ["One", "Two"]
            config.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "paths must match"):
                strip.load_panels(config, set(), "mean")

    def test_rejects_invalid_rows(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = self.make_config(root, (2,))
            data = json.loads(config.read_text())
            data["rows"].append([data["rows"][0][0]])
            config.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "Row 2 must contain two or three"):
                strip.load_panels(config, set(), "mean")
            data["rows"].pop()
            data["panels"] = data["rows"][0]
            config.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "either rows or panels"):
                strip.load_panels(config, set(), "mean")


if __name__ == "__main__":
    unittest.main()
