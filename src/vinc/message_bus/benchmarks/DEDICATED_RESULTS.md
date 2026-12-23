# 專線 Topic 的跨程序成本量測

2026-12-23，Release，Windows 與 WSL 2。使用同一個測試中央，兩個 Host 各執行一個
Module，透過 Context、產生的 `BenchmarkPayload`、共享 RingBuffer 和單執行緒
`pumpLoop()` 實際收發。[原始樣本、資源統計與重現腳本](results/dedicated-20261223.zip)
包含 264 次正式試驗、16 次試跑、12 次補測與 3 組 Lazy 交接。

**大訊息的收益主要來自省去接收副本。** 以 1920 × 1080 × 3 bytes、寫入借用的正常組為例，
Windows 從 `commit()` 呼叫前到 callback 入口的中位數由 1,648.6 降至 59.8 µs。
若從借出、初始化與填值前開始計時，則由 3,904.7 降至 2,197.3 µs。
WSL 這兩組數字分別是 1,110.0 → 64.4 與 2,559.6 → 1,477.6 µs。
**64 B 訊息沒有同等幅度的改善。** 慢 callback 會延長專線的讀取保護，發布端可能等待或放棄該次發布。

## 正常收發

以下每格為合併三輪暖機後樣本的 **p50 / p99，單位 µs**，以最近秩計算。
每格 Windows 144 筆、WSL 384 筆。每輪改變舊版一般、新版一般、新版專線的執行順序。
相同組別使用相同 Publisher、訊息內容與名義週期。量測使用同機 OSAL 單調時鐘。

- 「借寫」從呼叫 `commit()` 前開始，排除 `get_next()` 與填值。
- 「推送」從呼叫 `push(local)` 前開始，使用重複利用的本機訊息，包含發布端複製。
- 終點一律在 callback 第一個時間戳。回呼只核對序號、陣列長度及頭尾標記。
  完整路徑從準備資料前開始，原始資料另列 `full_p50_us`、`full_p99_us`。

| 平台 | payload | 發布 | c2855d4 一般 | 新版一般 | 新版專線 |
| --- | ---: | --- | ---: | ---: | ---: |
| Windows | 64 B | 借寫 | 47.2 / 403.3 | 49.4 / 392.2 | 42.5 / 165.0 |
| Windows | 1 MiB | 借寫 | 382.8 / 700.3 | 394.4 / 673.4 | 39.3 / 100.1 |
| Windows | 6,220,800 B | 借寫 | 1,579.5 / 2,127.5 | 1,648.6 / 2,310.4 | 59.8 / 122.3 |
| Windows | 64 B | 推送 | 75.1 / 264.8 | 77.8 / 205.7 | 61.6 / 343.8 |
| Windows | 1 MiB | 推送 | 606.0 / 1,055.2 | 704.4 / 1,087.9 | 286.1 / 492.9 |
| Windows | 6,220,800 B | 推送 | 2,656.3 / 4,529.0 | 2,677.5 / 4,217.5 | 1,028.8 / 1,559.8 |
| WSL | 64 B | 借寫 | 47.9 / 93.7 | 47.9 / 93.0 | 46.9 / 92.0 |
| WSL | 1 MiB | 借寫 | 186.9 / 404.6 | 189.8 / 426.7 | 53.0 / 100.7 |
| WSL | 6,220,800 B | 借寫 | 1,079.5 / 1,932.4 | 1,110.0 / 1,986.4 | 64.4 / 108.2 |
| WSL | 64 B | 推送 | 49.7 / 111.6 | 49.5 / 101.9 | 48.3 / 107.0 |
| WSL | 1 MiB | 推送 | 320.5 / 797.4 | 331.6 / 623.3 | 196.3 / 430.5 |
| WSL | 6,220,800 B | 推送 | 2,214.7 / 3,585.9 | 2,244.1 / 3,567.7 | 1,224.8 / 2,152.5 |

正常組每輪 4 槽、暖機 8 筆、暫停 75 ms，再發 Windows 48 筆或 WSL 128 筆。
含暖機，三種路徑各自收到 Windows 1,008/1,008、WSL 2,448/2,448。零碰撞、零逾時、零遺失。
名義週期依大小為 2、4、13 ms，落後不補發。Windows 實收約 65 Hz，WSL 約 488、248、77 Hz。
這是指定負載下的量測，沒有探測飽和吞吐量。

### Windows 1 MiB 一般推送的複測

