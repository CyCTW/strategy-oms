# Python 存取延遲：找出最低延遲的做法

目標：Python 策略在同一個程序內讀取 C++ OMS（價格索引用 128 格滑動視窗）時，延遲最低的做法是什麼。比較範圍包括綁定方式、資料格式和呼叫方向。完整表格見 [量測摘要](python-latency-results.md)，原始資料見 [results/python-latency-2026-12-11-linux](results/python-latency-2026-12-11-linux/)；掛單數放大的資料見 [results/python-latency-scale-2026-12-11-linux](results/python-latency-scale-2026-12-11-linux/)。

## 結論

**最低延遲的做法是推送快照**：C++ 每次寫入後更新一塊唯讀的 int64 快照，接著呼叫 Python 的 `on_tick()`，不傳任何參數。Python 直接用 `memoryview` 讀這塊快照，完全不呼叫 C++。

以「讀最佳價，加上最佳價往下 8 檔的已確認量總和」為例，下表是每個 tick（兩次 C++ 寫入、一次讀取區段、一次策略讀取）的延遲：

| 做法 | 每 tick（ns） | Python 額外延遲（ns） |
|---|---:|---:|
| 只跑 C++，不呼叫 Python | 1,131–1,147 | — |
| 只跑 C++，含快照更新 | 1,230 | — |
| **推送快照，callback 不帶參數（正式 pybind11 模組）** | **1,482** | **252** |
| 推送快照，callback 不帶參數（手寫 C API） | 1,603 | 373 |
| 推送快照，但每個 tick 仍建立 View 物件（手寫 C API） | 1,606 | 376 |
| 推送快照，每個 tick 建立 pybind View 物件 | 1,836 | 607 |
| 主動拉取：手寫 C API，扁平 int64 buffer | 1,645 | 514 |
| 主動拉取：nanobind，扁平 int64 buffer | 1,711 | 562 |
| 主動拉取：pybind11，扁平 int64 buffer | 2,047 | 899 |
| **原本的 pybind11 建議寫法**（`levels_into` 結構化 numpy） | **2,575** | **1,427** |
| pybind11 `levels()`，每次建立新陣列 | 3,389 | 2,242 |
| ctypes | 3,157 | 2,026 |

數字是 21 輪的中位數。各變體每輪的值差 ±150–300 ns；兩個「推送快照，不帶參數」的變體跑的是同一段程式（一次 `PyObject_CallNoArgs` 加上 memoryview 讀取），彼此的差距在雜訊範圍內。

重點：

1. **最大的改善來自不要每次查詢都跨語言呼叫。** 改成推送快照後，Python 的額外延遲從 1,427 ns 降到 252 ns，約 5.7 倍。C++ 更新 8 檔快照只多約 100 ns，這部分已經算在表內。
2. **推送路徑和綁定函式庫無關。** 讀快照用的是 CPython 內建的 memoryview。正式的 pybind11 模組改用推送快照後，速度和手寫 C API 相同，所以**不需要更換綁定函式庫**。
3. **在推送路徑上，最貴的是每次讀取都建立 View 物件。** 用 pybind11 建立一個 View 物件約要 350 ns（607 對 252 ns）。只讀快照的策略應該使用不帶參數的 callback。
4. **主動拉取時，綁定函式庫的影響很大。** 單次 `best()`：pybind11 122 ns、nanobind 41 ns、手寫 C API 31 ns、ctypes 419 ns。nanobind 和手寫 C API 只差約 10 ns，手寫的維護成本並不划算。
5. **只讀少量數值時不要用 numpy。** 從 numpy 取一個純量要 66 ns，從 memoryview 取只要 26 ns。讀 8 檔時，結構化陣列加上 `.sum()` 要 1,095 ns，扁平 buffer 加上純 Python 運算只要 320–590 ns。

## 正式 API：推送快照

`oms_view::Snapshot`（`cpp/include/oms_view.hpp`）。Host 在每次開啟讀取區段時，會更新所有被 `watch` 的 Book 的快照。

```cpp
// C++ host
oms_view::Host<> host;
auto snap = host.watch(book, /*depth=*/8, /*ahead=*/0);  // Book 的快照
auto strategy = Strategy(snap);                          // 交給 Python
...
host.apply(...);                                         // C++ 寫入
host.read([&](oms_view::View<> &) {                      // 更新快照，開啟區段
  PyObject_CallNoArgs(on_tick);                          // 不傳 View
});
```

