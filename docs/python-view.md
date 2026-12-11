# Python 唯讀存取（C++ OMS＋pybind11）

> **2026-12-11 更新：最低延遲的讀法是推送快照**（`Host::watch` 加上不帶參數的 callback），每個 tick 的 Python 額外延遲約 250 ns，下文的主動拉取寫法約 1,400 ns。比較與 API 見 [Python 存取延遲](python-latency.md)。

讓 Python 寫的策略邏輯在**同一個程序內**讀取 C++ OMS（`cpp/include/aligned_engine.hpp`）的訂單與價格索引。**Python 只讀；所有寫入（下單、改單、撤單、回報、恢復）都由 C++ 執行。**

價格索引使用 `oms::SlideLocator<128>`，也就是 128 格分層環形滑動視窗，見 [sliding-window.md](sliding-window.md)。

## 架構

```
C++ Host（唯一寫入者，擁有 Engine）
  │ apply / on_report / dispatch / recover        ← 只有 C++ 能呼叫
  │
  └─ host.read(f)：開啟讀取區段 → f(View) → 關閉
                         │
                         └─ Python 策略：on_update(view, event) 只能查詢
```

- **`oms_view::Host<Locator>`**（`cpp/include/oms_view.hpp`）：擁有 `Engine`，負責所有寫入。
  - `read(f)` 開啟一個讀取區段，把 `View` 交給 `f`。區段在 `f` 返回或丟出例外時關閉。
- **`oms_view::View<Locator>`**：唯讀查詢介面。所有回傳值都是複本，不會留下指向 Engine 內部的參考。
- **Python 模組 `oms_view`**（`cpp/python/bind.hpp`）：
  - 策略只會拿到 `View` 與值型別：`Book`、`BookHandle`、`Level`、`Order`、`Request`、`Intent`，以及各個 enum。
  - `oms_view.testing.Host` 把 C++ 的寫入路徑開放給 pytest 和模擬使用，**不提供給策略**。

### 安全規則

這些規則都在執行期檢查，違反時丟出例外，而不是讀到正在變動的狀態：

| 情況 | 結果 |
|---|---|
| 在區段結束後使用 `View`（例如策略把 view 存起來之後再用） | `ViewExpired` |
| 舊的 `View` 在之後新開的區段中使用 | `ViewExpired`（每個區段有自己的 epoch） |
| 讀取區段內呼叫寫入（例如策略想下單） | `WriteWhileReading` |
| 巢狀讀取區段 | `RuntimeError` |
| Host 重建 Engine（`recover`）後使用舊的 `BookHandle` | `StaleHandle` |
| Engine 業務錯誤（如 `intent` 查不存在的單） | `OmsError("UnknownOrder")` 等，名稱同 C++ `Error` |
| `View` 存活得比 Host 還久 | `ViewExpired`（Gate 以 `shared_ptr` 共享，不會懸空存取） |

讀寫在同一個執行緒上進行，Python 呼叫期間持有 GIL。**這個設計不支援多執行緒同時讀寫**；需要跨執行緒時，請另外設計快照發布。

## Python API

```python
from oms_view import Book, LEVEL_DTYPE
import numpy as np

class Strategy:
    def __init__(self):
        self.book = Book(strategy=1, instrument=2330, buy=True)
        self.h = None                                   # BookHandle 可跨區段快取
        self.buf = np.empty(64, dtype=LEVEL_DTYPE)      # 預先配置，熱路徑不配置

    def on_update(self, view, event):
        if self.h is None:
            self.h = view.book(self.book)               # 這個 Book 還沒有任何單時為 None
            if self.h is None:
                return
        best = view.best(self.h)                        # 最佳已確認價，或 None
        if best is not None:
            n = view.levels_into(self.h, self.buf, best - 7, best)
            top = self.buf[:n][::-1]                    # 由最佳價往下
```

