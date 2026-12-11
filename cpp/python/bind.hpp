#pragma once
// pybind11 bindings for oms_view (docs/python-view.md). bind_views() is the
// read-only surface given to strategies; bind_testing() adds a Host with the
// C++ write path so tests and simulations can drive the engine from Python.
#include "oms_view.hpp"
#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <string>

namespace oms_view {
namespace py = pybind11;
using PyView = View<>;
using PyHost = Host<>;

inline const char *error_name(Error e) {
  static constexpr const char *names[] = {"Invalid",
                                          "UnknownOrder",
                                          "UnknownExecution",
                                          "DuplicateId",
                                          "ConflictingDuplicate",
                                          "Capacity",
                                          "StaleVersion",
                                          "SequenceGap",
                                          "PendingRequest",
                                          "RequestMismatch",
                                          "NeedsReconciliation",
                                          "RiskLimit",
                                          "Journal",
                                          "Halted",
                                          "InvalidDispatch",
                                          "CancelRequested"};
  const auto i = static_cast<std::size_t>(e);
  return i < std::size(names) ? names[i] : "Unknown";
}

inline std::string book_repr(const Book &b) {
  return "Book(strategy=" + std::to_string(b.strategy) +
         ", account=" + std::to_string(b.account) +
         ", venue=" + std::to_string(b.venue) +
         ", instrument=" + std::to_string(b.instrument) +
         ", buy=" + (b.buy ? "True" : "False") + ")";
}

inline py::class_<View<>> bind_views(py::module_ &m) {
  m.doc() = "Read-only view of the C++ strategy OMS (prices and quantities "
            "are integer units)";
  PYBIND11_NUMPY_DTYPE(LevelRow, price, confirmed, new_qty, cancel_qty,
                       replace_in, replace_out, uncertain, order_count);
  // Looked up once: building the dtype per call costs about 1 us.
  PYBIND11_CONSTINIT static py::gil_safe_call_once_and_store<py::dtype>
      level_dtype;
  level_dtype.call_once_and_store_result(
      [] { return py::dtype::of<LevelRow>(); });
  m.attr("LEVEL_DTYPE") = level_dtype.get_stored();
  PYBIND11_CONSTINIT static py::gil_safe_call_once_and_store<py::dtype>
      id_dtype;
  id_dtype.call_once_and_store_result([] { return py::dtype::of<Id>(); });
  // Identity first: numpy reuses one dtype object per builtin/registered type.
  const auto dtype_is = [](const py::array &a, const py::dtype &dt) {
    return a.dtype().is(dt) || a.dtype().equal(dt);
  };

  PYBIND11_CONSTINIT static py::gil_safe_call_once_and_store<py::object>
      oms_error;
  oms_error.call_once_and_store_result(
      [&]() { return py::object(py::exception<Error>(m, "OmsError")); });
  // Pushed snapshot layout (oms_view::snap): index constants for Python.
  m.attr("SNAP_EPOCH") = snap::epoch;
  m.attr("SNAP_BEST") = snap::best;
  m.attr("SNAP_COUNT") = snap::count;
  m.attr("SNAP_RESERVED") = snap::reserved;
  m.attr("SNAP_UNCERTAIN") = snap::uncertain;
  m.attr("SNAP_HEADER") = snap::header;
  m.attr("SNAP_FIELDS") = snap::fields;
  m.attr("LV_PRICE") = snap::price;
  m.attr("LV_CONFIRMED") = snap::confirmed;
  m.attr("LV_NEW_QTY") = snap::new_qty;
  m.attr("LV_CANCEL_QTY") = snap::cancel_qty;
  m.attr("LV_REPLACE_IN") = snap::replace_in;
  m.attr("LV_REPLACE_OUT") = snap::replace_out;
  m.attr("LV_UNCERTAIN") = snap::uncertain_orders;
  m.attr("LV_ORDER_COUNT") = snap::order_count;
  m.attr("NO_PRICE") = snap::no_price;
  py::register_exception<ViewExpired>(m, "ViewExpired", PyExc_RuntimeError);
  py::register_exception<StaleHandle>(m, "StaleHandle", PyExc_RuntimeError);
  py::register_exception<WriteWhileReading>(m, "WriteWhileReading",
                                            PyExc_RuntimeError);
  py::register_exception_translator([](std::exception_ptr p) {
    try {
      if (p)
        std::rethrow_exception(p);
    } catch (Error e) {
      py::set_error(oms_error.get_stored(), error_name(e));
    }
  });

  py::enum_<Lifecycle>(m, "Lifecycle")
      .value("PENDING_NEW", Lifecycle::PendingNew)
      .value("WORKING", Lifecycle::Working)
      .value("FILLED", Lifecycle::Filled)
      .value("CANCELED", Lifecycle::Canceled)
      .value("REJECTED", Lifecycle::Rejected)
      .value("EXPIRED", Lifecycle::Expired);
  py::enum_<RequestKind>(m, "RequestKind")
      .value("NEW", RequestKind::New)
      .value("CANCEL", RequestKind::Cancel)
      .value("REPLACE", RequestKind::Replace);
  py::enum_<RequestState>(m, "RequestState")
      .value("QUEUED", RequestState::Queued)
      .value("PENDING", RequestState::Pending)
      .value("ACCEPTED", RequestState::Accepted)
      .value("REJECTED", RequestState::Rejected)
      .value("SUPERSEDED", RequestState::Superseded)
      .value("NOT_NEEDED", RequestState::NotNeeded)
      .value("UNEXECUTABLE", RequestState::Unexecutable);
  py::enum_<IntentStatus>(m, "IntentStatus")
      .value("READY", IntentStatus::Ready)
      .value("WAITING", IntentStatus::Waiting)
      .value("RECONCILE", IntentStatus::Reconcile)
      .value("RISK_BLOCKED", IntentStatus::RiskBlocked)
      .value("REJECTED", IntentStatus::Rejected)
      .value("UNEXECUTABLE", IntentStatus::Unexecutable)
      .value("RESOLVED", IntentStatus::Resolved)
      .value("CLOSED", IntentStatus::Closed)
      .value("HALTED", IntentStatus::Halted);

  py::class_<Book>(m, "Book")
      .def(
          py::init([](std::uint64_t strategy, std::uint64_t account,
                      std::uint64_t venue, std::uint64_t instrument, bool buy) {
            return Book{strategy, account, venue, instrument, buy};
          }),
          py::kw_only(), py::arg("strategy"), py::arg("account") = 1,
          py::arg("venue") = 1, py::arg("instrument") = 1,
          py::arg("buy") = true)
      .def_readonly("strategy", &Book::strategy)
      .def_readonly("account", &Book::account)
      .def_readonly("venue", &Book::venue)
      .def_readonly("instrument", &Book::instrument)
      .def_readonly("buy", &Book::buy)
      .def("__eq__", [](const Book &a, const Book &b) { return a == b; })
      .def("__hash__",
           [](const Book &b) { return py::int_(oms::BookHash{}(b)); })
      .def("__repr__", &book_repr);

  py::class_<Snapshot, std::shared_ptr<Snapshot>>(
      m, "Snapshot", py::buffer_protocol(),
      "Read-only int64 buffer refreshed by the host at every read scope; "
      "read it through memoryview(snapshot)")
      .def_buffer([](Snapshot &s) {
        return py::buffer_info(
            const_cast<std::int64_t *>(s.data().data()), sizeof(std::int64_t),
            py::format_descriptor<std::int64_t>::format(), 1,
            {static_cast<py::ssize_t>(s.data().size())},
            {static_cast<py::ssize_t>(sizeof(std::int64_t))}, true);
      })
      .def_property_readonly("book", &Snapshot::book)
      .def_property_readonly("depth", &Snapshot::depth)
      .def_property_readonly("ahead", &Snapshot::ahead);

  py::class_<BookRef>(m, "BookHandle",
                      "Cacheable handle for one Book; stale after recovery")
      .def("__repr__", [](const BookRef &r) {
        return "<BookHandle slot=" + std::to_string(r.handle.slot.slot) +
               " engine=" + std::to_string(r.engine_id) + ">";
      });

  py::class_<oms::Summary>(m, "Level", "Quantities at one price")
      .def_property_readonly(
          "confirmed", [](const oms::Summary &s) { return s.totals.confirmed; })
      .def_property_readonly(
          "new_qty", [](const oms::Summary &s) { return s.totals.new_qty; })
      .def_property_readonly(
          "cancel_qty",
          [](const oms::Summary &s) { return s.totals.cancel_qty; })
      .def_property_readonly(
          "replace_in",
          [](const oms::Summary &s) { return s.totals.replace_in; })
      .def_property_readonly(
          "replace_out",
          [](const oms::Summary &s) { return s.totals.replace_out; })
      .def_property_readonly(
          "uncertain", [](const oms::Summary &s) { return s.totals.uncertain; })
      .def_readonly("order_count", &oms::Summary::count)
      .def("__repr__", [](const oms::Summary &s) {
        const auto &t = s.totals;
        return "Level(confirmed=" + std::to_string(t.confirmed) +
               ", new_qty=" + std::to_string(t.new_qty) +
               ", cancel_qty=" + std::to_string(t.cancel_qty) +
               ", replace_in=" + std::to_string(t.replace_in) +
               ", replace_out=" + std::to_string(t.replace_out) +
               ", uncertain=" + std::to_string(t.uncertain) +
               ", order_count=" + std::to_string(s.count) + ")";
      });

  py::class_<Request>(m, "Request")
      .def_readonly("id", &Request::id)
      .def_readonly("order_id", &Request::order_id)
      .def_readonly("kind", &Request::kind)
      .def_readonly("price", &Request::price)
      .def_readonly("total_qty", &Request::total_qty)
      .def_readonly("state", &Request::state);

  py::class_<Order>(m, "Order", "Copy of one order at the time of the read")
      .def_readonly("id", &Order::id)
      .def_readonly("book", &Order::book)
      .def_readonly("exchange_id", &Order::exchange_id)
      .def_readonly("price", &Order::price)
      .def_readonly("total_qty", &Order::total_qty)
      .def_readonly("cum_filled", &Order::cum_filled)
      .def_readonly("leaves", &Order::leaves)
      .def_readonly("lifecycle", &Order::lifecycle)
      .def_readonly("pending", &Order::pending)
      .def_readonly("uncertain", &Order::uncertain)
      .def_readonly("version", &Order::version)
      .def_property_readonly("reserved", &Order::reserved);

  py::class_<IntentView>(m, "Intent", "Latest intent of one order")
      .def_property_readonly(
          "order_id", [](const IntentView &v) { return v.intent.order_id; })
      .def_property_readonly(
          "revision", [](const IntentView &v) { return v.intent.revision; })
      .def_property_readonly(
          "request_id", [](const IntentView &v) { return v.intent.request_id; })
      .def_property_readonly(
          "desired",
          [](const IntentView &v) -> std::optional<std::pair<Price, Qty>> {
            if (!v.intent.desired)
              return {};
            return std::pair{v.intent.desired->price,
                             v.intent.desired->total_qty};
          },
          "(price, total_qty), or None for a cancel")
      .def_readonly("request_state", &IntentView::request_state)
      .def_readonly("status", &IntentView::status);

  auto view = py::class_<PyView>(
      m, "View", "Read-only engine view, valid only inside its read scope");
  view.def_property_readonly("valid", &PyView::valid)
      .def_property_readonly("epoch", &PyView::epoch)
      .def_property_readonly("halted", &PyView::halted)
      .def("book", &PyView::book, py::arg("book"),
           "BookHandle for a Book, or None before its first order")
      .def("best", &PyView::best, py::arg("handle"),
           "Best working (confirmed) price, or None")
      .def("level", &PyView::level, py::arg("handle"), py::arg("price"))
      .def(
          "levels",
          [](const PyView &v, const BookRef &r, std::optional<Price> lo,
             std::optional<Price> hi, std::size_t limit) {
            thread_local std::vector<LevelRow> rows;
            rows.clear();
            v.levels(r, lo.value_or(std::numeric_limits<Price>::min()),
                     hi.value_or(std::numeric_limits<Price>::max()),
                     [&](const LevelRow &row) {
                       rows.push_back(row);
                       return limit == 0 || rows.size() < limit;
                     });
            const auto n = static_cast<py::ssize_t>(rows.size());
            py::array out(level_dtype.get_stored(), {n},
                          {static_cast<py::ssize_t>(sizeof(LevelRow))});
            std::copy(rows.begin(), rows.end(),
                      static_cast<LevelRow *>(out.mutable_data()));
            return out;
          },
          py::arg("handle"), py::arg("lo") = py::none(),
          py::arg("hi") = py::none(), py::arg("limit") = 0,
          "Ascending levels in [lo, hi] (at most limit rows, 0 = all) as a "
          "new numpy array of LEVEL_DTYPE")
      .def(
          "levels_into",
          [=](const PyView &v, const BookRef &r, py::array &out, Price lo,
              Price hi) {
            if (!dtype_is(out, level_dtype.get_stored()) || out.ndim() != 1 ||
                !out.writeable() ||
                out.strides(0) != static_cast<py::ssize_t>(sizeof(LevelRow)))
              throw py::type_error(
                  "out must be a writable 1-D C-contiguous LEVEL_DTYPE array");
            auto *rows = static_cast<LevelRow *>(out.mutable_data());
            const auto cap = static_cast<std::size_t>(out.shape(0));
            std::size_t n = 0;
            if (cap)
              v.levels(r, lo, hi, [&](const LevelRow &row) {
                rows[n++] = row;
                return n < cap;
              });
            return n;
          },
          py::arg("handle"), py::arg("out"), py::arg("lo"), py::arg("hi"),
          "Fills a preallocated LEVEL_DTYPE array with ascending levels in "
          "[lo, hi] (at most len(out)); returns the row count. No allocation.")
      .def(
          "orders_at",
          [](const PyView &v, const BookRef &r, Price p) {
            thread_local std::vector<Id> ids;
            ids.clear();
            v.orders_at(r, p, [&](Id id) {
              ids.push_back(id);
              return true;
            });
            return py::array_t<Id>(static_cast<py::ssize_t>(ids.size()),
                                   ids.data());
          },
          py::arg("handle"), py::arg("price"),
          "Order IDs at one price as numpy uint64 (unspecified order)")
      .def(
          "orders_at_into",
          [=](const PyView &v, const BookRef &r, Price p, py::array &out) {
            if (!dtype_is(out, id_dtype.get_stored()) || out.ndim() != 1 ||
                !out.writeable() ||
                out.strides(0) != static_cast<py::ssize_t>(sizeof(Id)))
              throw py::type_error(
                  "out must be a writable 1-D C-contiguous uint64 array");
            auto *ids = static_cast<Id *>(out.mutable_data());
            const auto cap = static_cast<std::size_t>(out.shape(0));
            std::size_t n = 0;
            if (cap)
              v.orders_at(r, p, [&](Id id) {
                ids[n++] = id;
                return n < cap;
              });
            return n;
          },
          py::arg("handle"), py::arg("price"), py::arg("out"),
          "Fills a preallocated uint64 array with order IDs at one price (at "
          "most len(out)); returns the count. No allocation.")
      .def("reserved", &PyView::reserved, py::arg("handle"))
      .def("uncertain", &PyView::uncertain, py::arg("handle"))
      .def("order", &PyView::order, py::arg("order_id"))
      .def("request", &PyView::request, py::arg("request_id"))
      .def("intent", &PyView::intent, py::arg("order_id"))
      .def("last_sequence", &PyView::last_sequence, py::arg("source"));
  return view;
}

// Write path for tests and simulations. Strategies only receive View.
inline void bind_testing(py::module_ &parent) {
  auto m = parent.def_submodule(
      "testing", "C++ write path for tests/simulation; not for strategies");
  py::class_<Outcome>(m, "Outcome")
      .def_readonly("order_id", &Outcome::order_id)
      .def_readonly("version", &Outcome::version)
      .def_readonly("intent_revision", &Outcome::intent_revision)
      .def_readonly("duplicate", &Outcome::duplicate)
      .def_property_readonly("has_outbound", [](const Outcome &o) {
        return o.outbound.has_value();
      });
  auto report = [](PyHost &h, Id source, Id seq, Id order_id, ReportKind k) {
    return h.on_report(Report{source, seq, order_id, std::move(k)});
  };
  py::class_<PyHost>(m, "Host")
      .def(py::init([](std::size_t journal_capacity, std::size_t max_orders,
                       Qty max_order_qty, Qty max_open_qty_per_book) {
             Limits l;
             l.max_orders = max_orders;
             l.max_order_qty = max_order_qty;
             l.max_open_qty_per_book = max_open_qty_per_book;
             return std::make_unique<PyHost>(journal_capacity, l);
           }),
           py::kw_only(), py::arg("journal_capacity") = 100'000,
           py::arg("max_orders") = 10'000, py::arg("max_order_qty") = 1'000'000,
           py::arg("max_open_qty_per_book") = 10'000'000)
      .def(
          "read",
          [](PyHost &h, const py::function &f, bool view) {
            if (view)
              return h.read([&](PyView &v) { return f(v); });
            // Snapshot-only reader: callback() without creating a View.
            return h.read([&](PyView &) {
              auto r = py::reinterpret_steal<py::object>(
                  PyObject_CallNoArgs(f.ptr()));
              if (!r)
                throw py::error_already_set();
              return r;
            });
          },
          py::arg("callback"), py::arg("view") = true,
          "Calls callback(view), or callback() with view=False, inside a read "
          "scope after refreshing watched snapshots")
      .def("watch", &PyHost::watch, py::arg("book"), py::arg("depth"),
           py::arg("ahead") = 0,
           "Snapshot of a Book refreshed at every read scope")
      .def("unwatch", &PyHost::unwatch, py::arg("snapshot"))
      .def(
          "new_order",
          [](PyHost &h, Id order_id, Id request_id, const Book &b, Price p,
             Qty q) { return h.apply(New{order_id, request_id, b, p, q}); },
          py::arg("order_id"), py::arg("request_id"), py::arg("book"),
          py::arg("price"), py::arg("qty"))
      .def(
          "cancel",
          [](PyHost &h, Id order_id, Id request_id, Id version) {
            return h.apply(Cancel{order_id, request_id, version});
          },
          py::arg("order_id"), py::arg("request_id"),
          py::arg("expected_version"))
      .def(
          "replace",
          [](PyHost &h, Id order_id, Id request_id, Id version, Price p,
             Qty q) {
            return h.apply(Replace{order_id, request_id, version, p, q});
          },
          py::arg("order_id"), py::arg("request_id"),
          py::arg("expected_version"), py::arg("price"), py::arg("qty"))
      .def(
          "accepted",
          [=](PyHost &h, Id source, Id seq, Id order_id, Id request_id,
              Id exchange_id, Price p, Qty q) {
            return report(h, source, seq, order_id,
                          Accepted{request_id, exchange_id, p, q});
          },
          py::arg("source"), py::arg("sequence"), py::arg("order_id"),
          py::arg("request_id"), py::arg("exchange_id"), py::arg("price"),
          py::arg("qty"))
      .def(
          "replaced",
          [=](PyHost &h, Id source, Id seq, Id order_id, Id request_id,
              Id exchange_id, Price p, Qty q) {
            return report(h, source, seq, order_id,
                          Replaced{request_id, exchange_id, p, q});
          },
          py::arg("source"), py::arg("sequence"), py::arg("order_id"),
          py::arg("request_id"), py::arg("exchange_id"), py::arg("price"),
          py::arg("qty"))
      .def(
          "fill",
          [=](PyHost &h, Id source, Id seq, Id order_id, Id venue, Id account,
              Id day, Id execution_id, Qty q, Price p) {
            return report(h, source, seq, order_id,
                          Fill{{venue, account, day, execution_id}, q, p});
          },
          py::arg("source"), py::arg("sequence"), py::arg("order_id"),
          py::arg("venue"), py::arg("account"), py::arg("trading_day"),
          py::arg("execution_id"), py::arg("qty"), py::arg("price"))
      .def(
          "canceled",
          [=](PyHost &h, Id source, Id seq, Id order_id,
              std::optional<Id> request_id) {
            return report(h, source, seq, order_id, Canceled{request_id});
          },
          py::arg("source"), py::arg("sequence"), py::arg("order_id"),
          py::arg("request_id") = py::none())
      .def(
          "rejected",
          [=](PyHost &h, Id source, Id seq, Id order_id, Id request_id) {
            return report(h, source, seq, order_id, Rejected{request_id});
          },
          py::arg("source"), py::arg("sequence"), py::arg("order_id"),
          py::arg("request_id"))
      .def("dispatch_next_order", &PyHost::dispatch_next_order)
      .def("hold_for_recovery", &PyHost::hold_for_recovery)
      .def("recover", &PyHost::recover);
}
} // namespace oms_view
