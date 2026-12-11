// Hand-written CPython extension for the latency study: the same queries as
// the pybind11/nanobind modules with METH_O / METH_FASTCALL entry points and
// no binding library, plus extern "C" functions for the ctypes variant.
#define PY_SSIZE_T_CLEAN
#include "buffer.hpp"
#include "fixture.hpp"
#include <new>

using namespace oms_latency;
// Static type objects are filled field by field in PyInit_oms_lat_c.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

namespace {
// METH_FASTCALL entry points are stored as PyCFunction (CPython idiom); the
// void(*)() hop keeps GCC's -Wcast-function-type quiet.
template <class F> PyCFunction fastcall(F *f) {
  return reinterpret_cast<PyCFunction>(reinterpret_cast<void (*)()>(f));
}

PyObject *ViewExpiredError, *StaleHandleError;

// Converts a C++ exception in flight into a Python exception; returns null.
PyObject *raise_current() {
  try {
    throw;
  } catch (const ViewExpired &e) {
    PyErr_SetString(ViewExpiredError, e.what());
  } catch (const StaleHandle &e) {
    PyErr_SetString(StaleHandleError, e.what());
  } catch (const std::exception &e) {
    PyErr_SetString(PyExc_RuntimeError, e.what());
  } catch (...) {
    PyErr_SetString(PyExc_RuntimeError, "C++ exception");
  }
  return nullptr;
}

struct HandleObject {
  PyObject_HEAD BookRef ref;
};
PyTypeObject HandleType = {PyVarObject_HEAD_INIT(nullptr, 0)};

struct ViewObject {
  PyObject_HEAD View<> view;
};
PyTypeObject ViewType = {PyVarObject_HEAD_INIT(nullptr, 0)};

struct FixtureObject {
  PyObject_HEAD Fixture *fixture;
};
PyTypeObject FixtureType = {PyVarObject_HEAD_INIT(nullptr, 0)};

PyObject *new_view(const View<> &v) {
  auto *o = PyObject_New(ViewObject, &ViewType);
  if (o)
    new (&o->view) View<>(v);
  return reinterpret_cast<PyObject *>(o);
}
void view_dealloc(PyObject *self) {
  reinterpret_cast<ViewObject *>(self)->view.~View<>();
  PyObject_Free(self);
}

bool get_handle(PyObject *o, BookRef &out) {
  if (Py_TYPE(o) != &HandleType) {
    PyErr_SetString(PyExc_TypeError, "expected BookHandle");
    return false;
  }
  out = reinterpret_cast<HandleObject *>(o)->ref;
  return true;
}
bool get_price(PyObject *o, Price &out) {
  out = PyLong_AsLongLong(o);
  return !(out == -1 && PyErr_Occurred());
}
const View<> &self_view(PyObject *self) {
  return reinterpret_cast<ViewObject *>(self)->view;
}

PyObject *view_best(PyObject *self, PyObject *arg) {
  BookRef h;
  if (!get_handle(arg, h))
    return nullptr;
  try {
    const auto b = self_view(self).best(h);
    if (!b)
      Py_RETURN_NONE;
    return PyLong_FromLongLong(*b);
  } catch (...) {
    return raise_current();
  }
}

PyObject *view_level_t(PyObject *self, PyObject *const *args, Py_ssize_t n) {
  BookRef h;
  Price p;
  if (n != 2) {
    PyErr_SetString(PyExc_TypeError, "level_t(handle, price)");
    return nullptr;
  }
  if (!get_handle(args[0], h) || !get_price(args[1], p))
    return nullptr;
  try {
    const auto s = self_view(self).level(h, p);
    if (!s)
      Py_RETURN_NONE;
    const auto &t = s->totals;
    return Py_BuildValue("(KKKKKKn)", t.confirmed, t.new_qty, t.cancel_qty,
                         t.replace_in, t.replace_out, t.uncertain,
                         Py_ssize_t(s->count));
  } catch (...) {
    return raise_current();
  }
}

PyObject *view_levels_flat_into(PyObject *self, PyObject *const *args,
                                Py_ssize_t n) {
  BookRef h;
  Price lo, hi;
  if (n != 4) {
    PyErr_SetString(PyExc_TypeError, "levels_flat_into(handle, out, lo, hi)");
    return nullptr;
  }
  if (!get_handle(args[0], h) || !get_price(args[2], lo) ||
      !get_price(args[3], hi))
    return nullptr;
  I64Buffer b(args[1]);
  if (!b.ok())
    return nullptr;
  try {
    return PyLong_FromSize_t(
        levels_flat(self_view(self), h, lo, hi, b.data(), b.size() / 2));
  } catch (...) {
    return raise_current();
  }
}

PyObject *view_levels_pairs(PyObject *self, PyObject *const *args,
                            Py_ssize_t n) {
  BookRef h;
  Price lo, hi;
  if (n != 3) {
    PyErr_SetString(PyExc_TypeError, "levels_pairs(handle, lo, hi)");
    return nullptr;
  }
  if (!get_handle(args[0], h) || !get_price(args[1], lo) ||
      !get_price(args[2], hi))
    return nullptr;
  std::array<std::int64_t, 2 * 64> buf;
  std::size_t k;
  try {
    k = levels_flat(self_view(self), h, lo, hi, buf.data(), 64);
  } catch (...) {
    return raise_current();
  }
  PyObject *t = PyTuple_New(Py_ssize_t(k));
  if (!t)
    return nullptr;
  for (std::size_t i = 0; i < k; ++i) {
    PyObject *pair = Py_BuildValue("(LL)", buf[2 * i], buf[2 * i + 1]);
    if (!pair) {
      Py_DECREF(t);
      return nullptr;
    }
    PyTuple_SET_ITEM(t, Py_ssize_t(i), pair);
  }
  return t;
}

PyObject *view_valid(PyObject *self, void *) {
  return PyBool_FromLong(self_view(self).valid());
}

PyMethodDef view_methods[] = {
    {"best", view_best, METH_O, nullptr},
    {"level_t", fastcall(view_level_t), METH_FASTCALL, nullptr},
    {"levels_flat_into", fastcall(view_levels_flat_into), METH_FASTCALL,
     nullptr},
    {"levels_pairs", fastcall(view_levels_pairs), METH_FASTCALL, nullptr},
    {nullptr, nullptr, 0, nullptr}};
PyGetSetDef view_getset[] = {{"valid", view_valid, nullptr, nullptr, nullptr},
                             {nullptr, nullptr, nullptr, nullptr, nullptr}};

// ---------------------------------------------------------------- Fixture
Fixture &fx(PyObject *self) {
  return *reinterpret_cast<FixtureObject *>(self)->fixture;
}

int fixture_init(PyObject *self, PyObject *args, PyObject *kw) {
  static const char *names[] = {"width", "ticks", "depth", nullptr};
  Py_ssize_t width = 32, ticks = 100'000, depth = 0;
  if (!PyArg_ParseTupleAndKeywords(args, kw, "|nnn", const_cast<char **>(names),
                                   &width, &ticks, &depth))
    return -1;
  try {
    auto *o = reinterpret_cast<FixtureObject *>(self);
    delete o->fixture;
    o->fixture =
        new Fixture(std::size_t(width), std::size_t(ticks), std::size_t(depth));
  } catch (...) {
    raise_current();
    return -1;
  }
  return 0;
}
void fixture_dealloc(PyObject *self) {
  delete reinterpret_cast<FixtureObject *>(self)->fixture;
  Py_TYPE(self)->tp_free(self);
}

// Calls cb(view) inside f.read(); false with a Python error set on failure.
bool call_with_view(Fixture &f, PyObject *cb, PyObject **result) {
  bool ok = false;
  f.read([&](View<> &v) {
    PyObject *pv = new_view(v);
    if (!pv)
      return;
    *result = PyObject_CallOneArg(cb, pv);
    Py_DECREF(pv);
    ok = *result != nullptr;
  });
  return ok;
}

PyObject *fixture_step(PyObject *self, PyObject *) {
  try {
    fx(self).step();
  } catch (...) {
    return raise_current();
  }
  Py_RETURN_NONE;
}

PyObject *fixture_read(PyObject *self, PyObject *cb) {
  PyObject *result = nullptr;
  try {
    call_with_view(fx(self), cb, &result);
  } catch (...) {
    Py_XDECREF(result);
    return raise_current();
  }
  return result;
}

// run(n, callback, noview=False): C++ loop of step + read scope +
// callback(view), or callback() with noview (snapshot readers need no View).
PyObject *fixture_run(PyObject *self, PyObject *const *args, Py_ssize_t n) {
  if (n < 2 || n > 3) {
    PyErr_SetString(PyExc_TypeError, "run(n, callback, noview=False)");
    return nullptr;
  }
  const bool noview = n == 3 && PyObject_IsTrue(args[2]);
  const auto count = PyLong_AsSize_t(args[0]);
  if (count == size_t(-1) && PyErr_Occurred())
    return nullptr;
  PyObject *cb = args[1];
  auto &f = fx(self);
  try {
    for (std::size_t i = 0; i < count; ++i) {
      f.step();
      if (cb == Py_None) {
        f.read([](View<> &) {});
        continue;
      }
      PyObject *r = nullptr;
      if (noview) {
        f.read([&](View<> &) { r = PyObject_CallNoArgs(cb); });
        if (!r)
          return nullptr;
      } else if (!call_with_view(f, cb, &r))
        return nullptr;
      Py_DECREF(r);
    }
  } catch (...) {
    return raise_current();
  }
  Py_RETURN_NONE;
}

PyObject *fixture_handle(PyObject *self, void *) {
  auto *h = PyObject_New(HandleObject, &HandleType);
  if (h)
    h->ref = fx(self).handle();
  return reinterpret_cast<PyObject *>(h);
}
// Buffer protocol on Fixture: the production Snapshot's int64 data,
// read-only. A memoryview of it holds a reference to the Fixture.
int fixture_getbuffer(PyObject *self, Py_buffer *view, int flags) {
  const auto &s = fx(self).snapshot();
  if (!s) {
    PyErr_SetString(PyExc_BufferError, "fixture has no snapshot (depth=0)");
    view->obj = nullptr;
    return -1;
  }
  const auto &d = s->data();
  if (PyBuffer_FillInfo(view, self, const_cast<std::int64_t *>(d.data()),
                        Py_ssize_t(d.size() * sizeof(std::int64_t)), 1, flags))
    return -1;
  if (flags & PyBUF_FORMAT)
    view->format = const_cast<char *>("q");
  view->itemsize = 8;
  if (flags & PyBUF_ND) {
    static Py_ssize_t shape; // read immediately by memoryview, then copied
    shape = Py_ssize_t(d.size());
    view->shape = &shape;
  }
  if (flags & PyBUF_STRIDES)
    view->strides = &view->itemsize;
  return 0;
}
PyBufferProcs fixture_buffer = {fixture_getbuffer, nullptr};

PyObject *fixture_snapshot(PyObject *self, void *) {
  return PyMemoryView_FromObject(self);
}
PyObject *fixture_address(PyObject *self, void *) {
  return PyLong_FromVoidPtr(&fx(self));
}

PyMethodDef fixture_methods[] = {
    {"step", fixture_step, METH_NOARGS, nullptr},
    {"read", fixture_read, METH_O, nullptr},
    {"run", fastcall(fixture_run), METH_FASTCALL, nullptr},
    {nullptr, nullptr, 0, nullptr}};
PyGetSetDef fixture_getset[] = {
    {"handle", fixture_handle, nullptr, nullptr, nullptr},
    {"snapshot", fixture_snapshot, nullptr, nullptr, nullptr},
    {"address", fixture_address, nullptr, nullptr, nullptr},
    {nullptr, nullptr, nullptr, nullptr, nullptr}};

PyModuleDef module = {PyModuleDef_HEAD_INIT,
                      "oms_lat_c",
                      nullptr,
                      -1,
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr};
} // namespace

