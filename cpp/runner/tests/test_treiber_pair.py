import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_treiber_pair as pair


class TreiberPairTests(unittest.TestCase):
    def test_calibration_and_balanced_order(self):
        rates = {"argobots": 6866500.338983051, "boost": 14567891.0}
        trials = pair.pairs(rates)
        self.assertEqual(len(trials), 40)
        for rt, rate in rates.items():
            subset = [t for t in trials if t["runtime"] == rt]
            orders = []
            for i in range(0, 20, 2):
                block = subset[i:i+2]
                orders.append("".join(t["variant"] for t in block))
                a, b = sorted(block, key=lambda t: t["variant"])
                self.assertEqual(a["repeat"], b["repeat"])
                self.assertEqual(a["initial"] + a["added"], 576)
                self.assertEqual(b["initial"] + b["added"], 576)
                self.assertEqual(a["period"] * a["added"], b["period"] * b["added"])
                self.assertAlmostEqual(7 * a["added"] * 100 * a["period"] / rate, 3.55, delta=.03)
            self.assertEqual(orders.count("AB"), 5)
            self.assertEqual(orders.count("BA"), 5)

    def test_previous_queue_calibration(self):
        r = 6866500.338983051
        self.assertEqual(pair.periods(r), {"A": 68, "B": 136})
        self.assertEqual(pair.forecast_ms(r, 512, 68), 3200)
        self.assertEqual(pair.forecast_ms(r, 256, 136), 2500)

    def test_placement_requires_three_complete_windows_with_progress(self):
        windows = [dict(phase="after", zero_progress=0, clients_by_cpu=[71, 73] + [72]*6,
                        start_ms=2000+i*100) for i in range(8)]
        windows[0]["phase"] = "transition"
        windows[3]["clients_by_cpu"] = [70, 74] + [72]*6
        windows[4].update(zero_progress=1, clients_by_cpu=[71] + [72]*7)
        d = dict(windows=windows, config=dict(before_ms=2000, window_ms=100))
        self.assertEqual(pair.placement_ms(d), 800)
        windows.pop()
        self.assertIsNone(pair.placement_ms(d))

    def test_criteria_are_inclusive_and_missing_times_stay_missing(self):
        rows = [dict(runtime="boost", variant=v, recovery_ms=t, placement_ms=u)
                for v, t, u in [("A", 3400, 3800), ("B", 3000, 4000)]]
        result = pair.comparison(rows, "boost")
        self.assertTrue(result["passed"])
        self.assertEqual(result["on_time_b"], 1)
        rows[1]["placement_ms"] = 4100
        self.assertFalse(pair.comparison(rows, "boost")["passed"])
        rows[1]["placement_ms"] = None
        self.assertIsNone(pair.comparison(rows, "boost")["passed"])


if __name__ == "__main__":
    unittest.main()