最初三輪新版一般的 p50 均較高。把各筆時間拆成發布呼叫與「返回至回呼」的有號時間差後，
前者中位數由 251.2 變為 270.0 µs，後者由 350.9 變為 410.0 µs。
另交替先跑新舊版各六輪，每路 576 筆，全部送達。新版三輪較慢、三輪較快，
合併 p50 為 752.1 → 759.0 µs，兩段分別為 303.6 → 273.4 和 420.5 → 446.5 µs。
初測的 16% 差距未穩定重現。複測末段實收降到 38–53 Hz，合併 p99 為 17.46 → 30.67 ms。
保留所有輪次。此環境無法把尾端變化歸因於單一程式改動，也不構成效能等價證明。

## 回呼工作與覆蓋

逐位元組檢查組透過公開欄位逐項累加，核對首尾與其餘零值。兩輪每路各 64 筆含暖機，全部正確。
大型影像新版一般回呼本身的兩輪 p50 在 Windows 為 331、342 ms，專線為 305、296 ms。
WSL 一般為 157、150 ms，專線為 117、107 ms。這包括代理逐元素存取，不能換算成連續記憶體頻寬。
暖機後固定 75 ms 可能短於最後一筆回呼，故逐項檢查組只比較回呼工作時間，未併入正常組的延遲。

慢讀者組改為 2 槽、發布名義週期 1 ms，暖機後每次回呼額外 sleep 15 ms。
有限等待組另設 `reader_wait_timeout = 1ms`。下表加總三種大小、兩種發布方式、兩輪與暖機。
每組其他略過為零，實收與確認覆蓋之和等於發布成功筆數。

| 平台 | 路徑 | 嘗試 | 成功 | 逾時 | 收到 | 確認覆蓋 | 碰撞 | 最長等待 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows | 舊版一般 | 192 | 192 | 0 | 141 | 51 | 0 | 0 |
| Windows | 一般 | 192 | 192 | 0 | 147 | 45 | 0 | 0 |
| Windows | 專線 | 192 | 192 | 0 | 192 | 0 | 58 | 44.306 |
| Windows | 一般，有限 | 192 | 192 | 0 | 146 | 46 | 0 | 0 |
| Windows | 專線，有限 | 192 | 157 | 35 | 157 | 0 | 51 | 16.513 |
| WSL | 舊版一般 | 288 | 288 | 0 | 96 | 192 | 6 | 1.132 |
| WSL | 一般 | 288 | 288 | 0 | 96 | 192 | 8 | 1.131 |
| WSL | 專線 | 288 | 288 | 0 | 288 | 0 | 216 | 15.979 |
| WSL | 一般，有限 | 288 | 283 | 5 | 96 | 187 | 7 | 1.065 |
| WSL | 專線，有限 | 288 | 84 | 204 | 84 | 0 | 204 | 1.102 |

一般回呼開始時已解除共享保護，因此可能在執行回呼時被覆蓋後續資料。
專線在回呼期間持有讀取保護。這次零覆蓋不代表保證必達。
1 ms 是是否允許取得槽位的期限。被作業系統延遲排程時，返回時間可以超出該期限。

## 資源與交接

大型影像借寫正常組的三輪中位值如下。CPU 為整個 Module 從啟動到取樣結束的程序時間比例，
100% 代表一個邏輯核心。RSS 為程序峰值，兩端可能重複計入同一共享頁面。
Windows 的短程取樣有 CPU 計時粒度與背景負載干擾，讀值為零不表示沒有工作。

| 平台 | 路徑 | 實收 Hz | 發布／接收 CPU % | 發布／接收峰值 RSS MiB | 單一 ring bytes |
| --- | --- | ---: | ---: | ---: | ---: |
| Windows | 舊版一般 | 64.95 | 0 / 14.88 | 36.97 / 36.84 | 24,908,160 |
| Windows | 一般 | 64.75 | 43.41 / 22.82 | 36.95 / 36.82 | 24,908,160 |
| Windows | 專線 | 64.85 | 44.66 / 0 | 36.94 / 7.16 | 24,900,032 |
| WSL | 舊版一般 | 77.13 | 13.51 / 9.06 | 35.41 / 35.46 | 24,908,160 |
| WSL | 一般 | 77.14 | 13.63 / 9.34 | 35.50 / 35.63 | 24,908,160 |
| WSL | 專線 | 77.20 | 13.37 / 0.63 | 35.48 / 6.13 | 24,900,032 |

每組 Eager 一筆 Publisher 配置一個 ring。共享預算另含 Topic 計數器。
依成功發布及實收數，結合 Bus 對應的整筆複製路徑，估算每筆完整收發的大型映像搬移量。
借寫一般 6,221,040 B、借寫專線 0 B，推送一般 12,442,080 B、推送專線 6,221,040 B。
這個模型只計 Bus 整筆映像，沒有使用 allocator 或 CPU 硬體計數器。
它不計欄位初始化、建立檢視、驗證與應用自行複製，也沒有量測堆配置次數。

