# TODO

本檔只保留尚未解決或已決定延後的事項；已完成項目的契約與驗證紀錄由所屬元件 README 維護。

2026-11-19 macOS 原生驗收已完成。Debug／Release 各通過來源功能 89/89、
來源 Python 7/7、乾淨 SDK 與搬移部署 5/5。Recorder、中央控制喚醒、
Topic 登記回收與 parallel pump 成本取樣見[本輪報告](src/vinc/sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。
Windows／WSL 驗收依各元件原報告追溯。

## Module System — App 啟動回收

- [ ] macOS 在同一提交原生重建 Debug／Release。記錄 OS、CPU、Xcode／Apple Clang、libc++、CMake、Python 與 FD 上限，使用獨立的絕對 HOME。執行完整 CTest、容量與 UI 回歸，特別核對私有目錄權限、連結拒絕、同名排他、異名不互讀、啟動與回收中斷、舊 view 和通知隔離，以及 A 重啟時 B 持續收發。
- [ ] 依[第四階段驗收](src/vinc/module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)跑 `instance_journal.py <worker> stress --repeat 10` 與 `history`，確認超過 65,536 個歷史前綴仍可啟動。另記啟動、預留、退役、FD 與永久標記占用。從空目錄重建 Release SDK，搬移並隱藏建置來源後驗證雙 App Recorder 換代、SQLite 內容、4,000 個活躍 Topic 的序列／雙 worker 與 Lazy 4,000 選 142，結束後檢查空 journal。保留首輪失敗及原設定重跑紀錄。

## Message Bus — Subscriber 並行

- [ ] [應用層成本](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-5)中，WSL 每批 256 個 Topic、2,048 筆派送，新版無覆蓋與有覆蓋各增加約 2.75% 和 3.44%。若要優化，先以相同工具鏈分段量測擷取、派送和遺失計數，避免直接歸因於統計鎖。

- [ ] macOS 用同一提交原生驗證[交付契約](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY.md)。記錄 OS、CPU、Xcode／Apple Clang、libc++、CMake、Python、FD 上限及實際調整。依[第五階段](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-5)從空目錄建置 Debug／Release，跑完整 CTest 與 Python SDK、多 App。隔離 HOME 和測試埠，保留故意撞埠案例及首輪失敗。核對正式 client 未啟用測試停點。
- [ ] macOS 依[第四階段](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-4)重跑三種派送方式、141／1,024／4,000 筆 close／clear 與同名重訂，補 Recorder 1,025 筆、Python 平行取樣與 Lazy 回收。用搬移的 SDK 建置並搬移 ScaleApp，原 SDK 和消費端建置路徑移走後，序列與雙 worker 各比較有無 `--sample-stats`。核對交付、248 筆預期覆蓋、其他 Topic 進展、退出、FD 和 Journal，記錄 CPU、吞吐、p50／p99、RSS 及退訂耗時。
- [ ] [稀疏傳送逐筆診斷](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#sparse-trace)已確認一次 Windows Debug 在建置負載下積壓，994 筆交付、16 筆覆蓋。[Release 隔離量測](src/vinc/module_system/PUMP_READINESS_VALIDATION.md)已拆出閒置排隊、整理、擷取與讀取成本。仍須在 Debug 固定發布負載，對照統計取樣與背景建置，追蹤各輪派送進度。保留零遺失斷言，不回推[早期中斷](src/vinc/module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)。macOS 重跑時保留兩端時間軸、來源統計和逐 Topic 摘要。

## Message Bus — Lazy Publisher

- [ ] WSL 首次訂閱到 callback 的 p99 在 Eager／Lazy 皆高於第二輪。補量註冊、需求同步、首次映射、發布及 pump 各段，見[三次對照](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6)。

- [ ] macOS 原生驗收[第六階段](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6)。同版重建 Debug／Release，跑完整 CTest、容量、前端及 installed SDK 搬移和雙 App 隔離。用[跨程序探針](src/vinc/module_system/tests/context_scale/README.md)跑 Eager／Lazy 142 筆及 Lazy 4,000 筆，核對兩輪啟用、額度拒絕、收發、退訂後名稱與預留回收。補測中央 CPU、RSS 與 FD，記錄原生工具鏈、資源上限、控制流量及延遲。無舊版基線時註明缺項，不套用其他平台數據。

- [ ] macOS 原生驗收[第五階段 UI、Python 與 SDK](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-5)。以 Plugin entry 30、Bus v10、查詢 v2 同版重建 Debug／Release，驗證舊版拒絕、UI 清單與 Graph 不增加訂閱、預覽啟用與逾時釋放、切頁取消與跨世代 Hz 重算。跑 Python 空 Loan、失效 view、退訂重借，以及乾淨 installed SDK 的 C++／Python 自訂訊息和搬移測試。記錄 OS、CPU、工具鏈與瀏覽器、實際結果及失敗紀錄。

- [ ] macOS 原生驗收[第四階段 Recorder](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-4)。用 Plugin entry 30、Bus v10 同版重建 Debug／Release，跑報告列出的 14 項回歸及 1,025 Topic 真實錄製。確認指定錄製、全錄、缺口與補訂、重新登記、警告限頻、各類遺失、SQLite 格式 3 讀回及資源回收。記錄系統、工具鏈、FD 軟硬上限、實際規模及失敗原因。舊版與純 Context 測試不能替代。

- [ ] macOS 原生驗收[第三階段 Lazy 配置與交接](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-3)。以 Bus v10、RingBuffer v4、Plugin entry 30 同版重建中央、Host、Plugin 和 Python 擴充，Debug／Release 跑前三階段測試。特別核對舊 Loan、計數封存、讀者複製中退訂、並行首訂、快速重訂、延後映射與批次回滾。確認舊映射仍在時新世代可用，釋放後無殘留。記錄工具鏈與結果。
- [ ] macOS 原生驗收[第二階段訂閱查詢](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-2)。使用上述最新協定一起重建 Host、Plugin 和 Python 擴充，跑同版 Debug／Release。確認無 pump 的快照補查、舊頁、單一 MID 多筆端點、讀者崩潰、分頁逾時與 Session 重用。記錄工具鏈與結果。
- [ ] macOS 原生驗收[第一階段 Eager 資源分離](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md)。同版 Debug／Release 重跑報告所列測試，核對 Subscriber 單獨存在時的計數延續、六種建立／映射失敗與預算復原。記錄工具鏈及 Release `eager-cost` 數據。這一步仍使用 Eager，不驗收 Lazy 啟用或按需回收。

## UI Topic 規模與 Bus 共享記憶體預算

- [ ] macOS 原生同版驗收。依[契約](src/vinc/ui/TOPIC_CAPACITY.md)與[第四階段報告](src/vinc/ui/TOPIC_CAPACITY_VALIDATION.md#stage-4)重跑 Debug／Release，核對預算調低、配置失敗清理及再註冊。用乾淨 SDK 驗證自訂訊息、搬移 App、雙 App 隔離及 257 個 Topic 的分頁、搜尋、預覽與 Graph。補上瀏覽器切頁取消、忙碌回覆與成本對照，記錄原生工具鏈及結果。舊版 Mac 驗收不涵蓋本次變更。
- [ ] macOS 原生[批次診斷驗收](src/vinc/ui/TOPIC_CAPACITY_VALIDATION.md#batch-integration)。Debug／Release 重跑 `message_bus.*`、`ui.*` 與[容量測試](src/vinc/ui/tests/capacity/README.md)。核對 4,001 筆受控資料、高扇出獨占一頁、逾時後 Session 可用，以及回收後摘要與精確查詢一致。以乾淨 SDK 搬移 TopicCost，驗證 257 筆共 17 頁、跨頁選取、空頁續查與預覽。切頁時載入中不能誤報失敗，記錄取消後 429 與重試結果。依同負載量測 128 個 Topic 的整頁 p50、Shell p95 與查詢次數，附工具鏈及原生結果。

## Bag Recorder：通用映像錄製

- [ ] UI 型別清單編譯成本另案審查：本輪 137 classes 的外部 App 在 MSVC 19.51 Release 的 `topic_monitor.cpp` 觸發 C1128，A/B fixture 兩組均加 `/bigobj` 才可完成大型清單建置。正式 UI 未改；見 [UI 待辦](src/vinc/ui/README.md#large-typed-catalogs)。這不是 Recorder runtime RAM 問題。

- [ ] Recorder 真實負載成本追蹤：Windows 1 KiB paced A/B 的 generic CPU 中位數較高但範圍重疊，WSL 未見同方向；原因未定位，24 次錄製內容／loss／退出驗證均通過。建議後續分段 profiling，不能把編譯節省外推成普遍 runtime 節省；見 [Bag 待辦](src/vinc/bag/README.md#驗證與待處理事項)。

## Module System：中央控制接收喚醒

- [ ] 釐清 WSL Debug 兩個 Bus 測試執行檔及對應 object 變成 0 bytes 的原因，並評估執行前原生產物檢查或明確完成證據（尚未實作）。原 70/70、95.21 s 含空檔誤判，不作完整驗收依據；重建後同版相關套件已實測 70/70、132.54 s，Windows Debug 另驗 23+1 項。功能補驗已完成，此項只追蹤產物完整性／驗收流程；不能把先前建置中斷直接認定為根因。原始紀錄與補驗邊界見[PR #35 更正](src/vinc/module_system/CONTROL_WAKEUP_VALIDATION.md#pr35-review-correction)。

- [ ] 外部應用另核對 callback 容量及 pin，保留原 491 筆／30 秒 Ready 條件，不以框架局部通過替代完整應用驗收。

## Context 大量訂閱與 Recorder 接續驗收

- [ ] macOS 原生驗收 [Pump 工作判斷](src/vinc/module_system/PUMP_READINESS.md)。[Windows／WSL 完整回歸與成本對照](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#delivery)已通過功能驗收。Mac 需補 Debug／Release 全套、乾淨 SDK 與 App 搬移。重點包含 `module.readiness.*`、`module.topic_scheduler`、`module.context_wait`、`module.parallel*`，開啟 Python 後補跑 `module.python_recording`、`module.python_parallel`、`module.python`、`module.python_services`、`module.python_messages`、`rpc.python`、`bag.storage`、`bag.module`、`bag.loop`、`bag.catalog` 及 1,025 Topic 錄製，並用 entry 30 原生重跑 Plugin 拒絕與隔離、Bus 來源換代、序列與雙 Worker 的 4,000 筆訂閱、10／4,000 個 Publisher、輪換活躍位置、收發成本、漏通知補查及退出回收，保留工具鏈、FD 額度與原始結果。
- [ ] [合併通知的尾端延遲](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#coalescing)。已移除舊提示表，正式版仍逐次通知。4,000 Topic 八端全量突發的最慢端單筆 p99，Windows 1.476 → 20.743 ms、WSL2 1.206 → 8.266 ms，整批反而更早到齊。[分段追蹤與重播](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#burst-backlog)已定位 Windows 主要等入列、WSL2 主要等 Worker 取件。[接收端排程複核](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#receiver-scheduling)已確認 CPU 競爭，減少鎖操作和喚醒仍無法穩定消除長尾。[離線對照](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#mmdd-offline)已測現行示範與舊錄製節奏。待補現行 MMDD 實機流量與視窗開啟時的處理成本，並在原生 Linux 核對八端發布落後。
- [ ] macOS 原生驗收 [Bus v10 單一共享通知旗標](src/vinc/module_system/PUMP_READINESS.md#coalescing)。Plugin entry 30 同版乾淨重建 Debug／Release，執行 `message_bus.notification_flag`、`message_bus.images`、兩種 restart isolation、`module.readiness.*`、平行停止及大量退訂。核對旗標交接、漏喚醒、直接通知降級、App 崩潰回收及 ABI 拒絕。用乾淨安裝並搬移的 SDK 比較直接與合併，256／4,000 筆訂閱、1／4／8／16 接收端。分開記錄突發與實際達速、p99／p99.9、收發 CPU、記憶體、FD、退出與遺失。
- [ ] macOS 原生以 Plugin entry 30 同版重建。依[整合報告](src/vinc/module_system/CONTEXT_CAPACITY_VALIDATION.md#stage-4)跑 Debug／Release Context、scheduler、平行停止、Bus、Python、乾淨 SDK 與搬移。用[跨程序測試](src/vinc/module_system/tests/context_scale/README.md)核對 256／1,024／4,000 筆、0／2 Worker、閒置與稀疏成本、全量派送、過載遺失、退訂重訂及退出回收。記錄 macOS、CPU、工具鏈、FD 額度、實際達成規模與原始數據。舊排程器的 Mac 證據不沿用。
- [ ] 追蹤 [WSL Debug 收尾](src/vinc/module_system/CONTEXT_CAPACITY_VALIDATION.md#stage-4)。256 筆序列案例曾於等待發布端關閉時中止，保留首個 pump／停止原因再判定，勿直接歸因於訊息遺失。

## 通知資源與定時發布（獨立待評估）

- [ ] **共用通知 Handle。** Windows 單一發布執行緒、4,000 個 Publisher 各通知相同 8 個接收 Module 時，依接收端共用後，通知目的端開啟次數從 32,000 降至 8，發布程序暖機後的 Handle 從 44,123 降至 12,131。評估在同一 Host 內共用同一接收世代的原生資源，保留[各路由的故障診斷與重試](src/vinc/message_bus/include/vinc/message_bus/detail/notifications.hpp)。驗證多執行緒發布的鎖競爭、退訂換代、故障恢復與 Handle／FD 回收。
- [ ] **評估 Windows 高解析度計時器。** 共享提示表原型每 20 ms 發 100 筆，8 個接收端各有雙 Worker，執行輕量 callback。改用高解析度 waitable timer 後，批次起發晚點 p99 從 16.732 降至 0.635 ms。先在[定時發布探針](src/vinc/module_system/tests/context_scale/module.cpp)對照一般等待，分開量測起發誤差、發送後延遲與 CPU 成本，驗證計時器不可用時的行為。此項不調整 pump 的 10 ms 補查。

## Installed SDK：增量建置

- [ ] [config.hpp 雜湊失效](src/vinc/sdk/README.md)。Windows 和 WSL 均遇到只重建後安裝新標頭，套件仍沿用舊雜湊。補配置相依與增量建置、安裝、find_package 回歸，保留不一致時的拒絕。

## Installed SDK：UI 測試埠隔離

- [ ] 追蹤 2026-11-17 Windows Debug consumer／搬移 App 首輪的 20 s／35 s guard 逾時；原期限乾淨重跑通過，但根因尚未定位。如再現先取得階段時間與堆疊，不直接延長期限；見 [SDK 待辦](src/vinc/sdk/README.md#待處理事項)及[驗收報告](src/vinc/module_system/CONTROL_WAKEUP_VALIDATION.md)。

- [ ] `sdk.installed_application`、`sdk.system_apps`、`sdk.multi_app` 共用預設埠 31411；[Lazy Publisher 第六階段](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6) Windows Debug 重現撞埠。[App 復原驗收](src/vinc/module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4) Windows Debug 首輪綁定失敗並收到 HTTP 400，單獨重跑通過。先前 RPC Windows Release 首輪曾出現 UI BindFailed／HTTP 401，listener 身分未確認，埠釋放後原設定完整重跑通過。2026-12-16 [提示表回歸](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#topic-hints) 再遇 `ui.shell` 綁定失敗，事後未找到監聽者，未改設定單獨重跑 5/5 通過。後續拆開預設 port 驗證與 HTTP 流程隔離，避免連到非預期服務。詳見 [SDK 待辦](src/vinc/sdk/README.md#待處理事項)。正式 UI 與 RPC 行為本輪未改。

## Tcl：WSL 掛載來源的並行資源部署

- [ ] 評估共用目的地的重複部署工作及慢速來源下的鎖等待政策。

`9f0ec0b` 的 Windows／Linux 退出修復補驗已完成，結果見
[跨平台驗收](src/vinc/osal/WINDOWS_LINUX_EXIT_VALIDATION.md)。其中 WSL 使用 `/mnt/d`
來源並行建置時，Tcl resource deployment 的 60 秒鎖等待逾時；改用同版來源的 WSL
原生檔案系統後，Debug／Release 建置及驗收通過。原掛載來源問題仍未修復，
細節與建議方向見 [Tcl 待辦](library/tcl/README.md#待處理事項)，不改動執行期退出契約。

## OSAL：FileLock 解鎖失敗後的原生持鎖狀態

- [ ] 定義原生 unlock 失敗後的鎖狀態、資料存取限制及清理／重試／故障政策。

**狀態（2026-10-05）：使用者決定先記錄，暫不處理。** 保留 guard 與本地 occupied
不等於已確認 native lock 仍被持有；目前是契約證據缺口，尚未重現失敗後已解鎖的情境。
2026-10-08：Concurrency 已改用共享原子鎖，不再需要原生解鎖移出簿記鎖方案
（見 [Concurrency](src/vinc/components/concurrency/README.md)），不代表 FileLock 問題已修復。
詳細分析及後續決策統一維護於
[OSAL README 待處理事項](src/vinc/osal/README.md#待處理事項)。

## Socket Shell：背景輸出期間的遠端輸入列重繪

- [ ] 改善遠端輸入尚未送出時，OutputHub 背景輸出與輸入列交錯的顯示問題。

**狀態：** 已確認延後處理。Socket Shell 第一版採簡單的整行輸入，不支援遠端自動完成；
使用者接受背景輸出可能打亂輸入列顯示。Socket Shell 第一版見 [操作文件](src/vinc/shell/SOCKET.md)。
本項重繪尚未實作，亦不構成後續動工授權。

- [ ] Socket Shell 密碼登入；目前依已確認範圍免登入，後續另行設計。

### 問題與第一版邊界

- 使用 PuTTY Raw TCP，開啟 Local echo／Local line editing 時，尚未按 Enter 的文字只存在客戶端，伺服器尚未收到。
- 模組 stdout／stderr 經 OutputHub 傳到該連線時，可能插入正在顯示的輸入列；這是顯示交錯，不代表命令內容遭修改。
- 此問題與 Tab 自動完成不同，也不依賴 Vinc Log；目前的 OutputHub 模組輸出即可觸發。
- 第一版先保留整行輸入及模組輸出開關，不加入遠端逐鍵編輯或輸入列重繪。

### 後續候選方向（尚未選定實作）

- 評估客戶端關閉 Local echo／Local line editing，改由遠端 Session 接收按鍵、管理編輯狀態與回顯。
- 顯示背景輸出前清除提示列，顯示後還原尚未送出的文字與游標。
- 確定終端能力與控制序列支援範圍，保留簡單整行客戶端的相容模式。
- 另行討論 UTF-8、退格、換行、終端寬度與長行的行為；遠端自動完成不自動納入此項範圍。

### 驗收條件

- [ ] 背景輸出抵達時，尚未送出的命令內容與游標位置能正確保留及重繪。
- [ ] 連續輸出、中文與跨區塊 UTF-8 不會破壞輸入；按 Enter 後只執行一次完整命令。
- [ ] 明確記錄支援的 PuTTY 設定與相容模式，完成實際連線驗證。
