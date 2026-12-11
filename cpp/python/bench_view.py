"""Per-call cost of the read-only view from Python (docs/python-view.md).

Builds a 32-level bid book plus two far prices through the testing Host,
then times each query inside one read scope. Reports ns per call (median of
rounds), including the Python loop; `loop` is the empty-loop baseline.
usage: PYTHONPATH=<build dir> python3 bench_view.py [calls] [rounds]
"""
import statistics
import sys
import time

import numpy as np

from oms_view import LEVEL_DTYPE, Book
from oms_view.testing import Host

calls = int(sys.argv[1]) if len(sys.argv) > 1 else 200_000
rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 7

book = Book(strategy=1, instrument=2330, buy=True)
host = Host()
prices = [100_000 - i for i in range(32)] + [1, 50_000_000]
for i, p in enumerate(prices, 1):
    host.new_order(i, i, book, p, 10)
    host.accepted(1, i, i, i, 1000 + i, p, 10)


def bench(v):
    h = v.book(book)
    buf = np.empty(64, dtype=LEVEL_DTYPE)
    ids = np.empty(64, dtype=np.uint64)
    cases = {
        "loop": lambda: None,
        "best": lambda: v.best(h),
        "level": lambda: v.level(h, 99_990),
        "level.confirmed": lambda: v.level(h, 99_990).confirmed,
        "levels(8 rows)": lambda: v.levels(h, lo=99_993, hi=100_000),
        "levels(34 rows)": lambda: v.levels(h),
        "levels_into(8)": lambda: v.levels_into(h, buf, 99_993, 100_000),
        "orders_at": lambda: v.orders_at(h, 99_990),
        "orders_at_into": lambda: v.orders_at_into(h, 99_990, ids),
        "order": lambda: v.order(5),
        "book(Book)": lambda: v.book(book),
        "reserved": lambda: v.reserved(h),
    }
    out = {}
    for name, f in cases.items():
        per = []
        for _ in range(rounds):
            t = time.perf_counter_ns()
            for _ in range(calls):
                f()
            per.append((time.perf_counter_ns() - t) / calls)
        out[name] = statistics.median(per)
    return out


for name, ns in host.read(bench).items():
    print(f"{name:16} {ns:7.1f} ns/call")
