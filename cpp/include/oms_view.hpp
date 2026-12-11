#pragma once
#include "aligned_engine.hpp"
#include "slide_locator.hpp"
#include <memory>
#include <stdexcept>
#include <vector>

// Read-only access to a single-writer aligned_oms::Engine for code that must
// never mutate it (Python strategy logic, see docs/python-view.md).
//
// The Host owns the Engine and is its only writer. Readers get a View only
// inside Host::read, i.e. between two writes on the host's thread. A View used
// after its read scope, a handle from an Engine that has since been recovered,
// or a write attempted while a View is open all throw instead of touching a
// state that is changing. Not thread-safe: reads and writes share one thread.
namespace oms_view {
using namespace aligned_oms;
using DefaultLocator = oms::SlideLocator<128>;

struct ViewExpired : std::logic_error {
  using std::logic_error::logic_error;
};
struct StaleHandle : std::logic_error {
  using std::logic_error::logic_error;
};
struct WriteWhileReading : std::logic_error {
  using std::logic_error::logic_error;
};

// Shared by a Host and its Views, so a View that outlives its Host (or its
// read scope) fails a check instead of dereferencing the Engine.
struct Gate {
  bool open{}, alive{true};
  std::uint64_t epoch{}, engine_id{1};
};

// BookHandle tagged with the Engine instance it came from; recover() replaces
// the Engine and makes older handles stale.
struct BookRef {
  oms::BookHandle handle;
  std::uint64_t engine_id{};
};

// One price level as a flat record (numpy structured array row in Python).
struct LevelRow {
  Price price;
  Qty confirmed, new_qty, cancel_qty, replace_in, replace_out, uncertain;
  std::uint64_t order_count;
};

template <class Locator = DefaultLocator> class View {
  using E = Engine<Locator>;
  const E *engine_;
  std::shared_ptr<const Gate> gate_;
  std::uint64_t epoch_;

  const E &e() const {
    if (!valid())
      throw ViewExpired("view used outside its read scope");
    return *engine_;
  }
  oms::BookHandle h(const BookRef &r) const {
    e();
    if (r.engine_id != gate_->engine_id)
      throw StaleHandle("book handle from a replaced engine");
    return r.handle;
  }

public:
  View(const E *engine, std::shared_ptr<const Gate> gate)
      : engine_(engine), gate_(std::move(gate)), epoch_(gate_->epoch) {}
  bool valid() const noexcept {
    return gate_->alive && gate_->open && gate_->epoch == epoch_;
  }
  std::uint64_t epoch() const noexcept { return epoch_; }

  std::optional<BookRef> book(const Book &b) const {
    const auto x = e().index().book_handle(b);
    if (!x)
      return {};
    return BookRef{*x, gate_->engine_id};
  }
  std::optional<Price> best(const BookRef &r) const {
    return e().index().best(h(r));
  }
  std::optional<oms::Summary> level(const BookRef &r, Price p) const {
    return e().index().summary(h(r), p);
  }
  // Ascending prices in [lo, hi]; f(const LevelRow &) returns false to stop.
  template <class F>
  void levels(const BookRef &r, Price lo, Price hi, F &&f) const {
    const auto bh = h(r);
    e().index().range(bh, lo, hi, [&](Price p, const oms::Summary &s) {
      const auto &t = s.totals;
      return f(LevelRow{p, t.confirmed, t.new_qty, t.cancel_qty, t.replace_in,
                        t.replace_out, t.uncertain, s.count});
    });
  }
  // Order IDs at one price (unspecified order); f(Id) returns false to stop.
  template <class F> void orders_at(const BookRef &r, Price p, F &&f) const {
    const auto bh = h(r);
    e().index().orders_at(bh, p, std::forward<F>(f));
  }
  Qty reserved(const BookRef &r) const { return e().index().reserved(h(r)); }
  Qty uncertain(const BookRef &r) const { return e().index().uncertain(h(r)); }
  // Copies: nothing returned refers into the Engine.
  std::optional<Order> order(Id id) const {
    const auto *o = e().order(id);
    return o ? std::optional(*o) : std::nullopt;
  }
  std::optional<Request> request(Id id) const {
    const auto *r = e().request(id);
    return r ? std::optional(*r) : std::nullopt;
  }
  IntentView intent(Id id) const { return e().intent(id); }
  bool halted() const { return e().halted(); }
  Id last_sequence(Id source) const { return e().last_sequence(source); }
};

template <class Locator = DefaultLocator> class Host {
  using E = Engine<Locator>;
  std::size_t capacity_;
  Limits limits_;
  std::unique_ptr<E> engine_;
  std::shared_ptr<Gate> gate_ = std::make_shared<Gate>();

  E &writable() {
    if (gate_->open)
      throw WriteWhileReading("engine write inside a read scope");
    return *engine_;
  }

public:
  explicit Host(std::size_t journal_capacity = 100'000, Limits limits = {})
      : capacity_(journal_capacity), limits_(limits),
        engine_(std::make_unique<E>(journal_capacity, limits)) {}
  ~Host() {
    gate_->alive = false;
    gate_->open = false;
  }
  Host(const Host &) = delete;
  Host &operator=(const Host &) = delete;

  // Writes: C++ only.
  Outcome apply(const Event &ev) { return writable().apply(ev); }
  Outcome on_report(const Report &r) { return writable().on_report(r); }
  std::optional<Outcome> dispatch_next_order() {
    return writable().dispatch_next_order();
  }
  void hold_for_recovery() { writable().hold_for_recovery(); }
  // Rebuilds the Engine from its journal; handles from before become stale.
  void recover() {
    auto next = E::recover(writable().journal(), capacity_, limits_);
    engine_ = std::move(next);
    ++gate_->engine_id;
  }
  const E &engine() const { return *engine_; }

  // Opens a read scope, passes a View to f, closes the scope on return or
  // exception. Writes inside f throw WriteWhileReading.
  template <class F> decltype(auto) read(F &&f) {
    if (gate_->open)
      throw std::logic_error("nested read scope");
    gate_->open = true;
    ++gate_->epoch;
    struct Close {
      Gate &g;
      ~Close() { g.open = false; }
    } close{*gate_};
    View<Locator> v(engine_.get(), gate_);
    return std::forward<F>(f)(v);
  }
};
} // namespace oms_view