另在兩平台各登記 4,096 個 Lazy 專線 Publisher，每個兩槽、1 MiB 陣列。
登記後逐個借寫確認 `NoSubscribers`，所有 ring 合計 0 B。
同時只配對四個 Topic，借寫、提交、核對回呼內容再解除配對，重複八輪。
兩平台均觀察到 32 次 ring 啟用，合計皆為 **0 → 8,422,656 → 0 B**，
32 筆全部送達。這是 Publisher 統計的 ring 用量，未包含註冊資料和程序私有記憶體。
Windows 初始登記 1.861 s，WSL 1.317 s。WSL 另有 1,024 筆預試。

## 版本與重現

同一台 AMD Ryzen 7 5700X3D，Windows x64 build 26300.9974、MSVC 19.51.36257、
工具集 14.51.36231、CMake 4.3.2、Python 3.13。WSL 2 Ubuntu 24.04.5 x86-64，
核心 6.18.58.1、GCC/libstdc++ 13.3、glibc 2.39、CMake 3.28.3、Python 3.12.3。
量測期間系統仍有其他工作，部分輪次與另一平台建置或測試重疊，未控溫、綁核或調整計時器。
小樣本 p99 僅供檢查此批尾端。macOS 未量測。

Windows 首次受限環境的 `py -3.13` 回報 `No installed Python found!`。
改在原生開發環境執行後可建置。指定量測 hook 重配時，`build.py` 載入
`VsDevCmd.bat` 數次超過 30 秒，改用原生 x64 developer shell 呼叫相同 CMake 和 Ninja。
WSL 初次未指定發行版時回報 `bash: not found`，後續均指定 `Ubuntu-24.04`。
GCC 在 benchmark driver 提示 `ModuleType::python` 未明列初始值，
在 `module_manager.cpp` 亦提示 `now` 變數可能有懸空指標，建置仍成功。
試跑在背景編譯期間出現 Windows 小訊息 p99 41.647 ms，這些試跑保留於 `wpilot` 與 `lpilot`，
未併入正式組。

基準為 `c2855d4`，新版為本輪開發中的 Bus v12、ring v6、Plugin entry 32。
正常、慢讀者與逐項檢查使用 16:31 前的工作副本。其後補了 ReadLoan metadata 存取驗證、
關閉檢查及一般接收函式整理。主要量測只讀 `data()`，不讀 metadata。Windows 的 Lazy 和
1 MiB 補測有重建，不能把早期數字當成最後提交逐位元相同的結果。

以原始資料包的上層為工作目錄，解壓得到 `study/`、`wformal/`、`lformal/` 等目錄。
執行 `python study/analyze.py` 可由逐筆時間重算上表，`trials.csv` 分列每次試驗。
若要重新量測，先將 `study/` 單獨複製到新目錄，放入 `base/`、`current/` 兩棵完整來源。
以下為 Linux 命令。Windows 在 x64 developer shell 將 `rb`、`cost` 換成 `wbase`、`wcost`，
將 `lformal` 換成 `wformal`，另可用 `python study/trials.py wcheck check` 複測。

```bash
python3 study/prepare.py base
cmake -S base/src -B rb -G Ninja -DCMAKE_BUILD_TYPE=Release -DVINC_BUILD_APPS=OFF -DVINC_BUILD_BUS_BENCHMARK=ON -DCMAKE_PROJECT_vinc_root_INCLUDE="$PWD/study/hook.cmake"
cmake -S current/src -B cost -G Ninja -DCMAKE_BUILD_TYPE=Release -DVINC_BUILD_APPS=OFF -DVINC_BUILD_BUS_BENCHMARK=ON -DCMAKE_PROJECT_vinc_root_INCLUDE="$PWD/study/hook.cmake"
cmake --build rb --target bus_benchmark
cmake --build cost --target bus_benchmark
python3 study/trials.py lformal paced pressure scan
python3 study/lazy.py base
cmake --build cost --target bus_benchmark
mkdir llazy4k
cost/framework/message_bus/benchmarks/bus_benchmark cost/framework/message_bus/benchmarks/libbus_benchmark_plugin.so loan 1048576 2 10000000 4096 4 "$PWD/llazy4k"
```

Windows 使用 `bus_benchmark.exe`、`bus_benchmark_plugin.dll`。量測專用 CMake hook
只替換隔離建置內兩個 benchmark target 的來源。正式 SDK、測試與預設建置不套用。
原始壓縮檔 SHA-256 為 `c515a122f6b5f25352844e53a86a55a72c9e541ecb647c48a69bf88e49169f27`。
