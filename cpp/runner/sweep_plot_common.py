"""Shared metric extraction, labels and DS appearance for both sweep plotters."""
import argparse
import colorsys
import json
import math
import sys
from pathlib import Path

import matplotlib.colors as colors
from matplotlib.markers import MarkerStyle
import matplotlib.pyplot as plt
import matplotlib.ticker as ticker
import numpy as np

# Edit axis labels here; used by both entry points.
AXIS_LABELS = {
    "x": "Число потоков",
    "compare_x": "Число потоков",
    "work_throughput": "Производительность фоновой работы, итераций/с",
    "throughput": "Пропускная способность, операций/с",
    "operations": "Число операций",
    "push": "Число операций добавления",
    "pop": "Число операций извлечения",
    "per_thread": "Число операций на поток",
    "latency": "Задержка, нс",
    "zero_progress_percent": "Доля потоков без завершённых операций, %",
    "jain_fairness": "Индекс справедливости Джейна",
    "zero_progress_workers": "Число потоков без завершённых операций",
    "worker_count": "Число логических потоков",
}
OPERATION_LABELS = {
    "all": "все операции", "insert": "вставка", "remove": "удаление",
    "get": "поиск", "contains": "проверка наличия", "range_query": "диапазонный запрос",
    "push": "добавление", "pop": "извлечение",
}
LATENCY_LABELS = {"mean": "Средняя задержка", "p95": "95-й перцентиль задержки",
                  "p99": "99-й перцентиль задержки"}

LATENCY_OPERATIONS = ["all", "insert", "remove", "get", "contains", "range_query", "push", "pop"]
PROGRESS_FIELDS = ["zero_progress_percent", "jain_fairness", "zero_progress_workers", "worker_count"]
LATENCY_FIELDS = [f"latency_{op}_{stat}_ns" for op in LATENCY_OPERATIONS for stat in ("mean", "p95", "p99")]
FIBER_HISTOGRAMS = {
    "client_ready": ("fiber_scheduler", "Ожидание готового клиента"),
    "background_ready": ("fiber_scheduler", "Ожидание готового фонового потока"),
    "service_ready": ("fiber_scheduler", "Ожидание готового служебного потока"),
    "publication_to_execution": ("fiber_fc", "От публикации до исполнения действия"),
    "completion_to_return": ("fiber_fc", "От завершения действия до возврата клиенту"),
}
FIBER_SCALARS = {
    "mean_batch_size": ("fiber_fc", "Средний размер пакета, операций"),
    "shortened_batches": ("fiber_fc", "Число досрочно завершённых пакетов"),
    "successful_steals": ("fiber_scheduler", "Число успешных краж потоков"),
}
FIBER_FIELDS = [f"{name}_{stat}_ns" for name in FIBER_HISTOGRAMS for stat in ("mean", "p95", "p99")] + list(FIBER_SCALARS)
EXTRA_FIELDS = PROGRESS_FIELDS + LATENCY_FIELDS + FIBER_FIELDS
EXTRA_STATS = (["latency", "latency_mean", "latency_p95", "latency_p99"] + PROGRESS_FIELDS
               + ["fiber_scheduler", "fiber_fc"] + FIBER_FIELDS)
PALETTE = ["#4C8EDA", "#E06C4B", "#3BAA72", "#9B6DD4", "#E0B84B", "#4BC7CE", "#D45E8A", "#7A7A7A"]
MARKERS = ["o", "s", "^", "D", "v", "P", "X", "*"]
DS_STYLES = {}
AUTO_STYLES = {}


def load_styles(path):
    """JSON maps exact benchmark DS identifiers to label/color/marker overrides."""
    styles = {} if path is None else json.loads(Path(path).read_text())
    if not isinstance(styles, dict):
        raise ValueError("DS style file must be a JSON object")
    for name, style in styles.items():
        if not isinstance(style, dict) or set(style) - {"label", "color", "marker"}:
            raise ValueError(f"Invalid style for {name}: use label, color, marker")
        if "label" in style and not isinstance(style["label"], str):
            raise ValueError(f"Invalid label for {name}")
        if "color" in style and not colors.is_color_like(style["color"]):
            raise ValueError(f"Invalid color for {name}")
        if "marker" in style:
            MarkerStyle(style["marker"] or "")
    DS_STYLES.clear()
    DS_STYLES.update(styles)
    AUTO_STYLES.clear()


