"""Tests for the read-only Python view of the C++ OMS (docs/python-view.md).

Writes go through oms_view.testing.Host (the C++ write path); every query
goes through a View inside host.read().
"""
import random

import numpy as np
import pytest

import oms_view
from oms_view import Book
from oms_view.testing import Host

BID = Book(strategy=1, instrument=2330, buy=True)
ASK = Book(strategy=1, instrument=2330, buy=False)


class Driver:
    """Small helper that tracks IDs and report sequence numbers."""

    def __init__(self, host):
        self.host = host
        self.seq = 0
        self.req = 0

    def next_req(self):
        self.req += 1
        return self.req

    def place(self, oid, book, price, qty=10, accept=True):
        req = self.next_req()
        self.host.new_order(oid, req, book, price, qty)
        if accept:
            self.seq += 1
            self.host.accepted(1, self.seq, oid, req, 10_000 + oid, price, qty)
        return req


def read(host, f):
    return host.read(f)


def test_book_values():
    assert BID == Book(strategy=1, account=1, venue=1, instrument=2330, buy=True)
    assert BID != ASK
    assert hash(BID) == hash(Book(strategy=1, instrument=2330))
    assert "instrument=2330" in repr(BID)
    with pytest.raises(TypeError):
        Book(1)  # keyword-only


def test_basic_queries():
    host = Host()
    d = Driver(host)
    assert read(host, lambda v: v.book(BID)) is None
    for i, p in enumerate([100_00, 99_99, 99_98]):
        d.place(i + 1, BID, p)
    d.place(4, BID, 101_00, qty=5, accept=False)  # pending new above market
    d.place(5, BID, 1, qty=7)  # far refill price

    def check(v):
        h = v.book(BID)
        assert v.best(h) == 100_00  # pending 101_00 is not working yet
        lvl = v.level(h, 100_00)
        assert (lvl.confirmed, lvl.new_qty, lvl.order_count) == (10, 0, 1)
        assert v.level(h, 101_00).new_qty == 5
        assert v.level(h, 12345) is None
        rows = v.levels(h)
        assert rows.dtype.names == (
            "price", "confirmed", "new_qty", "cancel_qty",
            "replace_in", "replace_out", "uncertain", "order_count")
        assert rows["price"].tolist() == [1, 99_98, 99_99, 100_00, 101_00]
        assert v.levels(h, lo=99_99, hi=100_00)["price"].tolist() == [99_99, 100_00]
        assert v.levels(h, limit=2)["price"].tolist() == [1, 99_98]
        assert len(v.levels(h, lo=5, hi=4)) == 0
        assert v.orders_at(h, 100_00).tolist() == [1]
        assert v.orders_at(h, 12345).dtype == np.uint64
        ids = np.zeros(4, dtype=np.uint64)
        assert v.orders_at_into(h, 100_00, ids) == 1 and ids[0] == 1
        assert v.orders_at_into(h, 12345, ids) == 0
        with pytest.raises(TypeError):
            v.orders_at_into(h, 100_00, np.zeros(4, dtype=np.int64))
        assert v.reserved(h) == 10 * 3 + 5 + 7
        assert v.uncertain(h) == 0
        o = v.order(1)
        assert (o.price, o.leaves, o.lifecycle) == (100_00, 10, oms_view.Lifecycle.WORKING)
        assert o.book == BID and o.exchange_id == 10_001 and o.pending is None
        assert v.order(4).pending.kind == oms_view.RequestKind.NEW
        assert v.order(999) is None
        assert v.request(1).state == oms_view.RequestState.ACCEPTED
        assert v.intent(1).desired == (100_00, 10)
        assert not v.halted and v.last_sequence(1) == 4
        return True

    assert read(host, check)


def test_fill_replace_cancel_flow():
    host = Host()
    d = Driver(host)
    d.place(1, BID, 100_00)
    d.seq += 1
    host.fill(1, d.seq, 1, 1, 1, 20261211, 1, 4, 100_00)
    version = read(host, lambda v: v.order(1).version)
    req = d.next_req()
    host.replace(1, req, version, 100_05, 10)

    def pending(v):
        h = v.book(BID)
        assert v.level(h, 100_00).replace_out == 6
        assert v.level(h, 100_05).replace_in == 6  # new total minus filled
        assert v.best(h) == 100_00
        assert v.intent(1).status == oms_view.IntentStatus.WAITING
    read(host, pending)
    d.seq += 1
    host.replaced(1, d.seq, 1, req, 10_001, 100_05, 10)
    assert read(host, lambda v: v.best(v.book(BID))) == 100_05
    version = read(host, lambda v: v.order(1).version)
    req = d.next_req()
    host.cancel(1, req, version)
    assert read(host, lambda v: v.level(v.book(BID), 100_05).cancel_qty) == 6
    d.seq += 1
    host.canceled(1, d.seq, 1, req)

    def closed(v):
        h = v.book(BID)
        assert v.best(h) is None and len(v.levels(h)) == 0
        assert v.order(1).lifecycle == oms_view.Lifecycle.CANCELED
    read(host, closed)


