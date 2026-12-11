// Example C++ host: owns the OMS, applies every write itself, and after each
// write opens a read scope and calls the Python strategy. Lowest-latency path
// (docs/python-latency.md): the host watches the Book, the strategy keeps a
// memoryview of the pushed Snapshot, and on_tick() is called without
// arguments; on_update(view) is called instead every 4th write to show the
// pull API for deeper queries. Usage: embed_host path/to/strategy.py
#include "bind.hpp"
#include <cstdio>
#include <pybind11/embed.h>

PYBIND11_EMBEDDED_MODULE(oms_view, m) { oms_view::bind_views(m); }

namespace py = pybind11;
using namespace oms_view;

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s strategy.py\n", argv[0]);
    return 2;
  }
  py::scoped_interpreter python;
  try {
    const auto ns = py::module_::import("runpy").attr("run_path")(argv[1]);
    Host<> host;
    const Book bid{1, 1, 1, 2330, true};
    const auto snapshot = host.watch(bid, 3);
    auto strategy = ns["Strategy"](snapshot);
    const auto on_tick = strategy.attr("on_tick");
    const auto on_update = strategy.attr("on_update");
    std::size_t writes = 0;
    auto notify = [&](const char *event) {
      std::printf("%-9s ", event);
      std::fflush(stdout);
      host.read([&](View<> &v) {
        if (++writes % 4 == 0) {
          on_update(v);
          return;
        }
        // No View object: the strategy reads the refreshed snapshot.
        if (!py::reinterpret_steal<py::object>(
                PyObject_CallNoArgs(on_tick.ptr())))
          throw py::error_already_set();
      });
    };
    Id source_seq = 0;
    // Five near-market bids, one far bid (refill far from the market).
    const Price prices[] = {100'00, 99'99, 99'98, 99'97, 99'96, 50'00};
    for (Id i = 0; i < 6; ++i) {
      host.apply(New{i + 1, i + 1, bid, prices[i], 10});
      notify("new");
      host.on_report(
          {1, ++source_seq, i + 1, Accepted{i + 1, 1000 + i, prices[i], 10}});
      notify("accepted");
    }
    host.on_report({1, ++source_seq, 1, Fill{{1, 1, 20261211, 1}, 4, 100'00}});
    notify("fill");
    const auto version = host.engine().order(1)->version;
    host.apply(Replace{1, 7, version, 100'01, 10});
    notify("replace");
    host.on_report({1, ++source_seq, 1, Replaced{7, 1000, 100'01, 10}});
    notify("replaced");
    strategy.attr("finish")();
  } catch (py::error_already_set &e) {
    std::fprintf(stderr, "python error: %s\n", e.what());
    return 1;
  }
  return 0;
}
