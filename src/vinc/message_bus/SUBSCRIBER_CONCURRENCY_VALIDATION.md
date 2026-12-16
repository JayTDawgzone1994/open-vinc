# Subscriber 並行驗證紀錄

2026-12-16 的 Apple Silicon 實測、工具鏈與仍待驗證的規模見 [macOS entry 30 驗收報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

[交付契約](SUBSCRIBER_CONCURRENCY.md) · [原始 4,000 Topic 現場](../module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)

<a id="stage-1"></a>
## 第一階段，2026-12-15，修正前

**單一 Topic 即可重現。** 退訂及統計各自都能讓 Bus 的批次擷取與讀取回
`OperationInProgress`。Context 現有的[序列](../module_system/src/runtime/context.cpp)及
[平行](../module_system/src/runtime/context_parallel.cpp)路徑會略過 `Closed`，
但會將此操作衝突包成 `BusFailed / Pump` 並返回。這一輪直接測試 Bus 入口，
尚未把停點接到完整的 Context、Recorder 或 Python 程序。

### 受控順序

[測試](tests/cleanup_tests.cpp)使用一個 Lazy Publisher、一個 Subscriber、兩個真實控制 Session、
BusManager、共享 RingBuffer 及一筆 Frame。先取得一份獨立的 core 引用和讀取邊界，
再暫停準備取鎖的讀取端。另一條執行緒進入指定位置才放行，確認讀取在該窗口內返回。
使用 [私有測試停點](tests/bus_test_hooks.hpp) 和 promise／future，單個停點最多 5 秒，
每案 CTest 最多 30 秒。沒有固定 sleep，沒有在公開 handle 被移動時從另一執行緒存取該 handle。

每種順序測四條路徑，分別為 `capture`、型別化 `read_batch`、映像 `read_image_batch`
及 `get_last()` 使用的底層 `read(latest=true)`。前三者的預期操作為 `Next`，最後為 `GetLast`。

| 讀取恢復時的狀態 | 交付要求 | 修正前實際結果 | 次數 |
| --- | --- | --- | ---: |
| closing，已標記 closed，退訂仍持鎖 | Closed，保留原操作 | OperationInProgress，原操作 | 80/80 |
| retired，退訂已完成，收到中央 ACK | Closed，保留原操作 | Closed / Refresh | 80/80 |
| stats，查詢統計持鎖，訂閱有效 | 成功 | OperationInProgress，原操作 | 80/80 |
| reader，另一筆 get_last 正在受保護複製 | OperationInProgress，保留原操作 | 符合要求 | 80/80 |

`retired` 的錯誤碼已是 Closed，Context 能略過它。其缺口是取得鎖後仍呼叫
`refresh()`，直到發現本機拓樸已移除才返回，丟失原操作。`closing` 和 `stats` 才是這組
會中斷 pump 的路徑。兩者在 [message_bus.cpp](src/message_bus.cpp) 競爭同一把操作鎖。
原始 Windows 和 WSL 現場沒有記下當時持鎖者，不能從此次重現倒推每一次歷史失敗。

案例另查核關閉狀態、實際錯誤鏈、受阻後同一筆資料仍可讀、游標不重複消費、
最後一筆退訂 ACK 及預留回到空集合。既有 `test_lazy_copy_race` 另驗證複製在先時，
退訂等到複製完成，未提前交回 Reader 資源。

### 組態和重跑

沿用 [App 復原驗收環境](../module_system/INSTANCE_JOURNAL_VALIDATION.md)，
Ryzen 7 5700X3D、Ninja、工作樹基於 `6382371`。Windows 11 x64 10.0.26300.9974，
MSVC 19.51.36257／STL 14.51.36231、CMake 4.3.2。WSL2 Ubuntu 24.04.5，
GCC 13.3／libstdc++6 14.2、CMake 3.28.3。未執行 macOS。

| 組態 | 各輪新增案例符合契約 | 各輪新增案例未符合 | 既有相關回歸 |
| --- | ---: | ---: | ---: |
| Windows Debug | 4/16 × 5 | 12/16 × 5 | 5/5 |
| Windows Release | 4/16 × 5 | 12/16 × 5 | 5/5 |
| WSL Debug | 4/16 × 5 | 12/16 × 5 | 5/5 |
| WSL Release | 4/16 × 5 | 12/16 × 5 | 5/5 |

320 次的實際分類與上表一致。新增測試按交付契約斷言，原樣註冊，沒有反轉退出碼或停用。
修正前每輪 12 項失敗。四組 Ninja 指令均只有測試版
`message_bus.cpp` 定義 `VINC_MESSAGE_BUS_TESTING`，正式 client 靜態庫未檢出新增的三個停點名稱。

使用已啟用測試的建置目錄，第二條指令獨立執行五次，保留每一輪的輸出及退出狀態。
既有回歸另外執行一次。

```sh
cmake --build <build> --config <config> --target message_bus_cleanup_tests vinc_message_bus_client
ctest --test-dir <build> -C <config> --no-tests=error -V -R "^message_bus[.]subscriber_race[.]"
ctest --test-dir <build> -C <config> --no-tests=error -V -R "^message_bus[.](cleanup|lazy|images|counter_registration|subscriber_demand)$"
```

本機輸出為 `build/lazy-one/sub-{d1,r1}-{win,lin}-tests*.log` 和相同前綴的
`-controls.log`。首輪無數字尾碼，後四輪為 2 至 5。未測全專案、效能或部署。

<a id="stage-2"></a>
## 第二階段，2026-12-15，退訂與讀取

[try_begin_read](src/message_bus.cpp) 統一批次擷取與訊息讀取的准入順序。
先排除空的或已關閉的 core，嘗試取鎖後再次檢查關閉標記。退訂先標記關閉才取鎖，
所以它仍持鎖或已完成時，讀取都能保留原操作回 `Closed`。只有仍有效的訂閱未能取鎖時
才回 `OperationInProgress`。通過檢查才呼叫 `refresh()`，該步驟真正的故障仍原樣傳遞。
成功時鎖交由呼叫端保持到批次擷取或讀取結束。中央 ACK、複製保護與 pump 錯誤政策均未更動。

沿用第一階段的 Windows、WSL Debug／Release 建置和四條讀取路徑。每個組態各跑五輪，
共 320 次。測試先以初始擷取確認能觀測到來源更新，再以執行緒獨立的旗標查核競爭中的讀取。

| 情境 | 實測分類 | 符合交付契約 |
| --- | --- | ---: |
| 退訂持鎖 | Closed / Next 或 GetLast | 80/80 |
| 中央已確認退訂 | Closed / Next 或 GetLast | 80/80 |
| 另一讀取正在複製 | OperationInProgress / Next 或 GetLast | 80/80 |
| 統計持鎖 | OperationInProgress，仍待修正 | 0/80 |

兩種退訂的 160 次都未進入 `refresh()`。四組態每輪由 4/16 進步到 12/16。
每輪 CTest 仍回非零，四個失敗項都是 `.stats`，保留原先成功讀取的要求。
額外回歸每組態 11/11，合計 44/44。包含第一階段五項、來源加入與移除、
回收 ACK 前後的請求期限及兩種來源補查結果。受保護複製先取得資格時，
`test_lazy_copy_race` 仍確認退訂等待複製結束，中央回收後預留為空。

建置及受控案例沿用第一階段命令。額外回歸的篩選式如下。

```sh
ctest --test-dir <build> -C <config> --no-tests=error -V -R "^message_bus[.](cleanup|lazy|images|counter_registration|subscriber_demand|control_plane[.](retired-source|confirmed-source|topology-attach|topology-detach|timely-request|expired-request))$"
```

四組均核對 Ninja 編譯指令與正式 client 靜態庫，測試停點及觀測旗標只在私有測試建置使用。
本機輸出在 `build/lazy-one/sub-{d2,r2}-{win,lin}-tests*.log` 及同前綴的 `-controls.log`。
本階段未執行 macOS、4,000 Topic 應用整合、全套 CTest 或效能對照。
結果限定於受控的本機讀取與退訂交錯，未對歷史事故逐筆歸因。

<a id="stage-3"></a>
## 第三階段，2026-12-15，統計與讀取

[SubscriberCore](src/message_bus.cpp) 每筆訂閱增加一把本機 `std::mutex`。
資料操作仍先取得 `operation`，增減本機來源、清除來源、記錄覆蓋或超量略過時
才取得 `statistics`。查詢只取後者，同一次複製累計和各來源計數。
一般成功讀取若來源不變且沒有缺口，完全不取統計鎖。兩個真正的資料操作仍互斥。

每次確認缺口都一起更新來源和累計，再由原操作持有人更新共享 Reader 計數和游標。
快照只反映本機已確認的狀態，可能落在同一批次的兩次更新之間。
它不提供跨訂閱或與中央取樣同步的交易。來源移除後只保留累計，不保存退役清單。
取樣仍需按來源數配置及複製向量，這段期間計數或來源變更可能等待。
統計鎖不跨越 Reader 複製、解碼、控制請求或等待回收 ACK。

### 正確性

沿用第二階段的 Windows、WSL Debug／Release。四組首輪的 16 個競爭案例、
`subscriber_statistics`、`lazy` 和 `images` 各 19/19 通過。以下另計重跑，未加上首輪。

| 測試 | 四組各五輪 |
| --- | ---: |
| 取樣持鎖時，既有來源的擷取、型別讀取、映像讀取與最新值均成功 | 80/80 |
| 退訂仍持鎖或已完成，保留原操作回 Closed 且未更新來源 | 160/160 |
| 真正重疊的資料操作回 OperationInProgress | 80/80 |
| 持續取樣、覆蓋、來源換代及超量略過 | 20/20 |

每組另跑第二階段的 11 項回歸一次，合計 44/44。核對正式 client 靜態庫及 Ninja 指令，
四組均只有私有測試版本使用 Subscriber 停點。

- `subscriber_statistics` 在背景持續取樣，前景每輪發三筆、讀回兩筆。連續 256 輪確認取樣有進展、
  累計不倒退且與來源分項相符。停止取樣後退役來源，再建立同名 Publisher。
  新 ID 遺失一筆時總數為 257，新來源只記一筆。退訂後保留 core 查核來源清空、總數仍在及 Journal 預留歸零。
- 另驗證超量的最新值回容量錯誤，批次略過同一筆只計一次。`images` 重讀損壞映像時保留解碼失敗，
  不重複累計先前的覆蓋。`lazy` 暫停在受保護的複製期間，確認統計查詢先完成，退訂仍等複製結束。

建置命令與 11 項回歸篩選式沿用前兩階段。以下第一條執行一次，第二條獨立執行五次。

```sh
ctest --test-dir <build> -C <config> --no-tests=error -V -R "^message_bus[.](subscriber_race[.]|subscriber_statistics$|images$|lazy$)"
ctest --test-dir <build> -C <config> --no-tests=error -V -R "^message_bus[.](subscriber_race[.]|subscriber_statistics$)"
```

本機輸出在 `build/lazy-one/sub-{d3,r3}-{win,lin}-{tests,race1…5,controls}.log`。
本階段未執行 Context 大量退訂、完整 CTest、SDK 部署或 macOS 原生驗收。

### Release 成本對照

使用[私有測試執行檔](tests/cleanup_tests.cpp)的 `message_bus_cleanup_tests subscriber-cost`。
先以第二階段實作建置，保留執行檔，再以相同測量程式重建第三階段。
使用第一階段的工具鏈，一個 Lazy Publisher、一個 Subscriber、兩格 RingBuffer、
同一份 Frame。先完成映射，每項暖身 1,000 次，再計時 30,000 次。測量期間沒有統計取樣者。
每輪兩版各跑一次，逐輪對調先後。表中為各輪平均耗時的中位數，單位 ns／次。
正百分比表示耗時增加。

| 操作 | Windows 預設排程，10 輪 | Windows 固定 CPU 4，20 輪 | WSL 預設排程，10 輪 | WSL 固定 vCPU 4，20 輪 |
| --- | ---: | ---: | ---: | ---: |
| 擷取邊界 | 429 → 431 (+0.4%) | 399 → 415 (+4.0%) | 139 → 157 (+13.7%) | 162 → 164 (+1.3%) |
| 型別化 get_last | 3,299 → 3,515 (+6.6%) | 3,819 → 3,610 (−5.5%) | 1,901 → 1,877 (−1.3%) | 1,968 → 1,966 (−0.1%) |
| 發一筆、擷取、收一筆映像 | 4,755 → 4,871 (+2.5%) | 5,283 → 4,992 (−5.5%) | 2,216 → 2,391 (+7.9%) | 2,342 → 2,337 (−0.2%) |
| 發三筆、擷取、收一筆映像 | 8,734 → 9,134 (+4.6%) | 9,361 → 9,789 (+4.6%) | 3,785 → 3,932 (+3.9%) | 4,224 → 4,032 (−4.5%) |

兩輪 Windows 持續覆蓋都增加約 4.6%，第五階段再看應用層成本。
一般交付的差異隨排程改變，不推論跨平台固定加速或零成本。
這裡包含私有測試停點，沒有量測跨程序延遲分位數或整體 pump 負載。
Windows 首次在沙箱內建立測試 Socket 遇到 WinSock 10013，未進入計時。
首次設定 CPU 親和性時腳本的 Windows handle 寬度有誤，修正後才開始固定 CPU 取樣。
兩輪原始輸出分別為 `build/lazy-one/sub-{ab3,pinned3}-{win,lin}.log`。

<a id="stage-4"></a>
## 第四階段，2026-12-15，Context 與應用整合

沿用第一階段工具鏈，Windows 與 WSL2 Ubuntu 24.04 的 Debug、Release 均重建測試 Host、
Plugin 和相關 Bus 程式庫。這輪只改測試及文件，沒有修改 Runtime、公開 API 或產品期限。

### 退訂與立即同名重訂

[Context 測試](../module_system/tests/context_capacity.cpp)由真實中央啟動 Manual Module。
同一 Module 內的應用執行緒管理訂閱，另一條執行緒持續對保留的 handle 取樣，
結束取樣並 join 後才關閉該 handle。三種派送方式分別是 `pumpOnce()` 配合
`waitForWork()`、序列 `pumpLoop()` 和兩個 Topic worker 的 `pumpLoop()`。

| 每批退訂數 | 逐筆 close | 容器 clear | 測試方式 |
| ---: | ---: | ---: | --- |
| 141 | 12/12 | 12/12 | 三個 CTest 案例，各驗兩種退訂方式 |
| 1,024 | 12/12 | 12/12 | 同一執行檔的規模案例 |
| 4,000 | 12/12 | 12/12 | 同一執行檔的規模案例 |

共 72 次交接，每格涵蓋兩平台、兩組態和三種派送。每批只有切換中的 Topic 有 Publisher，
另有一個不退訂的活躍 Topic。這裡測的是登記量，全部來源同時活躍的負載另列於下。

1. 暫停已進入的舊 callback，追加第二筆訊息。應用執行緒先關閉該筆訂閱或直接清空整批。
   下一個控制請求就是同名 `NewOnly` 訂閱，中間不查詢中央、不補做 pump。
2. 確認中央只有一筆新登記。第三筆送出後才解除舊 callback 的停點。
   舊 callback 只執行一次，新 callback 在舊工作完成後只收到第三筆，並自行 `close()`。
   逐筆關閉組另將其餘訂閱逐一關閉。核對中央首、中、尾的登記均已消失。
3. 保留的 Topic 依序收到三筆。兩個 worker 時，舊 callback 返回前就必須收到第二筆。
   序列模式允許等待該 callback 返回。確認統計取樣有進展，中央沒有重啟 Module，
   最後正常退出且未留下主要或清理故障。

重跑時先建置 `module_context_tests`。以 `ctest -N -V` 列出的相同執行檔與 Plugin
絕對路徑執行後三條命令，每條均包含 1,024 和 4,000 筆。個別交接停點上限 15 秒，
規模案例由父端等待最多 240 秒，本次外層每條 270 秒。

```sh
ctest --test-dir <build> -C <config> -V --no-tests=error -R "^module[.]subscriber_churn[.]"
module_context_tests <plugin> churn-once-scale
module_context_tests <plugin> churn-serial-scale
module_context_tests <plugin> churn-parallel-scale
```

### 相關回歸

- 四組各 20/20，共 80/80。包含 Context、同名交接、平行派送與停止、映像訂閱、141 筆跨程序路由回收、
  Lazy、統計、預算與映射失敗、App 崩潰後同名復原及另一 App 繼續收發、Journal 復原和 Recorder。
- 兩平台 Release 另以 `bag.catalog` 相同命令將最後的 65 改為 1025。
  指定錄製 2 筆，全部錄製驗證 SQLite 內 1,027 筆內容，包含後加入及重建的 Publisher。
  受阻的訂閱形成一次缺口並恢復。獨立的過載案例精確記到 6 筆 Bus 覆蓋。
- Windows CPython 3.13.12、WSL CPython 3.12.3 各以啟用 Python 的 Release 建置通過
  `module.python`、`module.python_services`、`module.python_parallel`。
  [平行測試](../module_system/python/tests/parallel_common.py)在首筆回覆 callback 等待 Shell
  放行時，由協調端查兩個 Topic 的統計，驗證單一來源和零遺失。
  這六項未在 Python 下重跑 C++ 的大量退訂矩陣。

```sh
ctest --test-dir <build> -C <config> -V --no-tests=error -R "^(module[.](context|context_capacity|context_wait|context_turnover|parallel|parallel_images|parallel_stop|parallel_image_stop|instance_journal_recovery)|bag[.](storage|loop|catalog|module)|message_bus[.](shared_budget|budget_mapping_failure|app_restart_isolation|release_routes|lazy|images|subscriber_statistics))$"
```

### 4,000 個活躍 Topic 與並行取樣

由既有建置重新安裝 SDK 到空目錄，搬移 SDK，外部 [ScaleApp](../module_system/tests/context_scale/README.md)
以 `find_package` 建置。搬移 App 並隱藏 SDK 和消費端建置目錄再執行。WSL 的測試子 Shell
將 FD 軟上限設為 32,768。這輪沿用框架建置目錄，第五階段再從空目錄建置框架。

```sh
python run.py <app> <active> --topics 4000 --workers 0 --sample-stats
python run.py <app> <active> --topics 4000 --workers 2 --sample-stats
python demand.py <app> <lazy>
```

下表每格為一次執行的完整掃描次數及突發階段 p99。掃描包含最後與 callback 快照逐一核對的那次。
每次都有額外取樣工作，缺少同條件未取樣對照，不能從這組數據推論鎖成本或 worker 加速比。

| 平台與組態 | 序列掃描次數 | 序列 p99 (ms) | 雙 worker 掃描次數 | 雙 worker p99 (ms) |
| --- | ---: | ---: | ---: | ---: |
| Windows Debug | 400 | 1,151.37 | 371 | 572.89 |
| Windows Release | 412 | 38.23 | 399 | 57.76 |
| WSL Debug | 825 | 291.11 | 837 | 242.49 |
| WSL Release | 744 | 9.01 | 786 | 88.10 |

- 8/8 各收到稀疏 1,000 筆和突發 16,000 筆，兩段零遺失。刻意阻塞單一 Topic 後，
  256 筆中有 248 筆遭覆蓋，主執行緒的統計與 callback 快照相符。雙 worker 組在放行前仍有其他 Topic 進展。
  兩端關閉成功，App 結束後各自的 Journal 均為空。本輪沒有重現歷史稀疏中斷，原因仍待獨立查證。
- 四組均通過 Eager 142、Lazy 142 和 Lazy 4,000 選 142。最後一組兩輪各產生 426 筆資源紀錄，
  額外 Reader 超出預算時被拒絕，退訂後紀錄回到零。

<a id="stage-5"></a>
## 第五階段，2026-12-15，交付回歸與成本

沿用第一階段工具鏈。Windows 和 WSL2 共用同一台實體主機。兩邊各用空的
Debug、Release 建置目錄與獨立的暫存或 HOME 目錄。WSL 測試程序的 FD 軟上限是 32,768。
使用專案既有期限，不重試到通過為止。完整回歸與其他 SDK 建置有重疊，不拿這段期間的
效能數字估算正式成本。

### 完整回歸與 SDK 搬移

| 系統 | Debug 首輪 | Release 首輪 |
| --- | ---: | ---: |
| Windows | 212/213 | 213/213 |
| WSL2 Ubuntu 24.04 | 225/225 | 225/225 |

CTest 首輪共 875/876。每組的 16 個受控競爭案例、統計測試和 3 個 Context 交接案例均通過，
共 80/80，已包含在首輪。四組均通過 SDK 安裝、搬移、Recorder 及外部消費端驗收。
四組各自加跑 `sdk.multi_app` 與 `sdk.installed_python`，共 8/8，另計。

Windows Debug 的 `sdk.system_apps` 在第一個 App 等待 UI 啟動時失敗。SystemA 設定為
31411，框架 Log 為 `BindFailed`，進入 `RestartWaiting` 並被限速。尚未執行第二個 App
刻意爭用同一埠的步驟。WSL 的外部 SDK 測試也在相近時間使用 31411，但沒有當時
Windows 監聽者的 PID，無法證明是同一個原因。另跑的 Windows ScaleApp 使用 11239。
待其他測試結束、確認當下無 31411 監聽者後，在同一 Debug 建置目錄單獨重跑
`ctest --test-dir <build> -C Debug -R "^sdk[.]system_apps$" --output-on-failure`，1/1 通過。
此時已完成 Python SDK 測試配置，仍使用原 SystemA／B 測試與預設埠，未改綁定政策。

檢查四組 Ninja 的 `message_bus.cpp` 編譯指令，只有 `message_bus_cleanup_tests` 使用
`VINC_MESSAGE_BUS_TESTING`。逐一查核搬移 SDK 的 client 靜態庫、ScaleApp 執行檔及
原生 Plugin，未檢出 `before_subscriber_lock`、`during_subscriber_retire`、
`during_subscriber_stats` 或 `subscriber_refreshed`。Windows 查兩份 client（含 Python），
WSL 查一份共用 client。檢查腳本首次錯把 Windows 的庫數量套到 WSL，在安裝前中止，
修正腳本後才完成檢查，沒有調整產品建置。

### 重跑方式

每個組態先執行以下命令。第二次配置沿用同一目錄，指定該平台已安裝且具備開發檔的
Python，只補執行新增的兩項 SDK 整合測試。

```sh
cmake -S src -B <build> -G Ninja -DCMAKE_BUILD_TYPE=<config> -DVINC_INSTALL_SDK=ON -DBUILD_TESTING=ON
cmake --build <build> --parallel 6
ctest --test-dir <build> -C <config> --no-tests=error --timeout 300 --output-on-failure
cmake -S src -B <build> -DVINC_TEST_SDK_PYTHON_EXECUTABLE=<python>
cmake --build <build> --parallel 5
ctest --test-dir <build> -C <config> --no-tests=error --output-on-failure -R "^sdk[.](multi_app|installed_python)$"
```

<a id="sparse-timeout"></a>
### Windows Debug 稀疏交付逾時

4,000 個訂閱、雙 worker、`--sample-stats`。稀疏階段只有前 10 個 Topic 各自發布一筆暖身，
再以 20 ms 週期各發 100 筆。此時尚未開始大量退訂。Windows 與 WSL 都有其他建置或測試在執行。

| 案例 | 90 秒時已收到（含暖身） | 可核對的證據 |
| --- | ---: | --- |
| Windows Debug 首輪 | 897/1,010 | pump 尚未退出，對方尚未報錯，無逐 Topic 統計 |
| 同一份執行檔與參數，換空目錄重跑 | 612/1,010 | 同上 |
| 隔離診斷副本，前兩次 | 1,010/1,010 | 兩次都跑完突發、過載及收尾 |
| 隔離診斷副本，第三次 | 970/1,010 | 每個 Topic 各交付 97 筆，遺失 4 筆，最後序號 101 |

診斷副本在原逾時分支才讀十筆統計，等 pump 執行緒 join 後才讀 callback 寫入的容器。
暖身已在前一段清空，故各 Topic 的總交付數為當下容器大小加一。每個 Topic 都有一個來源、
4 次覆蓋事件。970 筆交付加 40 筆覆蓋正好等於 1,010 筆。這次觀察到的等待原因是測試仍在
等已遭覆蓋的訊息。保留零遺失斷言，未延長期限、加大 RingBuffer 或將覆蓋算成交付。

這三次失敗都先報 `delivery interrupted`，之後才在關閉時印出 `Drain` 等待逾時，
最終全部程序退出且 Journal 為空。診斷結果無法還原先前缺乏分項資料的失敗，
也未證明造成覆蓋的排程原因。不得據此宣稱 Windows 與 WSL 過往的中斷都已定位。

其他建置及測試結束後，單獨執行原 Windows Debug 雙 worker、同一組參數與 UI 埠，
另開空目錄，收齊稀疏 1,000 筆和突發 16,000 筆，刻意過載階段遺失 248 筆符合預期。
Windows Debug 的序列兩組及雙 worker 無額外取樣組首輪均通過。WSL Debug 四組首輪均通過。

### Release 對照條件

依 [ScaleApp 重跑方式](../module_system/tests/context_scale/README.md)安裝、搬移 SDK，
以外部專案建置並搬移 App，執行時原 SDK 路徑和消費端建置路徑均已移走。
每次用新的輸出目錄，分別傳 `--topics 4000 --workers 0` 與 `--topics 4000 --workers 2`。
等其他驗收結束後才開始計時。兩平台依序測量，未綁核。

- **舊**為第二階段，已有退訂准入修正。只在隔離 SDK 以相同編譯選項將原版
  `message_bus.cpp` 和同一個 RingBuffer 物件重新封裝成 client 靜態庫。
  原版來源 SHA-256 為 `c3edfd0813ffcae03cb40ea76c8f3fb7d956bcb1db910636e8f593a04033a967`。
  不加背景掃描，因第三階段前取樣和讀取會衝突。
- **新**為目前 client，和舊版一樣只在各 Topic 最後一次預期 callback 讀取統計。
- **掃描**使用和「新」相同的執行檔，另加 `--sample-stats`。Manual 主執行緒每次等待交付時
  先讀全部 4,000 筆統計，再等 10 ms，實際週期包括掃描時間。

每種 worker 設定各跑三輪，順序為「舊、新、掃描」「新、掃描、舊」「掃描、舊、新」。
表列三輪各指標的中位數，沒有合併樣本重算分位數。完整負載為一次 16,000 筆突發。
吞吐以首筆發送至最後 callback 入口計算，延遲包含排程與複製。CPU 是 Reader 全部執行緒的
程序時間，突發欄包含同步與收集結果。稀疏階段約兩秒，只有十個活躍來源。
記憶體為突發結束當下的工作集或 RSS，非尖峰。退訂為逐一關閉 4,000 個 Reader 並等待 ACK。
Windows 短時 CPU 受計時粒度影響，三輪不足以推論可靠的加速比或延遲保證。

### 4,000 個 Topic

| 平台 | 派送 | client | 千筆／秒 | p50 ms | p99 ms | CPU ms 突發／稀疏 | MiB | 退訂 ms |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows | 序列 | 舊 | 155.6 | 29.94 | 59.56 | 109／797 | 70.09 | 1,881 |
| Windows | 序列 | 新 | 158.6 | 27.00 | 53.60 | 109／625 | 70.25 | 1,885 |
| Windows | 序列 | 掃描 | 162.6 | 21.11 | 37.98 | 109／906 | 70.36 | 1,882 |
| Windows | 雙 worker | 舊 | 145.4 | 41.92 | 58.91 | 234／531 | 71.73 | 1,966 |
| Windows | 雙 worker | 新 | 139.2 | 42.36 | 61.02 | 313／891 | 71.85 | 1,978 |
| Windows | 雙 worker | 掃描 | 144.1 | 42.03 | 57.81 | 313／438 | 71.88 | 1,957 |
| WSL | 序列 | 舊 | 200.2 | 3.58 | 9.36 | 141／325 | 94.19 | 1,633 |
| WSL | 序列 | 新 | 199.7 | 4.24 | 9.51 | 146／327 | 94.32 | 1,644 |
| WSL | 序列 | 掃描 | 191.8 | 3.95 | 7.40 | 156／346 | 94.22 | 1,636 |
| WSL | 雙 worker | 舊 | 146.3 | 66.75 | 81.70 | 263／870 | 95.76 | 1,723 |
| WSL | 雙 worker | 新 | 135.3 | 71.84 | 90.66 | 299／883 | 95.84 | 1,712 |
| WSL | 雙 worker | 掃描 | 129.0 | 75.21 | 94.92 | 281／912 | 95.92 | 1,678 |

36/36 完成交付與過載核對。每次掃描組全程執行 376 至 393 次（Windows）或 738 至 798 次（WSL），
含最後一次核對。兩平台各 18 次，Reader 的活躍 handle／FD 比閒置增加 8,000，
退訂後 500 ms 均回到閒置基準。Writer 的關閉列也回到起始值。每次正常退出、當代 Journal 為空，
下一次啟動後前一代 Journal 消失。這些是取樣點，無法排除所有洩漏。

這個負載的 callback 只做很少的工作，雙 worker 的吞吐沒有高於序列。兩者仍有進度保證上的差異，
雙 worker 在單一 Topic 阻塞時仍能派送其他 Topic。Windows 稀疏階段部分程序 CPU 讀數為零，
跨輪波動大，無法由此推論掃描節省 CPU。

WSL 雙 worker 未加掃描的首批三輪，新版突發 p99 都比舊版高。另以相同執行檔和工作量，
交替先後順序加跑六對，12/12 完成，FD 回到基準且 Journal 清空。舊版與新版的 p99
中位數分別為 94.96 和 92.92 ms，吞吐為 129.9 和 128.6 千筆／秒，Reader CPU 為
291.2 和 294.7 ms。逐對比較 p99，新版三次較慢、三次較快，範圍為 −19.5% 至 +16.9%。
首批增幅未穩定重現。兩批分開保留。

### 每輪覆蓋一筆的獨立對照

為核對[第三階段](#stage-3)量到的 4.6% 增幅，在隔離的 ScaleApp 副本使用正式 SDK client，
由兩個 Module 分別發布和接收。256 個 Topic 各有 8 格。每輪先讓全部 Publisher 各寫 8 筆或
9 筆，再通知 Reader 計時。兩種負載交替，分別代表沒有覆蓋及每個 Topic 各覆蓋一筆。
每輪恰好一次 `pumpOnce()` 處理 2,048 筆。核對來源、序號、各 Topic 筆數及累計遺失，
只計派送時間，不含填充、程序間同步或事後查統計。

每次程序跑 64 輪，略去最初 4 輪，分別取剩下 30 輪的中位數。兩版各跑 6 次，每對交替先後。
以下再取六次的中位數，單位 ms／輪。每組另有一次驗證流程的試跑，未計入。

| 平台 | 每 Topic 覆蓋筆數 | 舊 | 新 | 變化 | 六對中新版較慢 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows | 0 | 5.294 | 5.385 | +1.72% | 3 |
| Windows | 1 | 5.383 | 5.375 | −0.15% | 3 |
| WSL | 0 | 2.631 | 2.703 | +2.75% | 6 |
| WSL | 1 | 2.611 | 2.701 | +3.44% | 5 |

Windows 這次沒有重現相同幅度。WSL 即使沒有覆蓋也較慢，不能將整體差異都歸給遺失計數的鎖。
這組使用跨程序型別化 callback，和第三階段單一來源的映像讀取不能直接互換。

### 證據範圍

本機 `build/lazy-one/s5-*` 保留 CTest 日誌、JUnit XML、SDK 檢查、失敗及隔離重跑。
兩平台各自建置根目錄下的 `result5Rfirst` 和 `result5Rgapcost` 分別是完整負載及覆蓋對照，
WSL 另有 `result5Rwslrepeat`。Windows 的 `result5Dcheck`、`result5Dretry`、
`diag5D/data3` 和 `result5Disolated` 分別保留原始、重跑、逐 Topic 診斷和單獨執行的證據。
首次診斷啟動腳本使用錯誤的 Python 關鍵字，在啟動 App 前中止。修正啟動方式後才取得三次診斷資料。

一般規模測試及掃描選項在儲存庫內。舊版 client、額外覆蓋探針與失敗診斷副本只在本機，
不隨 SDK 交付。後續 Apple Silicon 同版回歸、搬移 SDK、統計取樣與稀疏逐筆重測見 [macOS 報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

<a id="sparse-trace"></a>
## 稀疏傳送診斷，2026-12-15

沿用上述工具鏈和第五階段 Debug／Release SDK，以新目錄重新建置並安裝外部
[ScaleApp](../module_system/tests/context_scale/README.md)。只更動測試與分析器。每次執行使用獨立的
狀態目錄，依組態分配 UI 測試埠。單一 Publisher 對應一個 Topic，10 個活躍 Topic 各 1 筆暖身及 100 筆
定期傳送，目標週期 20 ms、每個環形緩衝區 8 格、每段等待上限 90 秒。通過仍須全數送達。
本輪數據含固定大小的時間紀錄及發布成功後一次讀鐘，不與舊版做微小效能差異比較。

### Windows Debug 負載下的原始失敗

4,000 個訂閱、2 個 Worker、`--sample-stats`，與建置重疊。發布端 1,010 筆成功，
接收端 994 筆，逐 Topic 共記到 16 筆遺失、16 次覆蓋。10 個 Topic 仍各有一個來源、
最後序號均為 101，沒有超大訊息。逾時時 pump 未退出。先出現 `delivery interrupted`，
之後才有收尾的 `Drain` 逾時，最終全部退出，Journal 清空。保留這筆失敗。

- 十個 Topic 的定期發布間隔為 12.555–33.301 ms，單次 `push()` 前後最大間距 0.714 ms。
  收到的訊息按序號每十輪分組，前面三組的延遲中位數依序為 44.13、107.00、141.10 ms。
- 缺少的序號集中在 21、27、30。對每筆缺號 N，利用同一 Topic 的 Writer 時間軸找
  N+8 成功返回的時刻。16 筆全都落在缺口前後兩次 callback 入口之間，
  且比後一次入口早 0.572–14.877 ms。這是返回時間的觀測值，不能當成精確的槽位改寫時刻。
- 缺口前一筆訊息到達時已等待 123.14–152.40 ms，再隔 15.64–59.12 ms 才進入下一次
  callback。當接收端已有積壓時，即使沒有一次停滿 160 ms，也會來不及讀取即將重用的槽位。
  例如 `scale/0` 的第 20 筆已等 132.07 ms。再過 54.46 ms，第 29 筆成功返回。
  2.37 ms 後進入的 callback 已是第 22 筆，第 21 筆遭覆蓋。

本次可定位到接收進度落後及實際覆蓋。建置負載、排程器掃描、OS 排程及額外統計各自占多少，
仍須分段量測。無法回推[先前缺少逐筆資料的中斷](#sparse-timeout)。

### 受控驗證

另在隔離的 Release 測試副本使用 256 個訂閱、兩個 Worker、`--sample-stats`。
Writer 完成第一輪後，等 `scale/0` 的第 2 筆 callback 進入。該 callback 等 Writer 送完
第 14 筆才可離開。中間至少送入 12 筆，8 格至少會覆蓋 4 筆。其他 Topic 正常派送。
原測試沒有加入停點，未加大容量、調整週期或縮短逾時。

| 平台 | 交付（含暖身） | 缺號（僅 scale/0） | 覆蓋事件 | 最大 callback 間隔 |
| --- | ---: | --- | ---: | ---: |
| Windows | 1,005 / 1,010 | 3–7 | 1 | 264.23 ms |
| WSL | 1,006 / 1,010 | 3–6 | 1 | 243.08 ms |

Windows 下一次 callback 入口前第 15 筆也已成功返回。覆蓋筆數和覆蓋事件數分開記錄。
兩邊其他九個 Topic 均各收到 101 筆，測試皆照預期報 `delivery interrupted` 並退出失敗。
收尾完成且 Journal 清空。只用這組驗證診斷和零遺失判定，不拿它估計正常負載下的發生率。

### 同機對照與限制

沿用 ScaleApp 的 `run.py`，按表指定 `--topics`、`--workers`，掃描欄「有」加
`--sample-stats`。每列每平台各一次，使用新結果目錄。兩平台一般對照循序執行，WSL 前段
與 Windows 受控案例等待逾時的窗口重疊。12/12 均通過稀疏、全量、刻意過載與收尾檢查。
表內均為 **Windows / WSL**，閒置核心數取無 Publisher 時約兩秒 Reader 程序 CPU 時間
除以牆鐘時間。0.00 是短窗口的計時讀數。p99 是每組收到的 1,000 筆定期訊息的端到端延遲。

| 組態 | 訂閱 | Worker | 掃描 | 閒置核心數 | p99 ms | 最長同 Topic callback 間隔 ms |
| --- | ---: | ---: | --- | --- | --- | --- |
| Release | 4,000 | 0 | 有 | 0.08 / 0.08 | 4.66 / 0.67 | 36.48 / 20.42 |
| Release | 4,000 | 2 | 有 | 0.69 / 0.43 | 3.07 / 3.14 | 35.06 / 20.98 |
| Debug | 256 | 2 | 有 | 0.00 / 0.12 | 2.32 / 1.31 | 33.33 / 20.77 |
| Debug | 4,000 | 0 | 有 | 0.82 / 0.48 | 58.43 / 13.82 | 51.78 / 30.61 |
| Debug | 4,000 | 2 | 有 | 2.00 / 1.53 | 60.51 / 8.96 | 36.25 / 25.58 |
| Debug | 4,000 | 2 | 無 | 1.98 / 1.58 | 58.93 / 17.73 | 38.42 / 29.16 |

另兩次建置期間的 Debug 測試用 4,000 個訂閱、兩個 Worker 與額外掃描。Windows 失敗見上文。
WSL 收齊 1,010 筆，定期傳送 p99 為 121.44 ms，最大延遲 122.08 ms。建置工作量未固定，
不能直接比較 OS，也不能從單次讀數推定額外掃描的影響。額外統計在閒置窗口結束後才開始。

兩平台共 16 次均確認程序退出及 App Journal 清空。本機 `build/sparse1/results/{win,lin}`
保留 CSV 和日誌。以分析器重讀 16 組資料能重建相同摘要。另以缺檔、截斷列和無效 Topic
確認診斷失敗不蓋過原始測試例外。本輪只跑此測試專案，未重跑完整 CTest 或 macOS。

後續對照[先前的工作量紀錄](../module_system/CONTEXT_CAPACITY_VALIDATION.md#stage-4)，
優先量測全表掃描、排隊至取得執行機會、讀取到 callback 入口的時間分布。
保留通知漏接後的補查和退訂交接，另行評估排程方案。