```python
from oms_view import SNAP_BEST, SNAP_COUNT, SNAP_HEADER, SNAP_FIELDS, LV_PRICE, LV_CONFIRMED, NO_PRICE

class Strategy:
    def __init__(self, snapshot):
        self.s = memoryview(snapshot)          # 唯讀 int64，只建立一次

    def on_tick(self):
        s = self.s
        best = s[SNAP_BEST]                    # 約 26 ns，不呼叫 C++
        if best == NO_PRICE:
            return
        n = s[SNAP_COUNT]
        confirmed = sum(s[SNAP_HEADER + LV_CONFIRMED:SNAP_HEADER + SNAP_FIELDS * n:SNAP_FIELDS])
```

快照的版面配置（每格都是 int64）：

| 索引 | 內容 |
|---|---|
| `SNAP_EPOCH` | 這次更新所在讀取區段的 epoch（等於當時的 `View.epoch`） |
| `SNAP_BEST` | 最佳已確認價；沒有時為 `NO_PRICE` |
| `SNAP_COUNT` | 下面有幾檔 |
| `SNAP_RESERVED` / `SNAP_UNCERTAIN` | Book 的保守預留量、不確定訂單數 |
| `SNAP_HEADER + i * SNAP_FIELDS + LV_*` | 第 i 檔的欄位：`LV_PRICE`、`LV_CONFIRMED`、`LV_NEW_QTY`、`LV_CANCEL_QTY`、`LV_REPLACE_IN`、`LV_REPLACE_OUT`、`LV_UNCERTAIN`、`LV_ORDER_COUNT` |

- 價位從最積極的價格往外排，只列出有掛單的價位。
  - 買方範圍是 `best + ahead` 到 `best - (depth - 1)`，賣方範圍是 `best - ahead` 到 `best + (depth - 1)`。
  - `ahead` 用來包含比最佳價更積極、但仍在途的價位，例如待新單或待改入的價格。
  - 範圍計算採飽和運算，價格接近 `int64` 極值也不會溢位。
- 沒有已確認的最佳價時（例如只有待新單），`count` 為 0。這種情況下需要的資訊請用 View 主動拉取。
- **安全性**：
  - 快照對 Python 是唯讀的，寫入會丟出 `TypeError`。
  - 新增或取消 watch 只能在讀取區段外進行，否則丟出 `WriteWhileReading`。
  - `recover()` 之後，快照會自動重新查找 Book。
  - Python 持有的 memoryview 會讓快照物件保持存活；`unwatch` 之後快照停在最後一次的內容。
- 讀取區段外讀到的是上一次更新的內容，不會是寫到一半的資料（讀寫在同一個執行緒）。需要確認新舊時，可以比對 `SNAP_EPOCH`。
- 需要更深的資料（任意價位、訂單 ID、意圖）時，仍使用 View 主動拉取，見 [python-view.md](python-view.md)。主動拉取時請優先用 `levels_into`、`orders_at_into`，並把 handle 快取起來。

## 比較的做法

所有做法都讀同一個 C++ fixture：32 個連續的買價加上 2 個遠價（1 與 10,000），索引用 128 格滑動視窗。每個 tick 把最低的一張單改價到最佳價上方一檔，再送出 ACK，所以最佳價和視窗每個 tick 都會移動。

| 面向 | 候選 |
|---|---|
| 綁定方式 | pybind11 3.1.0（正式模組，也測了不指定參數名稱、事先綁定方法的寫法）、nanobind 3.1.0、手寫 CPython C API（`METH_O`／`METH_FASTCALL`）、ctypes |
| 單一價位 | pybind 物件、tuple（pybind／nanobind／C）、單筆結構化 numpy |
| 8 檔資料 | 結構化 numpy 寫入預配置陣列（再 `.sum()` 或 `.tolist()`）、每次建立新陣列、扁平 int64 buffer（`array('q')`）寫入加純 Python 運算、tuple of tuples、ctypes 指標 |
| 推送 | 快照 memoryview（callback 帶 View 或不帶參數）、快照轉 `tolist`、numpy 讀快照、快照內容當作 tuple 參數傳入 |

主要微量測結果（同一個讀取區段內，每次執行的 ns，包含約 8 ns 的迴圈開銷）：

| 操作 | pybind11 | nanobind | 手寫 C | ctypes | 推送快照 |
|---|---:|---:|---:|---:|---:|
| `best` | 122（先綁定方法 96） | 41 | 31（先綁定方法 28） | 419 | 26（numpy 66） |
| 單一價位（7 欄） | 348 物件 / 176 tuple | 76 tuple | 93 tuple | — | — |
| 最佳價加 8 檔總和 | 589 扁平 / 1,095 結構化 | 360 | 320 | 1,711 | **197** |

這些做法沒有勝出：

