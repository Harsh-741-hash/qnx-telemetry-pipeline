#!/usr/bin/env python3
"""Plot the 4 PNG charts from QNX 8.0 telemetry CSV logs."""

import argparse
import csv
import math
import pathlib
import sys


def pct(sorted_vals: list[float], p: float) -> float:
    pos = p * (len(sorted_vals) - 1)
    lo, hi = math.floor(pos), math.ceil(pos)
    return sorted_vals[lo] + (pos - lo) * (sorted_vals[hi] - sorted_vals[lo])


def read_rows(path: pathlib.Path) -> list[dict[str, str]]:
    if not path.is_file():
        return []
    with path.open("r", encoding="utf-8", newline="") as f:
        return [{k.strip(): (v or "").strip() for k, v in r.items() if k} for r in csv.DictReader(f)]


def load_us(path: pathlib.Path, col: str, absolute: bool = False, skip_tick0: bool = False) -> list[float]:
    rows = read_rows(path)
    vals = []
    for i, r in enumerate(rows):
        if skip_tick0 and len(rows) > 1:
            tick = int(r["tick"]) if r.get("tick", "").isdigit() else i
            if tick == 0:
                continue
        v = float(r[col]) / 1000.0
        vals.append(abs(v) if absolute else v)
    return vals


def plot_cdf(plt, series: list[tuple[str, list[float], str]], title: str, xlabel: str, out: pathlib.Path) -> None:
    fig, ax = plt.subplots(figsize=(8.0, 4.8), dpi=150)
    for label, vals, color in series:
        xs = sorted(vals)
        ys = [(i + 1) / len(xs) for i in range(len(xs))]
        ax.plot(xs, ys, color=color, linewidth=1.8,
                label=f"{label} (p50={pct(xs, 0.50):.1f} us, p99={pct(xs, 0.99):.1f} us)")
    ax.set_title(title)
    ax.set_xlabel(xlabel)
    ax.set_ylabel("CDF")
    ax.set_ylim(0.0, 1.02)
    ax.grid(True, linestyle="--", alpha=0.4)
    if series:
        ax.legend(loc="lower right", fontsize=8.5)
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def plot_prio_bar(plt, csv_path: pathlib.Path, out: pathlib.Path) -> None:
    grouped: dict[str, list[float]] = {}
    for r in read_rows(csv_path):
        grouped.setdefault(r["mode"], []).append(float(r["wait_ns"]) / 1000.0)

    modes = [m for m in ["semaphore", "mutex_none", "mutex_inherit"] if m in grouped]
    p50 = [pct(sorted(grouped[m]), 0.50) for m in modes]
    p99 = [pct(sorted(grouped[m]), 0.99) for m in modes]
    mx = [max(grouped[m]) for m in modes]

    fig, ax = plt.subplots(figsize=(7.6, 4.6), dpi=150)
    xs = list(range(len(modes)))
    w = 0.25
    bars = [
        ax.bar([x - w for x in xs], p50, w, label="p50", color="#1f77b4"),
        ax.bar(xs, p99, w, label="p99", color="#ff7f0e"),
        ax.bar([x + w for x in xs], mx, w, label="max", color="#d62728"),
    ]
    for grp in bars:
        for b in grp:
            h = b.get_height()
            ax.annotate(f"{h:.0f}", (b.get_x() + b.get_width() / 2, h),
                        xytext=(0, 3), textcoords="offset points", ha="center", fontsize=8)
    ax.set_title("Priority Inversion Wait Latency (Single CPU)")
    ax.set_ylabel("High-Priority Wait (us)")
    ax.set_xticks(xs)
    ax.set_xticklabels(modes)
    ax.grid(True, axis="y", linestyle="--", alpha=0.4)
    ax.legend()
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def plot_temp(plt, rdir: pathlib.Path, out: pathlib.Path) -> None:
    fig, ax = plt.subplots(figsize=(8.0, 4.8), dpi=150)
    runs = [
        ("E4 Thermal Soak (95% load)", "e4_thermal_soak.csv", "#d62728"),
        ("E2 Loaded (85% load)", "e2_loaded_sensor.csv", "#ff7f0e"),
        ("E1 Baseline (Idle)", "e1_baseline_sensor.csv", "#1f77b4"),
    ]
    for label, fname, color in runs:
        rows = read_rows(rdir / fname)
        if not rows:
            continue
        t0 = float(rows[0]["t_wake_ns"])
        ts = [(float(r["t_wake_ns"]) - t0) / 1e9 for r in rows if r.get("thermal_valid") == "1"]
        temps = [float(r["soc_temp_c"]) for r in rows if r.get("thermal_valid") == "1"]
        if ts:
            ax.plot(ts, temps, marker="o", markersize=2.2, linewidth=1.4, color=color,
                    label=f"{label} ({min(temps):.2f}-{max(temps):.2f} C)")
    ax.set_title("Raspberry Pi 5 SoC Temperature Over Time")
    ax.set_xlabel("Elapsed Time (s)")
    ax.set_ylabel("Temperature (C)")
    ax.grid(True, linestyle="--", alpha=0.4)
    ax.legend(loc="best", fontsize=8.5)
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--results-dir", type=pathlib.Path, default=pathlib.Path("experiments/results"))
    ap.add_argument("--timer-test", type=pathlib.Path, default=None)
    ap.add_argument("--ipc-bench", type=pathlib.Path, default=None)
    ap.add_argument("--out-dir", type=pathlib.Path, default=pathlib.Path("analysis/figures"))
    args = ap.parse_args()

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError as exc:
        print(f"matplotlib required: {exc}", file=sys.stderr)
        return 1

    args.out_dir.mkdir(parents=True, exist_ok=True)
    rdir = args.results_dir
    timer_csv = args.timer_test or (rdir / "timer_test.csv")
    ipc_csv = args.ipc_bench or (rdir / "ipc_bench.csv")

    jitter_series = [
        (lbl, load_us(path, "jitter_ns", absolute=True, skip_tick0=True), col)
        for lbl, path, col in [
            ("E1 Idle", rdir / "e1_baseline_sensor.csv", "#1f77b4"),
            ("E2 Load (prio 15)", rdir / "e2_loaded_sensor.csv", "#ff7f0e"),
            ("E2 Load (prio 40)", rdir / "e2_prio40_sensor.csv", "#d62728"),
            ("timer_test", timer_csv, "#2ca02c"),
        ]
    ]
    jitter_series = [s for s in jitter_series if s[1]]
    plot_cdf(plt, jitter_series, "100 Hz Wakeup Jitter |period - 10ms| CDF",
             "Absolute Jitter (us)", args.out_dir / "01_wakeup_jitter_cdf.png")

    rtt_series = [
        (lbl, load_us(path, col), color)
        for lbl, path, col, color in [
            ("E1 Idle", rdir / "e1_baseline_sensor.csv", "msgsend_rtt_ns", "#1f77b4"),
            ("E2 Load (prio 15)", rdir / "e2_loaded_sensor.csv", "msgsend_rtt_ns", "#ff7f0e"),
            ("E2 Load (prio 40)", rdir / "e2_prio40_sensor.csv", "msgsend_rtt_ns", "#d62728"),
            ("ipc_bench", ipc_csv, "rtt_ns", "#9467bd"),
        ]
    ]
    rtt_series = [s for s in rtt_series if s[1]]
    plot_cdf(plt, rtt_series, "QNX MsgSend Round-Trip Latency CDF",
             "MsgSend RTT (us)", args.out_dir / "02_msgsend_rtt_cdf.png")

    plot_prio_bar(plt, rdir / "e4_prio_inversion.csv", args.out_dir / "03_prio_inversion_bar.png")
    plot_temp(plt, rdir, args.out_dir / "04_soc_temperature_over_time.png")
    print(f"Saved 4 plots to {args.out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