def test_view_expires_after_scope():
    host = Host()
    Driver(host).place(1, BID, 100_00)
    kept = []
    host.read(lambda v: kept.append(v))
    v = kept[0]
    assert not v.valid
    with pytest.raises(oms_view.ViewExpired):
        v.best(read(host, lambda w: w.book(BID)))
    with pytest.raises(oms_view.ViewExpired):
        v.order(1)
    # A later scope does not revive an old view.
    def use_old(w):
        assert w.valid
        with pytest.raises(oms_view.ViewExpired):
            v.halted
        return True
    assert host.read(use_old)


def test_no_writes_while_reading():
    host = Host()
    Driver(host).place(1, BID, 100_00)

    def strategy_tries_to_write(v):
        host.new_order(2, 99, BID, 99_00, 1)

    with pytest.raises(oms_view.WriteWhileReading):
        host.read(strategy_tries_to_write)
    with pytest.raises(RuntimeError):
        host.read(lambda v: host.read(lambda w: None))  # nested scope
    # The scope was closed by the exception; writes work again.
    host.new_order(2, 99, BID, 99_00, 1)
    assert read(host, lambda v: v.order(2)) is not None


def test_handles_cache_across_scopes_until_recovery():
    host = Host()
    d = Driver(host)
    d.place(1, BID, 100_00)
    h = read(host, lambda v: v.book(BID))
    d.place(2, BID, 100_01)
    assert read(host, lambda v: v.best(h)) == 100_01
    host.recover()
    with pytest.raises(oms_view.StaleHandle):
        read(host, lambda v: v.best(h))
    # Recovery marks live orders uncertain until reconciled.
    h2 = read(host, lambda v: v.book(BID))
    assert read(host, lambda v: v.uncertain(h2)) == 2
    assert read(host, lambda v: v.order(2).uncertain)


def test_engine_errors_map_to_oms_error():
    host = Host()
    with pytest.raises(oms_view.OmsError, match="UnknownOrder"):
        read(host, lambda v: v.intent(42))
    Driver(host).place(1, BID, 100_00)
    with pytest.raises(oms_view.OmsError, match="DuplicateId"):
        host.new_order(2, 1, BID, 100_00, 1)  # request 1 already used
    with pytest.raises(oms_view.OmsError, match="SequenceGap"):
        host.accepted(1, 99, 1, 1, 1, 100_00, 10)


