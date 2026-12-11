"""Python access latency study (docs/python-latency.md).

Same C++ OMS fixture (32 consecutive bid levels + 2 far bids, sliding-window
index), accessed through pybind11, nanobind, the raw CPython API and ctypes,
with several result formats.

  micro: one statement timed with timeit inside a single read scope
         (ns per execution; `pass` is the loop baseline)
  tick:  C++-driven loop of [replace+ACK the lowest order to a new best,
         open read scope, call the Python strategy callback]; ns per tick.
         `*.none` runs the same loop without Python (C++ cost alone).

Variants run in rotated order every round; output CSV: round,section,variant,ns
usage: PYTHONPATH=<build dir> python3 bench_latency.py [rounds] [calls] [ticks]
"""
import ctypes
import sys
import timeit
from array import array

import numpy as np

import oms_lat_c
import oms_lat_nb
import oms_lat_pb

ROUNDS = int(sys.argv[1]) if len(sys.argv) > 1 else 9
CALLS = int(sys.argv[2]) if len(sys.argv) > 2 else 200_000
TICKS = int(sys.argv[3]) if len(sys.argv) > 3 else 20_000
MODS = {"pb": oms_lat_pb, "nb": oms_lat_nb, "c": oms_lat_c}

lib = ctypes.CDLL(oms_lat_c.__file__)
lib.oms_lat_best.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int64)]
lib.oms_lat_levels_flat.argtypes = [
    ctypes.c_void_p, ctypes.c_int64, ctypes.c_int64,
    ctypes.POINTER(ctypes.c_int64), ctypes.c_size_t]
lib.oms_lat_levels_flat.restype = ctypes.c_long

# Strategy read: best price, then the confirmed total of the levels within 8
# ticks of the best. Each variant gets the same data a different way.
READ8 = {
    "pb.structured_into": "b = v.best(h); n = v.levels_into(h, sbuf, b - 7, b); s = int(sbuf['confirmed'][:n].sum())",
    "pb.structured_into_tolist": "b = v.best(h); n = v.levels_into(h, sbuf, b - 7, b); s = sum(sbuf['confirmed'][:n].tolist())",
    "pb.levels_new_array": "b = v.best(h); r = v.levels(h, b - 7, b); s = int(r['confirmed'].sum())",
    "pb.flat_into": "b = v.best(h); n = v.levels_flat_into(h, abuf, b - 7, b); s = sum(abuf[1:2 * n:2])",
    "nb.flat_into": "b = v.best(h); n = v.levels_flat_into(h, abuf, b - 7, b); s = sum(abuf[1:2 * n:2])",
    "c.flat_into": "b = v.best(h); n = v.levels_flat_into(h, abuf, b - 7, b); s = sum(abuf[1:2 * n:2])",
    "c.flat_into_bound": "b = best(h); n = flat(h, abuf, b - 7, b); s = sum(abuf[1:2 * n:2])",
    "pb.pairs": "b = v.best(h); s = sum([c for _, c in v.levels_pairs(h, b - 7, b)])",
    "nb.pairs": "b = v.best(h); s = sum([c for _, c in v.levels_pairs(h, b - 7, b)])",
    "c.pairs": "b = v.best(h); s = sum([c for _, c in v.levels_pairs(h, b - 7, b)])",
    "c.ctypes": "best_fn(addr, pout); b = out.value; n = flat_fn(addr, b - 7, b, cbuf, 8); s = sum(cbuf[1:2 * n:2])",
    # Production Snapshot layout: [epoch, best, count, reserved, uncertain,
    # count x 8 fields]; confirmed is field 1, so offsets 6, 14, ...
    "c.push_snapshot": "b = snap[1]; n = snap[2]; s = sum(snap[6:5 + 8 * n:8])",
    "pb.push_snapshot": "b = snap[1]; n = snap[2]; s = sum(snap[6:5 + 8 * n:8])",
    "c.push_snapshot_tolist": "t = snap.tolist(); b = t[1]; n = t[2]; s = sum(t[6:5 + 8 * n:8])",
    "c.push_numpy": "b = int(snp[1]); n = int(snp[2]); s = int(snp[6:5 + 8 * n:8].sum())",
}
MICRO = {
    "pass": ("c", "pass"),
    "best.pb": ("pb", "v.best(h)"),
    "best.pb_bare": ("pb", "v.best_bare(h)"),
    "best.pb_bound": ("pb", "best(h)"),
    "best.nb": ("nb", "v.best(h)"),
    "best.c": ("c", "v.best(h)"),
    "best.c_bound": ("c", "best(h)"),
    "best.ctypes": ("c", "best_fn(addr, pout); out.value"),
    "best.push_snapshot": ("c", "snap[1]"),
    "best.push_numpy": ("c", "int(snp[1])"),
    "level.pb_object": ("pb", "v.level(h, 100_030).confirmed"),
    "level.pb_tuple": ("pb", "v.level_t(h, 100_030)[0]"),
    "level.nb_tuple": ("nb", "v.level_t(h, 100_030)[0]"),
    "level.c_tuple": ("c", "v.level_t(h, 100_030)[0]"),
    "level.pb_structured_into": ("pb", "v.levels_into(h, sbuf, 100_030, 100_030); sbuf[0]['confirmed']"),
    **{"read8." + k: (k.split(".")[0], s) for k, s in READ8.items()},
}


