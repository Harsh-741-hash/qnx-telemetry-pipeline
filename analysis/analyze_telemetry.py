#!/usr/bin/env python3
"""Summarize QNX 8.0 telemetry CSV logs from experiments/results/."""

import argparse
import csv
import math
import pathlib
import statistics


def pct(sorted_vals: list[float], p: float) -> float:
    pos = p * (len(sorted_vals) - 1)
    lo, hi = math.floor(pos), math.ceil(pos)
    return sorted_vals[lo] + (pos - lo) * (sorted_vals[hi] - sorted_vals[lo])


def stats(vals: list[float]) -> dict[str, float | int] | None:
    if not vals:
        return None
    s = sorted(vals)
    return {
        "n": len(s),
        "min": s[0],
        "mean": statistics.fmean(s),
        "p50": pct(s, 0.50),
        "p95": pct(s, 0.95),
        "p99": pct(s, 0.99),
        "max": s[-1],
    }


def read_rows(path: pathlib.Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8", newline="") as f:
        return [{k.strip(): (v or "").strip() for k, v in r.items() if k} for r in csv.DictReader(f)]


def load_jitter_us(rows: list[dict[str, str]]) -> tuple[list[float], list[float]]:
    signed, abs_vals = [], []
    for i, r in enumerate(rows):
        tick = int(r["tick"]) if r.get("tick", "").isdigit() else i
        if len(rows) > 1 and tick == 0:
            continue
        j = float(r["jitter_ns"]) / 1000.0
        signed.append(j)
        abs_vals.append(abs(j))
    return signed, abs_vals


def fmt_row(label: str, st: dict[str, float | int] | None, unit: str = "us") -> str:
    if not st:
        return f"  {label:<26} (no data)"
    return (
        f"  {label:<26} n={st['n']:<6d} "
        f"min={st['min']:>8.2f} mean={st['mean']:>8.2f} "
        f"p50={st['p50']:>8.2f} p95={st['p95']:>8.2f} "
        f"p99={st['p99']:>8.2f} max={st['max']:>8.2f} {unit}"
    )


def main() -> int:
    ap = argparse.ArgumentParser(description="Analyze QNX telemetry CSV logs.")
    ap.add_argument("--results-dir", type=pathlib.Path, default=pathlib.Path("experiments/results"))
    ap.add_argument("--timer-test", type=pathlib.Path, default=None)
    ap.add_argument("--ipc-bench", type=pathlib.Path, default=None)
    args = ap.parse_args()

    rdir = args.results_dir
    timer_csv = args.timer_test or (rdir / "timer_test.csv")
    ipc_csv = args.ipc_bench or (rdir / "ipc_bench.csv")

    sensor_runs = [
        ("e1_baseline", "e1_baseline_sensor.csv"),
        ("e2_loaded (prio 15)", "e2_loaded_sensor.csv"),
        ("e2_prio40 (prio 40)", "e2_prio40_sensor.csv"),
        ("e2_loaded_before", "e2_loaded_before.csv"),
        ("e4_thermal_soak", "e4_thermal_soak.csv"),
        ("e4_soak_before", "e4_thermal_soak_before.csv"),
    ]

    parsed = {}
    for label, fname in sensor_runs:
        p = rdir / fname
        if p.is_file():
            rows = read_rows(p)
            sj, aj = load_jitter_us(rows)
            rtt = [float(r["msgsend_rtt_ns"]) / 1000.0 for r in rows]
            temps = [float(r["soc_temp_c"]) for r in rows if r.get("thermal_valid") == "1"]
            parsed[label] = (rows, sj, aj, rtt, temps)

    print("100 Hz Wakeup Jitter (us, tick >= 1):")
    if timer_csv.is_file():
        sj, aj = load_jitter_us(read_rows(timer_csv))
        print(fmt_row("timer_test (signed)", stats(sj)))
        print(fmt_row("timer_test (|abs|)", stats(aj)))
    for label, (_, sj, aj, _, _) in parsed.items():
        print(fmt_row(f"{label} (signed)", stats(sj)))
        print(fmt_row(f"{label} (|abs|)", stats(aj)))

    print("\nMsgSend Round-Trip Latency (us):")
    if ipc_csv.is_file():
        rtts = [float(r["rtt_ns"]) / 1000.0 for r in read_rows(ipc_csv)]
        print(fmt_row("ipc_bench", stats(rtts)))
    for label, (_, _, _, rtt, _) in parsed.items():
        print(fmt_row(label, stats(rtt)))

    print("\nE3 Fault Injection (server_status counts):")
    e3 = [
        ("f1 bad CRC", "e3_fault1_crc.csv"),
        ("f2 seq gap", "e3_fault2_gap.csv"),
        ("f3 seq repeat", "e3_fault3_repeat.csv"),
        ("f4 range/NaN", "e3_fault4_range.csv"),
    ]
    for label, fname in e3:
        p = rdir / fname
        if not p.is_file():
            continue
        counts: dict[str, int] = {}
        rows = read_rows(p)
        for r in rows:
            s = r.get("server_status", "")
            counts[s] = counts.get(s, 0) + 1
        print(f"  {label:<15} n={len(rows)} OK(0)={counts.get('0', 0)} "
              f"GAP(1)={counts.get('1', 0)} CRC(-2)={counts.get('-2', 0)} "
              f"RNG(-3)={counts.get('-3', 0)} REP(-4)={counts.get('-4', 0)}")

    prio_csv = rdir / "e4_prio_inversion.csv"
    if prio_csv.is_file():
        print("\nE4 Priority Inversion Wait Latency (us):")
        grouped: dict[str, list[float]] = {}
        for r in read_rows(prio_csv):
            grouped.setdefault(r["mode"], []).append(float(r["wait_ns"]) / 1000.0)
        for mode in ["semaphore", "mutex_none", "mutex_inherit"]:
            if mode in grouped:
                print(fmt_row(mode, stats(grouped[mode])))

    print("\nSoC Temperature (/dev/thermal):")
    for label, (rows, _, _, _, temps) in parsed.items():
        if temps:
            print(f"  {label:<24} valid={len(temps)}/{len(rows)} "
                  f"min={min(temps):.2f}C max={max(temps):.2f}C "
                  f"start={temps[0]:.2f}C end={temps[-1]:.2f}C")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
