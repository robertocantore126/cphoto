"""Summarise a PhotoCraft C trace (traces/*.json): per zone, calls, total, mean and p95 per call,
and per frame. Usage: python -I tools/trace_summary.py [trace.json] [--top N]"""
import collections
import glob
import json
import sys


def main():
    argv = sys.argv[1:]
    top = 30
    if "--top" in argv:
        i = argv.index("--top")
        top = int(argv[i + 1])
        del argv[i:i + 2]
    args = [a for a in argv if not a.startswith("--")]
    path = args[0] if args else sorted(glob.glob("traces/*.json"))[-1]
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    ev = data["traceEvents"]
    zones = collections.defaultdict(list)
    for e in ev:
        if e.get("ph") == "X":
            zones[e["name"]].append(e["dur"] / 1000.0)
    frames = max(1, len(zones.get("ui.frame", [])))
    print(f"{path}: {frames} frames, {data.get('otherData')}")
    print(f"{'zone':26s} {'calls':>7s} {'total ms':>9s} {'ms/frame':>9s} {'mean':>7s} {'p95':>7s} {'max':>7s}")
    for name, d in sorted(zones.items(), key=lambda kv: -sum(kv[1]))[:top]:
        d.sort()
        p95 = d[min(len(d) - 1, int(len(d) * 0.95))]
        print(f"{name:26s} {len(d):7d} {sum(d):9.2f} {sum(d) / frames:9.3f} {sum(d) / len(d):7.3f} {p95:7.3f} {d[-1]:7.3f}")
    counters = collections.defaultdict(lambda: collections.Counter())
    for e in ev:
        if e.get("ph") == "C":
            for k, v in e["args"].items():
                if isinstance(v, int):
                    counters[e["name"]][k] += v
    for name in ("canvas", "text cache", "cache", "tiles", "allocations"):
        if name in counters:
            print(f"{name:12s} totals: " + ", ".join(f"{k} {v}" for k, v in counters[name].items()))


if __name__ == "__main__":
    main()