| 方法 | 回傳 | 說明 |
|---|---|---|
| `book(Book)` | `BookHandle \| None` | 查詢 registry，建議快取結果 |
| `best(h)` | `int \| None` | 最佳已確認價快取，不含待新單、待改入的價格 |
| `level(h, price)` | `Level \| None` | 六種數量加上訂單數 |
| `levels(h, lo=None, hi=None, limit=0)` | numpy `LEVEL_DTYPE` 陣列 | 依價格遞增；每次配置一個新陣列 |
| `levels_into(h, out, lo, hi)` | `int` | 寫入預先配置的陣列，最多 `len(out)` 筆；不配置記憶體 |
| `orders_at(h, price)` | numpy `uint64` | 該價位的訂單 ID，順序未指定 |
| `orders_at_into(h, price, out)` | `int` | 同上，寫入預先配置的陣列 |
| `reserved(h)` / `uncertain(h)` | `int` | 保守預留量、不確定訂單數 |
| `order(id)` / `request(id)` | `Order \| None` / `Request \| None` | 讀取當下的複本 |
| `intent(id)` | `Intent` | 最新意圖與等待原因 |
| `halted` / `last_sequence(source)` | | Engine 狀態 |

`LEVEL_DTYPE` 欄位：`price`（i8）、`confirmed`、`new_qty`、`cancel_qty`、`replace_in`、`replace_out`、`uncertain`、`order_count`（u8）。各欄位語意與 C++／Rust 的 `Totals` 相同。價格是整數單位，Python 端不使用 float。

型別檔：[`cpp/python/oms_view.pyi`](../cpp/python/oms_view.pyi)。

## 呼叫成本

量測環境：Intel Xeon 2.1 GHz KVM VM，`taskset -c 2`，Python 3.13，pybind11 3.1.0，numpy 2.5.3，clang 18 Release。

- 量測對象是 32 價加 2 個遠價的買方 Book，在同一個讀取區段內重複呼叫 200,000 次。
- 表中數字是 15 輪的中位數，每次呼叫的 ns，**包含 Python 迴圈本身**（空迴圈約 25 ns）。
- VM 上不同次執行約有 ±30% 的波動。

| 呼叫 | ns／次 |
|---|---:|
| `best(h)` | 145 |
| `reserved(h)` | 165 |
| `levels_into(h, buf, lo, hi)`（8 筆） | 247 |
| `orders_at_into(h, p, ids)` | 195 |
| `order(id)` | 302 |
| `level(h, p)` | 322 |
| `book(Book)` | 329 |
| `orders_at(h, p)` | 472 |
| `levels(h, ...)`（8 或 34 筆） | 約 1,000–1,400 |

重點：

- C++ 端的查詢本身只要 5–20 ns，其餘都是 Python 和 pybind 的呼叫成本。所以從 Python 呼叫時，**呼叫次數比資料結構本身更重要**。
- **熱路徑建議用 `levels_into`／`orders_at_into` 搭配預先配置的陣列。** 一次呼叫就能拿到整段價格，成本只比 `best` 多約 100 ns。
  - 只查單一價位時，`levels_into(h, buf, p, p)` 也比 `level(h, p)` 快，因為後者要建立一個 Python 物件。
- `levels()` 每次都要建立一個新的 numpy 陣列，約 1 µs，適合低頻或除錯使用。
  - 第一版每次呼叫都重新取得 dtype，約 1.5 µs；現已改為快取 dtype。
- `BookHandle` 請快取起來。`book(Book)` 每次都要做雜湊查找，並建立一個 Python 物件。

重現方式：`PYTHONPATH=cpp/build-py taskset -c 2 python3 cpp/python/bench_view.py 200000 15`

## 推送快照（最低延遲）

`host.watch(book, depth, ahead=0)` 回傳一個 `Snapshot`。Host 每次開啟讀取區段時都會更新它。策略持有 `memoryview(snapshot)`，用 `SNAP_*`／`LV_*` 常數直接讀取，不需要呼叫 C++。版面配置與量測見 [python-latency.md](python-latency.md)。

`testing.Host.read(callback, view=False)` 會呼叫 `callback()`，不建立 View。

## 整合方式

**C++ 主程式嵌入 Python**（`cpp/python/embed_host.cpp`）：