def test_random_walk_consistency():
    """Random submits/ACKs/fills/replaces/cancels around a drifting market,
    with far prices, checked against a Python model of the confirmed book."""
    rng = random.Random(7)
    host = Host(journal_capacity=200_000, max_orders=5_000,
                max_open_qty_per_book=10**12)
    d = Driver(host)
    live = {}  # oid -> (price, leaves) for confirmed working orders
    pending_new = {}  # oid -> (req, price, qty)
    mid, oid = 100_000, 0
    exec_id = 0
    for step in range(2_000):
        mid += rng.choice((-1, 0, 0, 1))
        r = rng.random()
        if r < 0.35 or not live:
            oid += 1
            far = rng.random() < 0.05
            price = mid + rng.randint(-3_000_000, 3_000_000) if far else mid - rng.randint(0, 40)
            qty = rng.randint(1, 20)
            req = d.place(oid, BID, price, qty, accept=False)
            pending_new[oid] = (req, price, qty)
        elif r < 0.55 and pending_new:
            o = rng.choice(list(pending_new))
            req, price, qty = pending_new.pop(o)
            d.seq += 1
            host.accepted(1, d.seq, o, req, 10_000 + o, price, qty)
            live[o] = (price, qty)
        elif r < 0.70:
            o = rng.choice(list(live))
            price, leaves = live[o]
            q = rng.randint(1, leaves)
            d.seq += 1
            exec_id += 1
            host.fill(1, d.seq, o, 1, 1, 20261211, exec_id, q, price)
            if q == leaves:
                del live[o]
            else:
                live[o] = (price, leaves - q)
        elif r < 0.85:
            o = rng.choice(list(live))
            price, leaves = live[o]
            ver = read(host, lambda v: v.order(o).version)
            total = read(host, lambda v: v.order(o).total_qty)
            req = d.next_req()
            new_price = mid - rng.randint(0, 40)
            host.replace(o, req, ver, new_price, total)
            d.seq += 1
            host.replaced(1, d.seq, o, req, 10_000 + o, new_price, total)
            live[o] = (new_price, leaves)
        else:
            o = rng.choice(list(live))
            ver = read(host, lambda v: v.order(o).version)
            req = d.next_req()
            host.cancel(o, req, ver)
            d.seq += 1
            host.canceled(1, d.seq, o, req)
            del live[o]

        def check(v):
            h = v.book(BID)
            rows = v.levels(h)
            prices = rows["price"]
            assert np.all(prices[1:] > prices[:-1])
            confirmed = {}
            for price, leaves in live.values():
                confirmed[price] = confirmed.get(price, 0) + leaves
            got = {int(p): int(c) for p, c in zip(prices, rows["confirmed"]) if c}
            assert got == confirmed
            assert v.best(h) == (max(confirmed) if confirmed else None)
            expected_new = {}
            for _, price, qty in pending_new.values():
                expected_new[price] = expected_new.get(price, 0) + qty
            assert {int(p): int(n) for p, n in zip(prices, rows["new_qty"]) if n} == expected_new
            # Spot-check point queries and order IDs against the batch rows.
            for row in rows[:: max(1, len(rows) // 5)]:
                lvl = v.level(h, int(row["price"]))
                assert (lvl.confirmed, lvl.new_qty, lvl.order_count) == (
                    row["confirmed"], row["new_qty"], row["order_count"])
                ids = v.orders_at(h, int(row["price"]))
                assert len(ids) == row["order_count"]
                out = np.zeros(len(ids) + 1, dtype=np.uint64)
                n = v.orders_at_into(h, int(row["price"]), out)
                assert sorted(out[:n].tolist()) == sorted(ids.tolist())
                assert {int(i) for i in ids} <= set(range(1, oid + 1))
            buf = np.empty(len(rows) + 1, dtype=oms_view.LEVEL_DTYPE)
            assert v.levels_into(h, buf, -2**63, 2**63 - 1) == len(rows)
            assert buf[: len(rows)].tolist() == rows.tolist()
            assert v.reserved(h) == sum(l for _, l in live.values()) + sum(
                q for _, _, q in pending_new.values())
            return len(rows)

        if step % 7 == 0 or step > 1_900:
            read(host, check)


def test_levels_into_preallocated():
    host = Host()
    d = Driver(host)
    for i, p in enumerate([5, 100_00, 99_99, 99_98, 99_97, 2**62]):
        d.place(i + 1, BID, p)
    out = np.zeros(3, dtype=oms_view.LEVEL_DTYPE)

    def check(v):
        h = v.book(BID)
        full = v.levels(h)
        assert v.levels_into(h, out, 6, 100_00) == 3  # capped by len(out)
        assert out.tolist() == full[1:4].tolist()
        n = v.levels_into(h, out, 2**62, 2**63 - 1)
        assert n == 1 and out[0]["price"] == 2**62
        assert v.levels_into(h, out[:0], 0, 2**63 - 1) == 0
        assert v.levels_into(h, out, 7, 6) == 0
        with pytest.raises(TypeError):
            v.levels_into(h, np.zeros(3, dtype=np.int64), 0, 1)
        with pytest.raises(TypeError):
            v.levels_into(h, out[::2], 0, 1)  # not contiguous
        frozen = np.zeros(3, dtype=oms_view.LEVEL_DTYPE)
        frozen.flags.writeable = False
        with pytest.raises(TypeError):
            v.levels_into(h, frozen, 0, 1)
        return True

    assert read(host, check)


# ------------------------------------------------------------ pushed snapshot
H, F = oms_view.SNAP_HEADER, oms_view.SNAP_FIELDS
FIELDS = ("price", "confirmed", "new_qty", "cancel_qty", "replace_in",
          "replace_out", "uncertain", "order_count")


def expected_snapshot(v, book, depth, ahead):
    """Snapshot contents rebuilt from pulled queries."""
    h = v.book(book)
    best = None if h is None else v.best(h)
    if best is None:
        return [v.epoch, oms_view.NO_PRICE, 0, 0 if h is None else v.reserved(h),
                0 if h is None else v.uncertain(h)], []
    lo, hi = ((best - (depth - 1), best + ahead) if book.buy
              else (best - ahead, best + depth - 1))
    lo, hi = max(lo, -2**63), min(hi, 2**63 - 1)
    rows = v.levels(h, lo, hi)[:: -1 if book.buy else 1]
    flat = [int(r[f]) for r in rows for f in FIELDS]
    return [v.epoch, best, len(rows), v.reserved(h), v.uncertain(h)], flat


def check_snapshot(v, mv, snap):
    head, flat = expected_snapshot(v, snap.book, snap.depth, snap.ahead)
    assert list(mv[:H]) == head
    assert list(mv[H:H + len(flat)]) == flat


def test_snapshot_layout_and_refresh():
    host = Host()
    d = Driver(host)
    s = host.watch(BID, 3, ahead=1)
    mv = memoryview(s)
    assert (mv.format, mv.itemsize, mv.readonly) == ("q", 8, True)
    assert len(mv) == H + 4 * F
    with pytest.raises(TypeError):
        mv[0] = 1
    assert host.read(lambda v: list(mv[:H])) == [1, oms_view.NO_PRICE, 0, 0, 0]
    for i, p in enumerate([100_00, 99_99, 99_97, 50_00]):
        d.place(i + 1, BID, p)
    d.place(5, BID, 100_01, qty=4, accept=False)  # pending, ahead of best

    def check(v):
        assert mv[oms_view.SNAP_EPOCH] == v.epoch
        assert mv[oms_view.SNAP_BEST] == 100_00
        assert mv[oms_view.SNAP_COUNT] == 3  # 100_01, 100_00, 99_99 (99_98 empty)
        assert [mv[H + i * F + oms_view.LV_PRICE] for i in range(3)] == [
            100_01, 100_00, 99_99]
        assert mv[H + oms_view.LV_NEW_QTY] == 4
        assert mv[H + F + oms_view.LV_CONFIRMED] == 10
        assert mv[H + F + oms_view.LV_ORDER_COUNT] == 1
        assert mv[oms_view.SNAP_RESERVED] == 44
        check_snapshot(v, mv, s)
        return True

    assert host.read(check)
    # Snapshot-only read: no View is created.
    assert host.read(lambda: mv[oms_view.SNAP_BEST], view=False) == 100_00
    with pytest.raises(oms_view.WriteWhileReading):
        host.read(lambda v: host.watch(ASK, 1))


def test_snapshot_random_walk_both_sides():
    rng = random.Random(11)
    host = Host(journal_capacity=200_000, max_orders=5_000,
                max_open_qty_per_book=10**12)
    d = Driver(host)
    snaps = [host.watch(BID, 8), host.watch(ASK, 5, ahead=3),
             host.watch(BID, 1), host.watch(Book(strategy=9), 4)]
    views = [memoryview(s) for s in snaps]
    live = {}
    oid = 0
    mid = 0
    for step in range(1_500):
        mid += rng.choice((-1, 0, 1))
        r = rng.random()
        if r < 0.5 or not live:
            oid += 1
            book = BID if rng.random() < 0.5 else ASK
            far = rng.random() < 0.05
            off = rng.randint(0, 12)
            price = (mid - off if book.buy else mid + 100 + off)
            if far:
                price += rng.choice((-1, 1)) * rng.randint(10**6, 10**9)
            d.place(oid, book, price, rng.randint(1, 9),
                    accept=rng.random() < 0.85)
            live[oid] = True
        else:
            o = rng.choice(list(live))
            order = host.read(lambda v: v.order(o))
            if order.pending is not None or order.lifecycle != oms_view.Lifecycle.WORKING:
                continue
            req = d.next_req()
            host.cancel(o, req, order.version)
            d.seq += 1
            host.canceled(1, d.seq, o, req)
            del live[o]

        def check(v):
            for s, mv in zip(snaps, views):
                check_snapshot(v, mv, s)

        host.read(check)


def test_snapshot_extreme_prices_and_recovery():
    host = Host()
    d = Driver(host)
    low, high = -2**63 + 1, 2**63 - 2
    s_bid, s_ask = host.watch(BID, 8, ahead=4), host.watch(ASK, 8, ahead=4)
    bid, ask = memoryview(s_bid), memoryview(s_ask)
    d.place(1, BID, low)
    d.place(2, ASK, high)

    def check(v):
        assert bid[oms_view.SNAP_BEST] == low and bid[H] == low
        assert ask[oms_view.SNAP_BEST] == high and ask[H] == high
        check_snapshot(v, bid, s_bid)
        check_snapshot(v, ask, s_ask)
    host.read(check)
    host.recover()  # new engine: the snapshot looks the Book up again
    host.read(check)
    assert host.read(lambda v: bid[oms_view.SNAP_UNCERTAIN]) == 1
    host.unwatch(s_bid)
    epoch = bid[oms_view.SNAP_EPOCH]
    host.read(lambda v: None)
    assert bid[oms_view.SNAP_EPOCH] == epoch  # no longer refreshed
    assert ask[oms_view.SNAP_EPOCH] == epoch + 1
    with pytest.raises(ValueError):
        host.watch(BID, 0)
