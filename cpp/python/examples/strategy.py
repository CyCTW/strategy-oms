"""Example read-only strategy for embed_host (docs/python-latency.md).

on_tick() reads the pushed snapshot (no call into C++); on_update(view)
shows the pull API for anything the snapshot does not hold.
"""
from oms_view import (LV_CONFIRMED, LV_NEW_QTY, LV_PRICE, NO_PRICE,
                      SNAP_BEST, SNAP_COUNT, SNAP_FIELDS, SNAP_HEADER,
                      SNAP_RESERVED)


class Strategy:
    def __init__(self, snapshot):
        self.snap = memoryview(snapshot)  # refreshed by the host every scope
        self.book = snapshot.book
        self.handle = None

    def on_tick(self):
        s = self.snap
        best = s[SNAP_BEST]
        levels = " ".join(
            f"{s[o + LV_PRICE]}:{s[o + LV_CONFIRMED]}+{s[o + LV_NEW_QTY]}"
            for o in range(SNAP_HEADER, SNAP_HEADER + SNAP_FIELDS * s[SNAP_COUNT],
                           SNAP_FIELDS))
        print(f"best={None if best == NO_PRICE else best} "
              f"reserved={s[SNAP_RESERVED]} top=[{levels}]")

    def on_update(self, view):
        if self.handle is None:
            self.handle = view.book(self.book)
        rows = view.levels(self.handle)
        print(f"pull: {len(rows)} levels, lowest={rows['price'][0]}, "
              f"orders at best={len(view.orders_at(self.handle, view.best(self.handle)))}")

    def finish(self):
        print("done")
