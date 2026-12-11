"""Python access latency vs. the number of resting orders (docs/python-latency.md).

Same C++-driven tick loop as bench_latency.py (replace+ACK one order, open a
read scope, call the Python strategy) through the production pybind11 module,
on books of growing size:

  spread:  32 near levels x 1 order + `far` resting orders, one per level, below
           the market (many price levels in the index)
  stacked: 32 near levels x `per_level` orders (the levels the strategy reads
           are deep; best moves every `per_level` ticks)

Per scenario: ns per tick for C++ alone (none), C++ with the 8-level snapshot
refresh (none_push), and Python variants. CSV: round,scenario,orders,variant,ns
usage: PYTHONPATH=<build dir> python3 bench_scale.py [rounds] [ticks] > scale.csv
       python3 bench_scale.py --summarize scale.csv   (markdown table)
"""
import sys
import timeit
from array import array

SUMMARIZE = len(sys.argv) > 2 and sys.argv[1] == "--summarize"
if not SUMMARIZE:
    import numpy as np

    import oms_lat_pb as pb

    ROUNDS = int(sys.argv[1]) if len(sys.argv) > 1 else 5
    TICKS = int(sys.argv[2]) if len(sys.argv) > 2 else 20_000
WIDTH = 32

SCENARIOS = {
    **{f"spread.{n}": (1, n) for n in (0, 1_000, 10_000, 85_000, 500_000)},
    **{f"stacked.{k}": (k, 0) for k in (10, 100, 1_000)},
    "both.100x85000": (100, 85_000),
}
# Strategy read, as in bench_latency.py: best, then confirmed total of the
# levels within 8 ticks of the best.
PULL = {
    "flat_into": "b = v.best(h); n = v.levels_flat_into(h, abuf, b - 7, b); s = sum(abuf[1:2 * n:2])",
    "structured_into": "b = v.best(h); n = v.levels_into(h, sbuf, b - 7, b); s = int(sbuf['confirmed'][:n].sum())",
    # Order IDs resting at the best level (scales with orders per level).
    "orders_at_best": "b = v.best(h); n = v.orders_at_into(h, b, ids); s = n",
}
VARIANTS = ["none", "none_push", "push_noview", *PULL]


def tick(variant, per_level, far):
    depth = 8 if variant in ("none_push", "push_noview") else 0
    f = pb.Fixture(WIDTH, TICKS + 10, depth, per_level, far)
    if variant.startswith("none"):
        cb, kw = None, {}
    elif variant == "push_noview":
        snap = f.snapshot

        def cb():
            n = snap[2]
            return sum(snap[6:5 + 8 * n:8])
        kw = {"noview": True}
    else:
        ns = {"h": f.handle, "abuf": array("q", bytes(8 * 16)),
              "sbuf": np.zeros(16, dtype=pb.LEVEL_DTYPE),
              "ids": np.zeros(max(per_level, 2) + 8, dtype=np.uint64)}
        exec("def cb(v):\n    " + PULL[variant].replace("; ", "\n    ")
             + "\n    return s\n", ns)
        cb, kw = ns["cb"], {}
    start = timeit.default_timer()
    f.run(TICKS, cb, **kw)
    return (timeit.default_timer() - start) * 1e9 / TICKS


def summarize(path):
    import csv
    import statistics
    from collections import defaultdict

    runs, orders = defaultdict(list), {}
    with open(path) as f:
        for r in csv.DictReader(f):
            runs[r["scenario"], r["variant"]].append(float(r["ns"]))
            orders[r["scenario"]] = int(r["orders"])
    rounds = len(next(iter(runs.values())))
    print(f"Median ns per tick over {rounds} rounds; Python extra in parentheses "
          "(push_noview vs none_push, pulls vs none).\n")
    print("| scenario | orders | " + " | ".join(VARIANTS) + " |")
    print("|---|---:|" + "---:|" * len(VARIANTS))
    for s in SCENARIOS:
        m = {v: statistics.median(runs[s, v]) for v in VARIANTS}
        cells = []
        for v in VARIANTS:
            if v.startswith("none"):
                cells.append(f"{m[v]:,.0f}")
            else:
                base = m["none_push" if v == "push_noview" else "none"]
                cells.append(f"{m[v]:,.0f} ({m[v] - base:,.0f})")
        print(f"| `{s}` | {orders[s]:,} | " + " | ".join(cells) + " |")


def main():
    if SUMMARIZE:
        return summarize(sys.argv[2])
    print("round,scenario,orders,variant,ns")
    tasks = [(s, v) for s in SCENARIOS for v in VARIANTS]
    for r in range(ROUNDS):
        order = tasks[r % len(tasks):] + tasks[:r % len(tasks)]
        if r % 2:
            order.reverse()
        for scenario, variant in order:
            per_level, far = SCENARIOS[scenario]
            ns = tick(variant, per_level, far)
            orders = WIDTH * per_level + far + 2
            print(f"{r},{scenario},{orders},{variant},{ns:.1f}", flush=True)


if __name__ == "__main__":
    main()