def discover_style_names(run_dirs):
    """Discover the full DS universe before --ds filtering, without reading JSON."""
    return {child.name for root in run_dirs for child in root.iterdir()
            if child.is_dir() and any(child.glob("result_cops*.json"))}


def _color_candidates():
    yield from PALETTE
    yield from plt.get_cmap("tab20").colors
    # Extend rather than wrap the finite palette. All candidates are checked
    # against reserved colors; explicit duplicate user colors remain permitted.
    index = 0
    while True:
        yield colorsys.hsv_to_rgb((index * 0.618033988749895) % 1, 0.65, 0.78)
        index += 1


def configure_ds_styles(names):
    """Allocate distinct defaults for the complete, sorted comparison universe."""
    AUTO_STYLES.clear()
    reserved = {colors.to_rgba(style["color"]) for style in DS_STYLES.values()
                if "color" in style}
    candidates = _color_candidates()
    for index, name in enumerate(sorted(set(names) | set(DS_STYLES))):
        style = DS_STYLES.get(name, {})
        color = style.get("color")
        if color is None:
            color = next(c for c in candidates if colors.to_rgba(c) not in reserved)
            reserved.add(colors.to_rgba(color))
        AUTO_STYLES[name] = dict(color=color, marker=MARKERS[index % len(MARKERS)])


def ds_style(name):
    if name not in AUTO_STYLES:
        # Convenience for callers plotting one DS directly. CLI entry points
        # register their complete universe before drawing any figures.
        configure_ds_styles(set(AUTO_STYLES) | {name})
    result = dict(label=name, **AUTO_STYLES[name])
    result.update(DS_STYLES.get(name, {}))
    if result["marker"] is None:
        result["marker"] = ""
    return result


def finite_number(value):
    return float(value) if isinstance(value, (int, float)) and math.isfinite(value) else float("nan")


def enrich_metrics(data):
    latency = data.get("latency_ns") or {}
    for op in LATENCY_OPERATIONS:
        summary = latency.get(op) or {}
        for stat in ("mean", "p95", "p99"):
            data[f"latency_{op}_{stat}_ns"] = finite_number(summary.get(stat))
    for name, (section, _) in FIBER_HISTOGRAMS.items():
        summary = (data.get(section) or {}).get(name + "_ns") or {}
        for stat in ("mean", "p95", "p99"):
            data[f"{name}_{stat}_ns"] = finite_number(summary.get(stat))
    for name, (section, _) in FIBER_SCALARS.items():
        data[name] = finite_number((data.get(section) or {}).get(name))

    # Old JSON can be reconstructed only when its full worker count is known.
    # Never infer that count from a GSTATS array with trimmed trailing zeros.
    count = data.get("worker_count")
    counters = data.get("sum_num_operations_by_thread")
    if isinstance(count, int) and count >= 0 and isinstance(counters, list):
        if len(counters) > count or any(not isinstance(n, int) or n < 0 for n in counters):
            raise ValueError("Invalid per-worker operation counters")
        counters = counters + [0] * (count - len(counters))
        data["sum_num_operations_by_thread"] = counters
        zero = counters.count(0)
        squares = sum(n * n for n in counters)
        data.setdefault("zero_progress_workers", zero)
        data.setdefault("zero_progress_percent", 100 * zero / count if count else None)
        data.setdefault("jain_fairness", sum(counters) ** 2 / (count * squares) if squares else None)
    for field in PROGRESS_FIELDS:
        data[field] = finite_number(data.get(field))


# Optional reference shared by comparison and sweep-v3 plotting functions.
CORE_COUNT = None


