#pragma once
// Shared fixture for the Python access latency study (docs/python-latency.md).
// Every binding under test (pybind11, nanobind, raw CPython API, ctypes) wraps
// this same C++ OMS so only the Python access path differs.
//
// Book: `width` consecutive bid levels (10 lots each) plus two far bids far
// below the market (1 and 10,000; the cluster starts at 100,000).
// Tick: the lowest near order is replaced to one tick above the best and
// ACKed (two engine writes), so the best price and the window move every tick.
#include "oms_view.hpp"
#include <array>
#include <deque>
#include <limits>

namespace oms_latency {
using namespace oms_view;

// Pushed-snapshot variants use the production oms_view::Snapshot
// (Host::watch, refreshed by Host::read) with `depth` levels; pull variants
// construct the fixture with depth 0 so they do not pay for the refresh.
constexpr std::int64_t no_price = snap::no_price;

inline Limits limits(std::size_t ticks) {
  Limits l;
  l.max_requests = 2 * ticks + 1'000;
  l.max_reports = 2 * ticks + 1'000;
  return l;
}

class Fixture {
  Host<> host_;
  Book book_{1, 1, 1, 2330, true};
  std::deque<Id> near_; // order IDs by ascending price
  Price top_{};
  Id next_order_{1}, next_request_{1}, seq_{};
  std::optional<BookRef> ref_;
  const View<> *current_{}; // set inside read() for the ctypes path
  std::shared_ptr<Snapshot> snapshot_;

  Id place(Price p) {
    const auto id = next_order_++, req = next_request_++;
    host_.apply(New{id, req, book_, p, 10});
    host_.on_report({1, ++seq_, id, Accepted{req, 1000 + id, p, 10}});
    return id;
  }

public:
  explicit Fixture(std::size_t width = 32, std::size_t ticks = 100'000,
                   std::size_t depth = 0)
      : host_(4 * ticks + 1'000, limits(ticks)) {
    for (std::size_t i = 0; i < width; ++i)
      near_.push_back(place(100'000 + Price(i)));
    top_ = 100'000 + Price(width) - 1;
    place(1);
    place(10'000); // far refill bids well below the market
    if (depth)
      snapshot_ = host_.watch(book_, depth);
    host_.read([&](View<> &v) { ref_ = v.book(book_); });
  }
  // Production snapshot (null when constructed with depth 0).
  const std::shared_ptr<Snapshot> &snapshot() const { return snapshot_; }
  Host<> &host() { return host_; }
  const Book &book() const { return book_; }
  BookRef handle() const { return *ref_; }
  const View<> *current() const { return current_; }

  void step() {
    const auto id = near_.front();
    near_.pop_front();
    const auto req = next_request_++;
    const auto version = host_.engine().order(id)->version;
    host_.apply(Replace{id, req, version, ++top_, 10});
    host_.on_report({1, ++seq_, id, Replaced{req, 1000 + id, top_, 10}});
    near_.push_back(id);
  }

  // Opens a read scope (Host::read refreshes the snapshot, if any) and calls
  // f(v).
  template <class F> decltype(auto) read(F &&f) {
    return host_.read([&](View<> &v) -> decltype(auto) {
      struct Reset {
        const View<> *&p;
        ~Reset() { p = nullptr; }
      } reset{current_};
      current_ = &v;
      return std::forward<F>(f)(v);
    });
  }
};

// Single-level flat copies used by the "flat buffer" variants: writes
// (price, confirmed) pairs for levels in [lo, hi], best (highest) first.
inline std::size_t levels_flat(const View<> &v, const BookRef &h, Price lo,
                               Price hi, std::int64_t *out, std::size_t cap) {
  thread_local std::vector<LevelRow> rows;
  rows.clear();
  v.levels(h, lo, hi, [&](const LevelRow &r) {
    rows.push_back(r);
    return true;
  });
  std::size_t n = 0;
  for (auto it = rows.rbegin(); it != rows.rend() && n < cap; ++it, ++n) {
    out[2 * n] = it->price;
    out[2 * n + 1] = std::int64_t(it->confirmed);
  }
  return n;
}
} // namespace oms_latency
