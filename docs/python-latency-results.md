# Python 存取延遲：量測摘要

各格為 21 輪的中位數（輪間最小–最大），單位 ns。說明與結論見 [python-latency.md](python-latency.md)，原始資料與環境見 [results/python-latency-2026-12-11-linux](results/python-latency-2026-12-11-linux/)。變體命名為 `模組.做法`：`pb`＝pybind11（正式綁定）、`nb`＝nanobind、`c`＝手寫 CPython C API（ctypes 也在此模組）。

## 微量測（一個讀取區段內，每次執行 ns）

| 敘述 | ns |
|---|---:|
| `pass` | 8 (6–9) |
| `best.pb` | 122 (106–162) |
| `best.pb_bare` | 117 (105–147) |
| `best.pb_bound` | 96 (87–122) |
| `best.nb` | 41 (36–50) |
| `best.c` | 31 (29–40) |
| `best.c_bound` | 28 (26–31) |
| `best.ctypes` | 419 (370–500) |
| `best.push_snapshot` | 26 (23–33) |
| `best.push_numpy` | 66 (58–83) |
| `level.pb_object` | 348 (291–386) |
| `level.pb_tuple` | 176 (148–194) |
| `level.nb_tuple` | 76 (64–106) |
| `level.c_tuple` | 93 (76–124) |
| `level.pb_structured_into` | 585 (486–638) |
| `read8.pb.structured_into` | 1095 (956–1237) |
| `read8.pb.structured_into_tolist` | 746 (668–857) |
| `read8.pb.levels_new_array` | 1813 (1604–1955) |
| `read8.pb.flat_into` | 589 (548–718) |
| `read8.nb.flat_into` | 360 (325–415) |
| `read8.c.flat_into` | 320 (298–367) |
| `read8.c.flat_into_bound` | 325 (295–360) |
| `read8.pb.pairs` | 927 (851–1107) |
| `read8.nb.pairs` | 648 (583–762) |
| `read8.c.pairs` | 729 (640–816) |
| `read8.c.ctypes` | 1711 (1499–1878) |
| `read8.c.push_snapshot` | 197 (177–230) |
| `read8.pb.push_snapshot` | 198 (178–242) |
| `read8.c.push_snapshot_tolist` | 664 (599–769) |
| `read8.c.push_numpy` | 687 (627–719) |

## 端到端（每 tick ns：兩次 C++ 寫入＋讀取區段＋策略讀取）

| 變體 | 每 tick | Python 額外 |
|---|---:|---:|
| `pb.none` | 1147 (1008–1383) | — |
| `nb.none` | 1149 (917–1394) | — |
| `c.none` | 1131 (884–1292) | — |
| `c.none_push` | 1230 (996–1537) | — |
| `pb.structured_into` | 2575 (2138–3119) | 1427 |
| `pb.levels_new_array` | 3389 (2846–4017) | 2242 |
| `pb.flat_into` | 2047 (1574–2442) | 899 |
| `nb.flat_into` | 1711 (1312–1999) | 562 |
| `c.flat_into` | 1645 (1295–2150) | 514 |
| `c.pairs` | 2010 (1606–2240) | 879 |
| `c.ctypes` | 3157 (2547–3807) | 2026 |
| `c.push_snapshot` | 1606 (1270–1909) | 376 |
| `pb.push_snapshot` | 1836 (1735–2215) | 607 |
| `c.push_snapshot_tolist` | 2064 (1881–2252) | 834 |
| `c.push_noview` | 1603 (1459–1940) | 373 |
| `pb.push_noview` | 1482 (1385–1879) | 252 |
| `pb.push_args` | 2002 (1844–2749) | 772 |
