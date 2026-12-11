// Python extension module `oms_view`: read-only views plus the testing Host.
#include "bind.hpp"

PYBIND11_MODULE(oms_view, m) {
  oms_view::bind_views(m);
  oms_view::bind_testing(m);
}
