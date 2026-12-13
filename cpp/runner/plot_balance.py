#!/usr/bin/env python3
"""Plot matched burst and distributed arrivals from run_balance_experiment.py."""
import argparse
import csv
from collections import defaultdict
from pathlib import Path
from statistics import median

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from sweep_plot_common import AXIS_LABELS, configure_ds_styles, ds_style


def plot(root, output):
    series = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))
    labels = {"native": "Boost WS", "basic": "Argobots Basic", "single": "Общий пул",
              "shared": "Общая очередь", "control": "Контроль"}
    times = set()
    with (root / "timeline.csv").open(newline="") as f:
        for row in csv.DictReader(f):
            key = row["runtime"], row["workload"]
            name = row["scheduler"]
            if name == "balance":
                name = f"balance_{int(row['period']):010d}"
                labels[name] = f"P = {row['period']}"
            t = int(row["start_ms"])
            times.add(t)
            series[key][name][row["placement"], t].append(row)
    if len(times) < 2:
        raise ValueError("expected a timeline with multiple windows")
    times = sorted(times)
    width = times[1] - times[0]
    output.mkdir(exist_ok=True, parents=True)
    for (runtime, workload), schedulers in series.items():
        configure_ds_styles(schedulers)
        fig, axes = plt.subplots(2, 2, figsize=(11, 7), sharex=True, sharey="row")
        names = sorted(schedulers, key=lambda s: (s.startswith("balance"), s))
        step = max(1, len(times) // 9)
        x = [(t + width / 2) / 1000 for t in times]
        for col, (placement, label) in enumerate((("burst", "Один источник"), ("spread", "Несколько источников"))):
            axes[1, col].set_xlabel(f"Время, с · {label}")
            for j, name in enumerate(names):
                values = schedulers[name]
                style = ds_style(name)
                for i, metric in enumerate(("jain", "throughput_ops_s")):
                    y = []
                    for t in times:
                        samples = [float(r[metric]) for r in values[placement, t] if r[metric]]
                        y.append(median(samples) if samples else float("nan"))
                    axes[i, col].plot(x, y, label=labels[name],
                                      color=style["color"], marker=style["marker"], markersize=4,
                                      linewidth=1.4, markevery=(j % step, step))
        arrival = min(t for values in schedulers.values() for (_, t), rows in values.items()
                      if any(row["phase"] == "transition" for row in rows))
        for ax in axes.flat:
            ax.axvline(arrival / 1000, color="0.4", linestyle="--", linewidth=1)
            ax.grid(color="0.9")
            ax.set_axisbelow(True)
        axes[0, 0].set_ylim(0, 1.035)
        axes[1, 0].set_ylim(bottom=0)
        axes[0, 0].set_ylabel(AXIS_LABELS["jain_fairness"])
        axes[1, 0].set_ylabel(AXIS_LABELS["throughput"])
        handles, names = axes[0, 0].get_legend_handles_labels()
        fig.legend(handles, names, loc="lower center", ncol=min(6, len(names)), frameon=False)
        fig.tight_layout(rect=(0, 0.06 * ((len(names) + 5) // 6), 1, 1))
        fig.savefig(output / f"{runtime}_{workload}.png", dpi=300, bbox_inches="tight")
        plt.close(fig)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--results-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    plot(args.results_dir, args.output_dir or args.results_dir / "plots")
