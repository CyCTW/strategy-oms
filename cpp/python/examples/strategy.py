"""Example read-only strategy for embed_host: prints the book after each write."""
from oms_view import Book


class Strategy:
    def __init__(self):
        self.book = Book(strategy=1, instrument=2330, buy=True)
        self.handle = None  # cached BookHandle

    def on_update(self, view, event):
        if self.handle is None:
            self.handle = view.book(self.book)
            if self.handle is None:
                return
        best = view.best(self.handle)
        # Three best bids: levels are ascending, so take the tail.
        top = view.levels(self.handle, lo=None if best is None else best - 2,
                          hi=best)
        shown = " ".join(f"{p}:{c}+{n}" for p, c, n in
                         zip(top["price"][::-1], top["confirmed"][::-1],
                             top["new_qty"][::-1]))
        print(f"{event:9} best={best} reserved={view.reserved(self.handle)} "
              f"top=[{shown}]")

    def finish(self):
        print("done")
