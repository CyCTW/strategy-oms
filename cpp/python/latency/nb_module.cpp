// nanobind module for the latency study: the same View queries and Fixture
// as pb_module.cpp, bound with nanobind.
#include "buffer.hpp"
#include "fixture.hpp"
#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>

namespace nb = nanobind;
using namespace oms_latency;

NB_MODULE(oms_lat_nb, m) {
  nb::exception<ViewExpired>(m, "ViewExpired", PyExc_RuntimeError);
  nb::exception<StaleHandle>(m, "StaleHandle", PyExc_RuntimeError);
  nb::class_<BookRef>(m, "BookHandle");
  nb::class_<View<>>(m, "View")
      .def_prop_ro("valid", &View<>::valid)
      .def("best", &View<>::best)
      .def("level_t",
           [](const View<> &v, const BookRef &h, Price p) -> nb::object {
             const auto s = v.level(h, p);
             if (!s)
               return nb::none();
             const auto &t = s->totals;
             return nb::make_tuple(t.confirmed, t.new_qty, t.cancel_qty,
                                   t.replace_in, t.replace_out, t.uncertain,
                                   s->count);
           })
      .def("levels_flat_into",
           [](const View<> &v, const BookRef &h, nb::handle out, Price lo,
              Price hi) {
             I64Buffer b(out.ptr());
             if (!b.ok())
               throw nb::python_error();
             return levels_flat(v, h, lo, hi, b.data(), b.size() / 2);
           })
      .def("levels_pairs",
           [](const View<> &v, const BookRef &h, Price lo, Price hi) {
             std::array<std::int64_t, 2 * 64> buf;
             const auto n = levels_flat(v, h, lo, hi, buf.data(), 64);
             PyObject *t = PyTuple_New(Py_ssize_t(n));
             for (std::size_t i = 0; i < n; ++i)
               PyTuple_SET_ITEM(
                   t, Py_ssize_t(i),
                   nb::make_tuple(buf[2 * i], buf[2 * i + 1]).release().ptr());
             return nb::steal<nb::tuple>(t);
           });

  nb::class_<Fixture>(m, "Fixture")
      .def(nb::init<std::size_t, std::size_t, std::size_t>(),
           nb::arg("width") = 32, nb::arg("ticks") = 100'000,
           nb::arg("depth") = 0)
      .def_prop_ro("handle", &Fixture::handle)
      .def("step", &Fixture::step)
      .def(
          "read",
          [](Fixture &f, nb::callable cb) {
            return f.read([&](View<> &v) { return cb(v); });
          },
          nb::arg("callback"))
      .def(
          "run",
          [](Fixture &f, std::size_t n, nb::object cb) {
            if (cb.is_none()) {
              for (std::size_t i = 0; i < n; ++i) {
                f.step();
                f.read([](View<> &) {});
              }
              return;
            }
            for (std::size_t i = 0; i < n; ++i) {
              f.step();
              f.read([&](View<> &v) { cb(v); });
            }
          },
          nb::arg("n"), nb::arg("callback").none());
}