- **numpy**：結構化陣列、`frombuffer` 讀快照、`.tolist()` 都比較慢。只讀少量數值時，numpy 純量和小陣列的運算成本比資料本身高。
- **tuple of tuples**：每一檔都要建立一個 tuple，比扁平 buffer 慢 2 倍以上。
- **把快照內容當作 tuple 參數傳入**：每個 tick 要建立 69 個 int，比 memoryview 慢約 520 ns。
- **ctypes**：參數轉換成本太高，最慢。
- **手寫 C API**：比 nanobind 只快約 10%，維護成本高。
- **pybind11 先綁定方法**：約快 20%，但每個 tick 都會建立新的 View，綁好的方法沒辦法跨 tick 重用。

## 掛單數較多時

前面的量測只有 34 張掛單。為了確認掛單變多後結論是否還成立，`bench_scale.py` 用同一個 tick 迴圈（正式 pybind11 模組）測了兩種放大方式：

- **`spread.N`**：最佳價附近仍是 32 檔、每檔 1 張，另外在市價下方放 N 張靜止掛單。每張單盡量放在不同價位，最多 87,999 個價位，超過後幾張共用一個價位。這種情況下，價格索引裡會有很多價位。
- **`stacked.K`**：最佳價附近 32 檔，每檔 K 張。策略讀到的價位上有很多張單；每 K 個 tick，最佳價移動一次。
- **`both.100x85000`**：上面兩種疊加，約 88,000 張。

每個 tick 仍然是一次改價加一次 ACK，讀的內容跟前面一樣：最佳價和 8 檔的已確認量。`orders_at_best` 另外會把最佳價那一檔的所有訂單 ID 拷貝到預先配置好的 numpy 陣列。下表是 22 輪的中位數，括號內是 Python 額外延遲。

| scenario | orders | none | none_push | push_noview | flat_into | structured_into | orders_at_best |
|---|---:|---:|---:|---:|---:|---:|---:|
| `spread.0` | 34 | 955 | 1,055 | 1,330 (274) | 1,834 (879) | 2,472 (1,517) | 1,516 (561) |
| `spread.1000` | 1,034 | 985 | 1,058 | 1,345 (287) | 1,905 (920) | 2,602 (1,617) | 1,531 (547) |
| `spread.10000` | 10,034 | 1,007 | 1,064 | 1,344 (280) | 1,926 (919) | 2,574 (1,566) | 1,571 (563) |
| `spread.85000` | 85,034 | 1,106 | 1,260 | 1,502 (242) | 2,079 (973) | 2,753 (1,647) | 1,699 (593) |
| `spread.500000` | 500,034 | 1,482 | 1,627 | 1,883 (256) | 2,444 (962) | 3,090 (1,609) | 2,048 (566) |
| `stacked.10` | 322 | 973 | 1,033 | 1,360 (327) | 1,861 (888) | 2,485 (1,512) | 1,548 (575) |
| `stacked.100` | 3,202 | 1,024 | 1,146 | 1,473 (327) | 2,060 (1,035) | 2,718 (1,694) | 1,882 (858) |
| `stacked.1000` | 32,002 | 1,426 | 1,669 | 1,999 (330) | 2,621 (1,196) | 3,310 (1,885) | 4,664 (3,238) |
| `both.100x85000` | 88,202 | 1,469 | 1,808 | 2,188 (380) | 2,841 (1,372) | 3,479 (2,010) | 2,560 (1,091) |

結論：

1. **推送快照的 Python 額外延遲和掛單數無關**，從 34 張到 50 萬張都是約 240–380 ns，排名也和前面一樣，所以結論不變。快照只寫固定的 8 檔，每檔讀的是索引已經維護好的彙總量，不會逐張掃描訂單。
2. **C++ 的成本會隨資料量上升**：每個 tick 從約 1.0 µs 增加到約 1.5 µs。這出現在 50 萬張單、每檔 1,000 張，或兩者疊加時。原因不是演算法：每檔的訂單是侵入式雙向鏈結串列，增刪都是 O(1)。比較可能的原因是工作集超過快取，每次改價要碰到的訂單和雜湊表項目大多是冷的。這部分不管用哪種 Python 讀法都一樣要付。
3. **拉取彙總量（`flat_into`、`structured_into`）的成本大致固定**，只有在資料量最大的幾種情境會多 200–400 ns，原因同第 2 點。
4. **逐張讀訂單的成本和該價位的掛單數成正比。** `orders_at_best` 在每檔 10 張時約 560 ns，每檔 1,000 張時約 3.2 µs，約每張 3 ns。若策略每個 tick 都需要逐張資訊，例如自己單的排隊位置，應該在 C++ 算好後放進快照欄位，不要每個 tick 拉整串訂單 ID。

## 方法