def namespace(mod_key, f, v, push):
    ns = {"v": v, "h": f.handle, "abuf": array("q", bytes(8 * 16)),
          "cbuf": (ctypes.c_int64 * 16)(), "np": np}
    if push:
        ns["snap"] = f.snapshot
        ns["snp"] = np.frombuffer(ns["snap"], dtype=np.int64)
    if mod_key == "pb":
        ns["sbuf"] = np.zeros(16, dtype=oms_lat_pb.LEVEL_DTYPE)
    ns["best"] = v.best
    if hasattr(v, "levels_flat_into"):
        ns["flat"] = v.levels_flat_into
    if mod_key == "c":
        out = ctypes.c_int64()
        ns.update(addr=f.address, out=out, pout=ctypes.byref(out),
                  best_fn=lib.oms_lat_best, flat_fn=lib.oms_lat_levels_flat)
    return ns


def micro(name):
    mod_key, stmt = MICRO[name]
    push = "snap" in stmt or "snp" in stmt
    f = MODS[mod_key].Fixture(32, 1_000, 8 if push else 0)
    f.step()

    def body(v):
        ns = namespace(mod_key, f, v, push)
        return timeit.Timer(stmt, globals=ns).timeit(CALLS) * 1e9 / CALLS

    return f.read(body)


# name: (module, callback body or None/"noview"/"args", snapshot depth)
TICK = {
    **{f"{m}.none": (m, None, 0) for m in ("pb", "nb", "c")},
    "c.none_push": ("c", None, 8),
    "pb.structured_into": ("pb", READ8["pb.structured_into"], 0),
    "pb.levels_new_array": ("pb", READ8["pb.levels_new_array"], 0),
    "pb.flat_into": ("pb", READ8["pb.flat_into"], 0),
    "nb.flat_into": ("nb", READ8["nb.flat_into"], 0),
    "c.flat_into": ("c", READ8["c.flat_into"], 0),
    "c.pairs": ("c", READ8["c.pairs"], 0),
    "c.ctypes": ("c", READ8["c.ctypes"], 0),
    "c.push_snapshot": ("c", READ8["c.push_snapshot"], 8),
    "pb.push_snapshot": ("pb", READ8["pb.push_snapshot"], 8),
    "c.push_snapshot_tolist": ("c", READ8["c.push_snapshot_tolist"], 8),
    "c.push_noview": ("c", "noview", 8),
    "pb.push_noview": ("pb", "noview", 8),
    "pb.push_args": ("pb", "args", 8),
}


def tick(name):
    mod_key, body, depth = TICK[name]
    f = MODS[mod_key].Fixture(32, TICKS + 10, depth)
    start = None
    if body is None:
        start = timeit.default_timer()
        f.run(TICKS, None)
    elif body == "noview":
        # Snapshot reader without a View: callback() only.
        snap = f.snapshot

        def cb():
            n = snap[2]
            return sum(snap[6:5 + 8 * n:8])
        start = timeit.default_timer()
        if mod_key == "pb":
            f.run(TICKS, cb, noview=True)
        else:
            f.run(TICKS, cb, True)
    elif body == "args":
        # The snapshot contents passed as a tuple of ints instead of a View.
        def cb(t):
            n = t[2]
            return sum(t[6:5 + 8 * n:8])
        start = timeit.default_timer()
        f.run(TICKS, cb, True)
    else:
        # Buffers, handle, snapshot and ctypes objects are bound once, as a
        # strategy would. Bound View methods cannot be: each tick has a new
        # View.
        ns = f.read(lambda v: namespace(mod_key, f, v, depth > 0))
        for k in ("v", "best", "flat"):
            ns.pop(k, None)
        src = "def cb(v):\n    " + body.replace("; ", "\n    ") + "\n    return s\n"
        exec(src, ns)
        start = timeit.default_timer()
        f.run(TICKS, ns["cb"])
    return (timeit.default_timer() - start) * 1e9 / TICKS


def main():
    print("round,section,variant,ns")
    tasks = [("micro", n) for n in MICRO] + [("tick", n) for n in TICK]
    for r in range(ROUNDS):
        order = tasks[r % len(tasks):] + tasks[:r % len(tasks)]
        if r % 2:
            order.reverse()
        for section, name in order:
            ns = micro(name) if section == "micro" else tick(name)
            print(f"{r},{section},{name},{ns:.1f}", flush=True)


if __name__ == "__main__":
    main()
