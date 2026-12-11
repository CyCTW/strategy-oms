"""Correctness of the latency-study modules (docs/python-latency.md).

pybind11, nanobind, raw CPython and ctypes variants must return the same
data for the same fixture state, keep the read-scope checks, and the pushed
snapshot must match the pulled queries.
"""
import ctypes
from array import array

import numpy as np
import pytest

import oms_lat_c
import oms_lat_nb
import oms_lat_pb

MODULES = [oms_lat_pb, oms_lat_nb, oms_lat_c]


def state(mod, ticks):
    f = mod.Fixture(32, ticks + 10)
    h = f.handle
    out = []
    for _ in range(ticks):
        f.step()

        def read(v):
            b = v.best(h)
            buf = array("q", bytes(8 * 16))
            n = v.levels_flat_into(h, buf, b - 7, b)
            npbuf = np.zeros(16, dtype=np.int64)
            assert v.levels_flat_into(h, npbuf, b - 7, b) == n
            assert npbuf.tolist() == buf.tolist()
            pairs = v.levels_pairs(h, b - 7, b)
            assert [x for p in pairs for x in p] == buf.tolist()[: 2 * n]
            far = v.levels_pairs(h, 0, 20_000)
            return (b, n, tuple(buf), v.level_t(h, b), v.level_t(h, b + 1),
                    far)

        out.append(f.read(read))
    return out


def test_modules_agree_while_the_market_rolls():
    # 300 ticks: the best moves 300 prices, so the window slides many times.
    results = [state(m, 300) for m in MODULES]
    assert results[0] == results[1] == results[2]
    first, last = results[0][0], results[0][-1]
    assert first[0] == 100_032 and last[0] == 100_331
    assert first[1] == 8 and first[3] == (10, 0, 0, 0, 0, 0, 1)
    assert first[4] is None
    assert first[5] == ((10_000, 10), (1, 10))  # far bids, best first


@pytest.mark.parametrize("mod", [oms_lat_pb, oms_lat_c])
def test_snapshot_matches_pulled_levels(mod):
    f = mod.Fixture(32, 400, 8)
    h = f.handle
    snap = f.snapshot
    for _ in range(300):
        f.step()

        def check(v):
            b = v.best(h)
            buf = array("q", bytes(8 * 16))
            n = v.levels_flat_into(h, buf, b - 7, b)
            assert snap[1] == b and snap[2] == n
            assert [snap[5 + 8 * i] for i in range(n)] == list(buf[0:2 * n:2])
            assert [snap[6 + 8 * i] for i in range(n)] == list(buf[1:2 * n:2])
        f.read(check)


@pytest.mark.parametrize("mod", MODULES)
def test_scope_checks(mod):
    f = mod.Fixture(8, 100)
    h = f.handle
    kept = []
    f.read(lambda v: kept.append(v))
    assert not kept[0].valid
    with pytest.raises(RuntimeError):
        kept[0].best(h)
    with pytest.raises(RuntimeError):
        f.read(lambda v: kept[0].level_t(h, 100_000))
    with pytest.raises(TypeError):
        f.read(lambda v: v.levels_flat_into(h, array("d", [0.0] * 4), 0, 1))
    with pytest.raises((TypeError, BufferError)):
        f.read(lambda v: v.levels_flat_into(h, bytes(32), 0, 1))  # read-only
    with pytest.raises(ZeroDivisionError):
        f.read(lambda v: 1 / 0)
    assert f.read(lambda v: v.valid)  # scope closed after the error


@pytest.mark.parametrize("mod", MODULES)
def test_run_drives_ticks(mod):
    f = mod.Fixture(16, 1000)
    h = f.handle
    seen = []
    f.run(50, lambda v: seen.append(v.best(h)))
    f.run(50, None)
    assert seen == list(range(100_016, 100_066))
    assert f.read(lambda v: v.best(h)) == 100_115


def test_ctypes_exports():
    lib = ctypes.CDLL(oms_lat_c.__file__)
    lib.oms_lat_best.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int64)]
    lib.oms_lat_levels_flat.argtypes = [
        ctypes.c_void_p, ctypes.c_int64, ctypes.c_int64,
        ctypes.POINTER(ctypes.c_int64), ctypes.c_size_t]
    lib.oms_lat_levels_flat.restype = ctypes.c_long
    f = oms_lat_c.Fixture(32, 100)
    addr = f.address
    out = ctypes.c_int64()
    assert lib.oms_lat_best(addr, ctypes.byref(out)) == -1  # outside a scope
    buf = (ctypes.c_int64 * 16)()

    def read(v):
        assert lib.oms_lat_best(addr, ctypes.byref(out)) == 0
        n = lib.oms_lat_levels_flat(addr, out.value - 7, out.value, buf, 8)
        pyb = array("q", bytes(8 * 16))
        assert v.levels_flat_into(f.handle, pyb, out.value - 7, out.value) == n
        return out.value, list(buf) == list(pyb)

    assert f.read(read) == (100_031, True)


def test_push_noview_and_args_see_fresh_snapshot():
    f = oms_lat_c.Fixture(16, 1000, 8)
    snap = f.snapshot
    seen = []
    f.run(40, lambda: seen.append((snap[1], snap[2], snap[5], snap[6])), True)
    assert seen == [(100_016 + i, 8, 100_016 + i, 10) for i in range(40)]
    g = oms_lat_pb.Fixture(16, 1000, 8)
    got = []
    g.run(3, lambda t: got.append(t[:7]), True)
    assert got == [(i + 2, 100_016 + i, 8, 180, 0, 100_016 + i, 10)
                   for i in range(3)]
    gs = g.snapshot
    tops = []
    g.run(3, lambda: tops.append((gs[0], gs[1])), noview=True)
    assert tops == [(i + 5, 100_019 + i) for i in range(3)]