- 量測環境：Intel Xeon 2.1 GHz KVM VM，4 vCPU，`taskset -c 2`，Python 3.13.18（有 GIL），clang 18 Release，pybind11 3.1.0，nanobind 3.1.0，numpy 2.5.3。
- **微量測**：用 `timeit` 把待測敘述直接編進迴圈（不經過 lambda），在同一個讀取區段內執行 200,000 次，取每次的平均 ns。
- **端到端**：由 C++ 迴圈驅動 20,000 個 tick，每個 tick 包含兩次寫入、開啟讀取區段（含快照更新）和一次 Python callback。`*.none` 是同樣的迴圈但不呼叫 Python。
- 共 21 輪，每輪輪替並反轉各變體的執行順序，取中位數。
- 研究用的模組在 `cpp/python/latency/`：`pb_module.cpp`、`nb_module.cpp`、`c_module.cpp`（同時匯出 ctypes 函式），共用 `fixture.hpp`、`buffer.hpp`。
  - pybind11 模組直接使用正式的 `bind_views`、`Host::read` 和 `Snapshot`，所以量到的就是正式模組的程式碼。

### 驗證

- **研究模組**（`test_latency_modules.py`，15 項）：
  - 三種綁定在 300 個滾動 tick 中逐 tick 回傳相同資料（視窗滑動多次）。
  - 推送快照和主動拉取的結果一致。
  - 讀取區段檢查、錯誤的 buffer 型別或唯讀 buffer 會被拒絕。
  - ctypes 在讀取區段外會被拒絕。
  - 放大後的 fixture（每檔 1／3／7 張，0／2,000／100,000 張遠價單）：每一步總掛單數和各檔張數不變；快照、主動拉取和逐張訂單 ID 一致；最佳價依預期移動。
- **正式快照**（`python/tests/test_view.py` 新增 3 項，共 12 項）：
  - 版面配置與唯讀限制、只讀快照的讀取模式（`view=False`）。
  - 1,500 步隨機漫步，同時有買賣方向、遠價、`ahead`、深度 1，以及從未下單的 Book，每一步都與主動拉取的結果比對。
  - `int64` 極值飽和、`recover` 後重新查找、`unwatch`、`depth=0` 會被拒絕。
- **變異測試**：
  - 快照實作的 7 種變異都會讓測試失敗：買賣排序方向、忽略 `ahead`、不寫 epoch、Host 不更新快照、`recover` 後不重新查找、`unwatch` 無效、不做飽和運算。
- **Sanitizer**：ASan（g++）與 UBSan（clang trap 模式）下，正式模組、研究模組和嵌入範例都通過。
- **量測期間抓到並修正的錯誤**：
  - fixture 的遠價買單一開始放在市價上方，變成最佳價。
  - C 模組在帶 4 個參數時讀不到 `push` 旗標，導致快照沒有更新。那一輪量測已作廢重跑。

## 限制

- 所有數字都來自單一 KVM VM，每輪波動約 ±15%。表中的排名在多次執行中一致，但相近的做法（例如 nanobind 和手寫 C API）之間的差距在雜訊範圍內。
- 只測了 Python 3.13 的 GIL 版本，沒有測 free-threaded 或 JIT。
- 快照內容是固定的，以最佳已確認價為錨點。若策略需要的是其他資料（例如自己某張單的排隊位置），需要另外加快照欄位，或用主動拉取。
- 研究模組 `oms_lat_pb` 和正式模組 `oms_view` 都向 pybind 註冊了相同的型別，不能在同一個程序中同時載入；ctest 會分開執行它們。
- 主動拉取若成為瓶頸（每個 tick 呼叫多次），把 View 的綁定改用 nanobind 約可快 2–3 倍；目前沒有改。

## 重現

```sh
pip install pybind11 nanobind numpy pytest
cmake -S cpp -B cpp/build-py -DCMAKE_BUILD_TYPE=Release -DOMS_PYTHON=ON -DOMS_PY_LATENCY=ON \
  -Dpybind11_DIR=$(python3 -c "import pybind11; print(pybind11.get_cmake_dir())") \
  -Dnanobind_DIR=$(python3 -c "import nanobind; print(nanobind.cmake_dir())")
cmake --build cpp/build-py -j 4 && ctest --test-dir cpp/build-py --output-on-failure
PYTHONPATH=cpp/build-py taskset -c 2 python3 cpp/python/latency/bench_latency.py 21 200000 20000 > latency.csv
python3 cpp/python/latency/summarize_latency.py latency.csv > docs/python-latency-results.md
# 掛單數放大
PYTHONPATH=cpp/build-py taskset -c 2 python3 cpp/python/latency/bench_scale.py 22 20000 > scale.csv
python3 cpp/python/latency/bench_scale.py --summarize scale.csv
```
