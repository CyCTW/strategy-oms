"""Summarize bench_latency.py CSVs into markdown tables.

Each cell: median over rounds (min-max). For ticks, "Python" is the tick
time minus the C++-only loop (`<module>.none`; `c.none_push` for every push
variant, which includes the snapshot refresh), i.e. what the Python strategy
read adds per tick.
usage: summarize_latency.py CSV [CSV ...]
"""
import csv
import statistics
import sys
from collections import defaultdict

data = defaultdict(lambda: defaultdict(list))
for path in sys.argv[1:]:
    with open(path) as f:
        for r in csv.DictReader(f):
            data[r["section"]][r["variant"]].append(float(r["ns"]))


def cell(v):
    return f"{statistics.median(v):.0f} ({min(v):.0f}–{max(v):.0f})"


print("## 微量測（一個讀取區段內，每次執行 ns）\n")
print("| 敘述 | ns |")
print("|---|---:|")
for name, v in data["micro"].items():
    print(f"| `{name}` | {cell(v)} |")

print("\n## 端到端（每 tick ns：兩次 C++ 寫入＋讀取區段＋策略讀取）\n")
print("| 變體 | 每 tick | Python 額外 |")
print("|---|---:|---:|")
ticks = data["tick"]
for name, v in ticks.items():
    mod = name.split(".")[0]
    # Push variants refresh the snapshot in C++ (module-independent cost).
    base = "c.none_push" if "push" in name else f"{mod}.none"
    if name.endswith("none") or name == "c.none_push":
        extra = "—"
    else:
        extra = f"{statistics.median(v) - statistics.median(ticks[base]):.0f}"
    print(f"| `{name}` | {cell(v)} | {extra} |")