- C++ 程式擁有 `Host`，並以 `PYBIND11_EMBEDDED_MODULE` 註冊 `oms_view`。
- 先用 `host.watch(bid, 3)` 註冊快照並交給策略。之後每次寫入（新單、ACK、成交、改單），都開啟讀取區段並呼叫不帶參數的 `on_tick()`；每第 4 次改呼叫 `on_update(view)`，示範主動拉取。
- 範例策略在 [`cpp/python/examples/strategy.py`](../cpp/python/examples/strategy.py)，會從快照印出最佳價、預留量與前三檔價位。

```sh
./cpp/build-py/embed_host cpp/python/examples/strategy.py
# accepted  best=10000 reserved=10 top=[10000:10+0]
# accepted  pull: 2 levels, lowest=9999, orders at best=1
# ...
# replaced  best=10001 reserved=56 top=[10001:6+0 9999:10+0]
```

策略若需要送出決策（例如想下一張單），應回傳意圖或寫入策略自己的佇列，由 C++ Host 在讀取區段結束後驗證並 `apply`。這次只實作唯讀部分；回傳意圖的格式尚未定義。

## 建置與測試

需要 pybind11（`pip install pybind11`）與 numpy；Abseil 依 [cpp/DEPENDENCIES.md](../cpp/DEPENDENCIES.md) 取得。

```sh
cmake -S cpp -B cpp/build-py -DCMAKE_BUILD_TYPE=Release -DOMS_PYTHON=ON \
  -Dpybind11_DIR=$(python3 -c "import pybind11; print(pybind11.get_cmake_dir())")
cmake --build cpp/build-py -j 4
ctest --test-dir cpp/build-py --output-on-failure   # index_tests、python_view（pytest）、embed_host
```

`OMS_PYTHON` 預設為 OFF，不影響原本的建置。打開時會全域加上 `-fPIC`，因為 Abseil 要被連結進共享函式庫。

### 驗證

- **pytest**（`cpp/python/tests/test_view.py`，12 項，其中 3 項是推送快照的測試，見 [python-latency.md](python-latency.md#驗證)）：
  - 基本查詢、成交／改單／撤單流程、`levels_into`／`orders_at_into` 的邊界與型別檢查。
  - View 過期（包括在新區段使用舊 view）、讀取區段內寫入、巢狀區段、`recover` 後的 `StaleHandle`、錯誤對應。
  - 2,000 步隨機漫步，市價持續漂移並有 5% 遠價。每次檢查都比對 Python 參考模型的已確認量、待新單量、最佳價與預留量，並交叉比對 `levels`、`levels_into`、`level`、`orders_at` 和 `orders_at_into` 的結果。
- **變異測試**：分別拿掉 epoch 檢查、對調 `confirmed`／`new_qty` 欄位、忽略 `limit`、拿掉 `StaleHandle` 檢查、拿掉寫入防護，5 種變異都會讓測試失敗。
- **編譯器與 sanitizer**：clang 18 與 g++ 13 Release、clang UBSan（trap 模式）、g++ ASan 都通過 pytest 與 `embed_host`。
  - 在 Python 中跑 ASan 時，要同時預先載入 libasan 與 libstdc++。只載入 libasan 會因為 python 執行檔沒有連結 libstdc++，導致 ASan 攔截不到 C++ 例外而中止：

```sh
LD_PRELOAD="$(g++ -print-file-name=libasan.so) $(g++ -print-file-name=libstdc++.so)" \
  ASAN_OPTIONS=detect_leaks=0 PYTHONPATH=cpp/build-py-asan python3 -m pytest -q cpp/python/tests
```

## 限制與後續

- **只有單一執行緒**：讀取區段和寫入必須在同一個執行緒。若要讓 Python 在另一個執行緒或程序讀取，需要另外發布快照，例如共享記憶體加 seqlock。
- **沒有 Group 和 FileJournal**：C++ Engine 本來就只移植了單張訂單 OMS。WAL 在 C++ 端是記憶體日誌，`recover()` 從記憶體日誌重建。
- **策略決策回傳**：策略要怎麼把「想下的單」交回 C++（回傳值、佇列、格式、ID 分配）尚未定義。
- **Python 套件化**：目前以 CMake 建置 `.so`，再用 `PYTHONPATH` 載入。若要 `pip install`，可以再加上 scikit-build-core 的 `pyproject.toml`。
