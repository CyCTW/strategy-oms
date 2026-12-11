#pragma once
// Writable 1-D C-contiguous int64 buffer (array('q'), numpy int64, ...)
// acquired through the CPython buffer protocol. Shared by every binding in
// the latency study so they pay the same buffer cost.
#include <Python.h>
#include <cstdint>
#include <cstring>

namespace oms_latency {
class I64Buffer {
  Py_buffer b_{};
  bool ok_{};

public:
  // On failure a Python TypeError/BufferError is set and ok() is false.
  explicit I64Buffer(PyObject *o) {
    if (PyObject_GetBuffer(o, &b_, PyBUF_WRITABLE | PyBUF_FORMAT | PyBUF_ND))
      return;
    const char *f = b_.format ? b_.format : "B";
    if (*f == '<' || *f == '=' || *f == '@')
      ++f;
    if (b_.ndim != 1 || b_.itemsize != 8 ||
        (std::strcmp(f, "q") != 0 && std::strcmp(f, "l") != 0)) {
      PyBuffer_Release(&b_);
      PyErr_SetString(PyExc_TypeError,
                      "out must be a writable 1-D int64 buffer");
      return;
    }
    ok_ = true;
  }
  ~I64Buffer() {
    if (ok_)
      PyBuffer_Release(&b_);
  }
  I64Buffer(const I64Buffer &) = delete;
  I64Buffer &operator=(const I64Buffer &) = delete;
  bool ok() const { return ok_; }
  std::int64_t *data() const { return static_cast<std::int64_t *>(b_.buf); }
  std::size_t size() const { return std::size_t(b_.shape[0]); }
};

} // namespace oms_latency