def positive_core_count(value):
    try:
        count = int(value)
    except ValueError:
        raise argparse.ArgumentTypeError("--cores must be a positive integer")
    if count <= 0:
        raise argparse.ArgumentTypeError("--cores must be a positive integer")
    return count


def add_core_argument(parser):
    parser.add_argument("--cores", type=positive_core_count, default=None,
                        help="Mark x=CORES with a gray dashed vertical line")


def set_core_count(count):
    global CORE_COUNT
    CORE_COUNT = count


def draw_core_marker(ax):
    if CORE_COUNT is not None:
        ax.axvline(CORE_COUNT, color="#888888", linestyle="--", linewidth=1.3,
                   zorder=1, label="_nolegend_")
        ax.annotate(f"Число ядер: {CORE_COUNT}", xy=(CORE_COUNT, 1),
                    xycoords=ax.get_xaxis_transform(), xytext=(4, -5),
                    textcoords="offset points", ha="left", va="top",
                    fontsize=8, color="#777777")


def add_arguments(parser):
    parser.add_argument("--ds-styles", type=Path, help="JSON file mapping DS IDs to label/color/marker")
    parser.add_argument("--latency-operations", nargs="+", choices=LATENCY_OPERATIONS, default=["all"],
                        help="Operation types for latency plots (default: all = combined operations)")


def selected_metric_fields(stats, operations):
    fields = [(field, AXIS_LABELS[field]) for field in PROGRESS_FIELDS if field in stats]
    for stat in ("mean", "p95", "p99"):
        if "latency" in stats or f"latency_{stat}" in stats:
            fields.extend((f"latency_{op}_{stat}_ns", f"{LATENCY_LABELS[stat]} ({OPERATION_LABELS[op]}), нс")
                          for op in operations)
    for name, (section, label) in FIBER_HISTOGRAMS.items():
        for stat in ("mean", "p95", "p99"):
            field = f"{name}_{stat}_ns"
            if field in stats or section in stats:
                fields.append((field, f"{label} ({stat}), нс"))
    for name, (section, label) in FIBER_SCALARS.items():
        if name in stats or section in stats:
            fields.append((name, label))
    return fields


def plot_extra_metrics(targets, output_dir, stats, operations, agg=None, multi=False):
    fields = selected_metric_fields(stats, operations)
    ticks = sorted({r["coroutines"] for records in targets.values() for r in records})
    for field, ylabel in fields:
        if not any(math.isfinite(r.get(field, float("nan"))) for records in targets.values() for r in records):
            print(f"Warning: no finite values for {field}; plot skipped.", file=sys.stderr)
            continue
        fig, ax = plt.subplots(figsize=(9, 5))
        for ds, records in targets.items():
            x = [r["coroutines"] for r in records]
            y = np.array([r.get(field, float("nan")) for r in records])
            if not np.isfinite(y).any():
                continue
            style = ds_style(ds)
            ax.plot(x, y, linewidth=2, markersize=6, **style)
            if multi:
                lo = np.array([r.get(field + "_lo", 0) for r in records])
                hi = np.array([r.get(field + "_hi", 0) for r in records])
                lower, upper = y - lo, y + hi
                lower = np.maximum(lower, 0)
                if field in ("zero_progress_percent", "jain_fairness"):
                    upper = np.minimum(upper, 100 if field == "zero_progress_percent" else 1)
                ax.fill_between(x, lower, upper, color=style["color"], alpha=0.15)
        ax.set_xscale("log", base=2)
        ax.set_xticks(ticks)
        ax.xaxis.set_major_formatter(ticker.ScalarFormatter())
        draw_core_marker(ax)
        ax.set_xlabel(AXIS_LABELS["x"])
        ax.set_ylabel(ylabel)
        if field in ("zero_progress_percent", "jain_fairness"):
            ax.set_ylim(0, 100 if field == "zero_progress_percent" else 1)
        else:
            ax.set_ylim(bottom=0)
        ax.legend(title="Структура данных", framealpha=0.4)
        fig.tight_layout()
        out = output_dir / f"{field}_vs_coroutines.png"
        fig.savefig(out)
        plt.close(fig)
        print("  saved:", out)
