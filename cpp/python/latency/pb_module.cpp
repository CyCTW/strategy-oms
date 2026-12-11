// pybind11 module for the latency study: the production View bindings
// (bind_views) plus candidate variants and the shared Fixture.
#include "bind.hpp"
#include "buffer.hpp"
#include "fixture.hpp"

namespace py = pybind11;
using namespace oms_latency;

PYBIND11_MODULE(oms_lat_pb, m) {
  auto view = oms_view::bind_views(m);
  // Same as best but registered without argument names/docstring.
  view.def("best_bare", &View<>::best);
  view.def("level_t",
           [](const View<> &v, const BookRef &h, Price p) -> py::object {
             const auto s = v.level(h, p);
             if (!s)
               return py::none();
             const auto &t = s->totals;
             return py::make_tuple(t.confirmed, t.new_qty, t.cancel_qty,
                                   t.replace_in, t.replace_out, t.uncertain,
                                   s->count);
           });
  view.def("levels_flat_into", [](const View<> &v, const BookRef &h,
                                  py::handle out, Price lo, Price hi) {
    I64Buffer b(out.ptr());
    if (!b.ok())
      throw py::error_already_set();
    return levels_flat(v, h, lo, hi, b.data(), b.size() / 2);
  });
  view.def("levels_pairs",
           [](const View<> &v, const BookRef &h, Price lo, Price hi) {
             std::array<std::int64_t, 2 * 64> buf;
             const auto n = levels_flat(v, h, lo, hi, buf.data(), 64);
             py::tuple t(n);
             for (std::size_t i = 0; i < n; ++i)
               t[i] = py::make_tuple(buf[2 * i], buf[2 * i + 1]);
             return t;
           });

  py::class_<Fixture>(m, "Fixture")
      .def(py::init<std::size_t, std::size_t, std::size_t, std::size_t,
                    std::size_t>(),
           py::arg("width") = 32, py::arg("ticks") = 100'000,
           py::arg("depth") = 0, py::arg("per_level") = 1, py::arg("far") = 0)
      .def_property_readonly("handle", &Fixture::handle)
      .def_property_readonly("book", &Fixture::book)
      // memoryview over the production Snapshot binding (buffer protocol);
      // the memoryview keeps the Snapshot alive.
      .def_property_readonly("snapshot",
                             [](Fixture &f) {
                               if (!f.snapshot())
                                 throw py::value_error("depth=0: no snapshot");
                               return py::memoryview(py::cast(f.snapshot()));
                             })
      .def_property_readonly(
          "address",
          [](Fixture &f) { return reinterpret_cast<std::uintptr_t>(&f); })
      .def("step", &Fixture::step)
      .def(
          "read",
          [](Fixture &f, const py::function &cb) {
            return f.read([&](View<> &v) { return cb(v); });
          },
          py::arg("callback"))
      // C++-driven loop: n x (step, read scope, callback(view)).
      // callback=None measures the C++ side alone. args=True passes the
      // snapshot contents as a tuple of ints instead of a View; noview=True
      // calls callback() (snapshot readers).
      .def(
          "run",
          [](Fixture &f, std::size_t n, py::object cb, bool args, bool noview) {
            if (cb.is_none()) {
              for (std::size_t i = 0; i < n; ++i) {
                f.step();
                f.read([](View<> &) {});
              }
              return;
            }
            const auto fn = cb.ptr();
            for (std::size_t i = 0; i < n; ++i) {
              f.step();
              f.read([&](View<> &v) {
                py::object r;
                if (noview)
                  r = py::reinterpret_steal<py::object>(
                      PyObject_CallNoArgs(fn));
                else if (args) {
                  const auto &d = f.snapshot()->data();
                  const auto k =
                      snap::header + snap::fields * std::size_t(d[snap::count]);
                  py::tuple t(k);
                  for (std::size_t j = 0; j < k; ++j)
                    t[j] = py::int_(d[j]);
                  r = py::reinterpret_steal<py::object>(
                      PyObject_CallOneArg(fn, t.ptr()));
                } else
                  r = py::reinterpret_steal<py::object>(
                      PyObject_CallOneArg(fn, py::cast(v).ptr()));
                if (!r)
                  throw py::error_already_set();
              });
            }
          },
          py::arg("n"), py::arg("callback"), py::arg("args") = false,
          py::arg("noview") = false);
}