// ctypes entry points: the Fixture address comes from Fixture.address. Only
// valid inside a read scope (Fixture::current()).
extern "C" __attribute__((visibility("default"))) int
oms_lat_best(void *fixture, std::int64_t *out) {
  const auto &f = *static_cast<Fixture *>(fixture);
  const auto *v = f.current();
  if (!v)
    return -1;
  try {
    const auto b = v->best(f.handle());
    *out = b ? *b : no_price;
    return 0;
  } catch (...) {
    return -1;
  }
}
extern "C" __attribute__((visibility("default"))) long
oms_lat_levels_flat(void *fixture, std::int64_t lo, std::int64_t hi,
                    std::int64_t *out, std::size_t cap) {
  const auto &f = *static_cast<Fixture *>(fixture);
  const auto *v = f.current();
  if (!v)
    return -1;
  try {
    return long(levels_flat(*v, f.handle(), lo, hi, out, cap));
  } catch (...) {
    return -1;
  }
}

PyMODINIT_FUNC PyInit_oms_lat_c() {
  HandleType.tp_name = "oms_lat_c.BookHandle";
  HandleType.tp_basicsize = sizeof(HandleObject);
  HandleType.tp_flags = Py_TPFLAGS_DEFAULT;
  ViewType.tp_name = "oms_lat_c.View";
  ViewType.tp_basicsize = sizeof(ViewObject);
  ViewType.tp_flags = Py_TPFLAGS_DEFAULT;
  ViewType.tp_dealloc = view_dealloc;
  ViewType.tp_methods = view_methods;
  ViewType.tp_getset = view_getset;
  FixtureType.tp_name = "oms_lat_c.Fixture";
  FixtureType.tp_basicsize = sizeof(FixtureObject);
  FixtureType.tp_flags = Py_TPFLAGS_DEFAULT;
  FixtureType.tp_new = PyType_GenericNew;
  FixtureType.tp_init = fixture_init;
  FixtureType.tp_dealloc = fixture_dealloc;
  FixtureType.tp_methods = fixture_methods;
  FixtureType.tp_getset = fixture_getset;
  FixtureType.tp_as_buffer = &fixture_buffer;
  if (PyType_Ready(&HandleType) || PyType_Ready(&ViewType) ||
      PyType_Ready(&FixtureType))
    return nullptr;
  PyObject *m = PyModule_Create(&module);
  if (!m)
    return nullptr;
  ViewExpiredError =
      PyErr_NewException("oms_lat_c.ViewExpired", PyExc_RuntimeError, nullptr);
  StaleHandleError =
      PyErr_NewException("oms_lat_c.StaleHandle", PyExc_RuntimeError, nullptr);
  if (!ViewExpiredError || !StaleHandleError ||
      PyModule_AddObjectRef(m, "ViewExpired", ViewExpiredError) ||
      PyModule_AddObjectRef(m, "StaleHandle", StaleHandleError) ||
      PyModule_AddObjectRef(m, "Fixture",
                            reinterpret_cast<PyObject *>(&FixtureType)) ||
      PyModule_AddObjectRef(m, "View",
                            reinterpret_cast<PyObject *>(&ViewType)) ||
      PyModule_AddObjectRef(m, "BookHandle",
                            reinterpret_cast<PyObject *>(&HandleType))) {
    Py_DECREF(m);
    return nullptr;
  }
  return m;
}
