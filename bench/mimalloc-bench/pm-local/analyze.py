#!/usr/bin/env python3
"""Aggregate mimalloc-bench benchres.csv files: median elapsed time & peak RSS per (test, alloc)."""
import sys, statistics, collections, math

def parse(paths):
    data = collections.defaultdict(lambda: {"time": [], "rss": [], "user": [], "sys": []})
    order_t, order_a = [], []
    for p in paths:
        with open(p, encoding="utf-8", errors="replace") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                parts = s.split()
                if len(parts) < 4:
                    continue
                test, alloc, tstr = parts[0], parts[1], parts[2]
                if tstr.startswith("0:"):
                    tstr = tstr[2:]
                try:
                    t = float(tstr); rss = float(parts[3])
                except ValueError:
                    continue
                if test not in data[(test, alloc)] and test not in order_t:
                    order_t.append(test)
                if alloc not in order_a:
                    order_a.append(alloc)
                d = data[(test, alloc)]
                d["time"].append(t); d["rss"].append(rss)
                try:
                    d["user"].append(float(parts[4])); d["sys"].append(float(parts[5]))
                except Exception:
                    pass
    return data, order_t, order_a

def med(xs):
    return statistics.median(xs) if xs else float("nan")

def fmt(x, nd=2):
    return f"{x:.{nd}f}"

def main():
    paths = sys.argv[1:]
    if not paths:
        print("usage: analyze.py results.csv [...]"); return
    data, tests, allocs = parse(paths)
    pref = ["pm", "je", "sn", "tcg", "tc", "mi", "sys"]
    allocs = [a for a in pref if a in allocs] + [a for a in allocs if a not in pref]
    print("files:", ", ".join(paths))
    print("allocs:", " ".join(allocs))
    print()
    print("## Elapsed time, median seconds")
    print("| test | " + " | ".join(allocs) + " |")
    print("|---|" + "---|" * len(allocs))
    geot = {a: [] for a in allocs}
    for t in tests:
        row = []
        pm = med(data[(t, "pm")]["time"]) if (t, "pm") in data else float("nan")
        for a in allocs:
            v = med(data[(t, a)]["time"]) if (t, a) in data else float("nan")
            row.append(fmt(v))
            if a != "pm" and not math.isnan(v) and not math.isnan(pm) and v > 0:
                geot[a].append(pm / v)
        print(f"| {t} | " + " | ".join(row) + " |")
    print()
    print("## Peak RSS, median MB (GNU time maxrss KB / 1024)")
    print("| test | " + " | ".join(allocs) + " |")
    print("|---|" + "---|" * len(allocs))
    geor = {a: [] for a in allocs}
    for t in tests:
        row = []
        pm = med(data[(t, "pm")]["rss"]) if (t, "pm") in data else float("nan")
        for a in allocs:
            v = med(data[(t, a)]["rss"]) if (t, a) in data else float("nan")
            row.append(fmt(v / 1024.0, 1))
            if a != "pm" and not math.isnan(v) and not math.isnan(pm) and v > 0:
                geor[a].append(pm / v)
        print(f"| {t} | " + " | ".join(row) + " |")
    print()
    print("## Geometric mean of pm/other (time <1 = pm faster, >1 = pm slower; RSS >1 = pm uses more memory)")
    for a in allocs:
        if a == "pm":
            continue
        gt = math.exp(sum(math.log(x) for x in geot[a]) / len(geot[a])) if geot[a] else float("nan")
        gr = math.exp(sum(math.log(x) for x in geor[a]) / len(geor[a])) if geor[a] else float("nan")
        print(f"vs {a:4s}: time pm/{a} geomean = {gt:.3f} (speedup {a}/pm = {1.0/gt:.3f}, n={len(geot[a])}), rss pm/{a} geomean = {gr:.3f} (n={len(geor[a])})")
    print()
    print("## Raw (min..max) elapsed per test/alloc where repeats > 1")
    for t in tests:
        for a in allocs:
            ts = data[(t, a)]["time"]
            if len(ts) > 1:
                print(f"{t:16s} {a:4s} n={len(ts)} med={med(ts):.3f} min={min(ts):.3f} max={max(ts):.3f}")

if __name__ == "__main__":
    main()
