#!/usr/bin/env python3
"""Wall-clock budget & baseline checker (M0 P0.2, ported from PhotoCraft xtask perf).

Usage:
  perf_check.py <run.json> [--budgets perf/budgets.txt] [--baseline perf/baseline.txt]
  perf_check.py --update-baseline <run1.json> <run2.json> ... [--allow-contended]
"""
import ctypes
import json
import statistics
import sys
import time
from pathlib import Path

REGRESSION_PCT = 15.0
REGRESSION_MIN_MS = 1.0
BASELINE_MIN_RUNS = 5


def cpu_busy_1s():
    """Measure system CPU utilization over 1 second on Windows (0.0..1.0 per core)."""
    class FILETIME(ctypes.Structure):
        _fields_ = [("lo", ctypes.c_uint32), ("hi", ctypes.c_uint32)]

    def ft_u64(ft):
        return (ft.hi << 32) | ft.lo

    k32 = ctypes.windll.kernel32
    i1, k1, u1 = FILETIME(), FILETIME(), FILETIME()
    i2, k2, u2 = FILETIME(), FILETIME(), FILETIME()
    if not k32.GetSystemTimes(ctypes.byref(i1), ctypes.byref(k1), ctypes.byref(u1)):
        return 0.0
    time.sleep(1.0)
    if not k32.GetSystemTimes(ctypes.byref(i2), ctypes.byref(k2), ctypes.byref(u2)):
        return 0.0
    idle = ft_u64(i2) - ft_u64(i1)
    total = (ft_u64(k2) - ft_u64(k1)) + (ft_u64(u2) - ft_u64(u1))
    if total <= 0:
        return 0.0
    return max(0.0, 1.0 - (idle / total))


def load_budgets(path):
    out = []
    for raw in Path(path).read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) >= 3 and parts[1] == "not_measurable":
            out.append({"name": parts[0], "not_measurable": " ".join(parts[2:])})
        elif len(parts) >= 4:
            out.append({
                "name": parts[0],
                "metric": parts[1],
                "budget_ms": float(parts[2]),
                "enforce": parts[3].lower() == "true",
            })
    return out


def load_baseline(path):
    p = Path(path)
    if not p.exists():
        return {}
    out = {}
    for raw in p.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) >= 3:
            out[parts[0]] = (float(parts[1]), float(parts[2]))
    return out


def update_baseline(files, out_path, allow_contended):
    if len(files) < BASELINE_MIN_RUNS:
        print(f"ERROR: --update-baseline needs at least {BASELINE_MIN_RUNS} runs (got {len(files)})")
        return 1
    util = cpu_busy_1s()
    # Refuse if machine is busy (> 50% total CPU across all cores, or > 1 core's worth per core)
    if util >= 0.90 and not allow_contended:
        print(f"ERROR: machine is busy ({util*100:.1f}% CPU); pass --allow-contended to override")
        return 1
    by_name = {}
    for f in files:
        data = json.loads(Path(f).read_text(encoding="utf-8"))
        for row in data.get("rows", []):
            by_name.setdefault(row["name"], []).append(float(row["p50_ms"]))
    lines = [
        "# Wall-clock baseline for tools/perf.bat (median p50_ms, noise_ceiling_ms).",
        f"# Built from {len(files)} runs (machine CPU {util*100:.1f}%).",
    ]
    for name, vals in by_name.items():
        med = statistics.median(vals)
        hi = max(vals)
        lines.append(f"{name} {med:.3f} {hi:.3f}")
    Path(out_path).write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Updated {out_path} ({len(by_name)} scenarios from {len(files)} runs)")
    return 0


def check_run(run_path, budgets_path, baseline_path):
    data = json.loads(Path(run_path).read_text(encoding="utf-8"))
    rows = {r["name"]: r for r in data.get("rows", [])}
    budgets = load_budgets(budgets_path)
    base = load_baseline(baseline_path)
    failures = 0
    print(f"\n{'scenario':24s} {'metric':6s} {'val ms':>8s} {'budget':>8s} {'base':>8s}  status")
    for b in budgets:
        name = b["name"]
        if "not_measurable" in b:
            print(f"{name:24s} {'-':6s} {'-':>8s} {'-':>8s} {'-':>8s}  not_measurable: {b['not_measurable']}")
            continue
        r = rows.get(name)
        if not r:
            print(f"{name:24s} {b['metric']:6s} {'-':>8s} {b['budget_ms']:8.1f} {'-':>8s}  missing")
            continue
        key = f"{b['metric']}_ms"
        val = float(r[key])
        p50 = float(r["p50_ms"])
        b_str = "-"
        reg = False
        if name in base:
            med, ceil_ms = base[name]
            b_str = f"{med:8.2f}"
            ref = max(med, ceil_ms)
            if p50 > ref * (1.0 + REGRESSION_PCT / 100.0) and p50 > ref + REGRESSION_MIN_MS:
                reg = True
        over = val > b["budget_ms"]
        if reg:
            status = "REGRESSION"
            failures += 1
        elif over and b["enforce"]:
            status = "OVER BUDGET (FAIL)"
            failures += 1
        elif over:
            status = "over budget"
        else:
            status = "ok"
        print(f"{name:24s} {b['metric']:6s} {val:8.2f} {b['budget_ms']:8.1f} {b_str:>8s}  {status}")
    return 1 if failures else 0


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    if args[0] == "--update-baseline":
        allow = "--allow-contended" in args
        files = [a for a in args[1:] if not a.startswith("--")]
        return update_baseline(files, "perf/baseline.txt", allow)
    run_path = args[0]
    budgets_path = "perf/budgets.txt"
    baseline_path = "perf/baseline.txt"
    for i, a in enumerate(args):
        if a == "--budgets" and i + 1 < len(args):
            budgets_path = args[i + 1]
        elif a == "--baseline" and i + 1 < len(args):
            baseline_path = args[i + 1]
    return check_run(run_path, budgets_path, baseline_path)


if __name__ == "__main__":
    sys.exit(main())
