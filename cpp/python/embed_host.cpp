// Example C++ host: owns the OMS, applies every write itself, and calls a
// Python strategy's on_update(view, event) inside a read scope after each
// write. Usage: embed_host path/to/strategy.py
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
    auto strategy = ns["Strategy"]();
    Host<> host;
    auto notify = [&](const char *event) {
      host.read([&](View<> &v) { strategy.attr("on_update")(v, event); });
    };
    const Book bid{1, 1, 1, 2330, true};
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
