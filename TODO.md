# TODO

本檔只保留尚未解決或已決定延後的事項；已完成項目的契約與驗證紀錄由所屬元件 README 維護。

## Socket Shell 故障隔離

- [ ] Windows、Linux 用同一版測試跑 Debug／Release 的 [Shell 故障注入與回歸](src/vinc/shell/FAULTS_VALIDATION.md#replay)。核對暫時無進展後重新就緒、失效註冊的錯誤鏈、listener 隔離及收尾。
- [ ] 若 macOS 再現 [Darwin 22](src/vinc/shell/FAULTS_VALIDATION.md#open)，保留 client 角色、listener 狀態及完整連線錯誤鏈，釐清 `QuerySocket` 失敗原因。
- [ ] 追查 macOS [跨睡眠的 Module 啟動逾時](src/vinc/shell/FAULTS_VALIDATION.md#open)，比對 Host 啟動、Ready 與 `WaitRunning` 期限，保留未跨睡眠的對照。

## Message Bus 測試

- [ ] macOS 原生複驗 [#67 Control／MCP 的 Topic 搜尋](src/vinc/control_api/TOPIC_SEARCH_VALIDATION.md)。Debug／Release 跑 Bus、Management、Control 與搬移 SDK，在 4,365 個 Lazy Topic 上比較包含搜尋與前綴、空頁續查、改條件游標拒絕、訂閱需求和並行 `app.info` p99。搭配同輪 vinc-mcp 跑真實 stdio，核對 CLI 與 MCP 結果。

- [ ] macOS 原生複驗 [Topic 篩選與 Module Graph](src/vinc/ui/README.md#paged-browsing)。同版 Plugin entry 35 跑 Debug／Release 的 `message_bus.topic_queries`、專線、Lazy、Plugin、UI、搬移 SDK。Chrome 驗 In Use／Subscribed／All、4,365 筆中 14 筆有收發、孤立 Module、中鍵移動、觸控板、縮放、搜尋和刷新保留視角。記錄載入時間、DOM 量、拖曳延遲與原生發布／註冊成本。
- [ ] [發布測試助手](src/vinc/message_bus/README.md#reader-timeout-helper)須明確處理 `PublishStatus::ReaderTimeout`，補驗逾時回報可與其他發布狀態分辨。

## VINC to VINC

- [ ] Windows 在兩個活躍 Topic 的 loopback 負載，網路收送的 callback p99 仍約 16–17 ms。匯入至 callback 的 p99 小於 1 ms，先分段量測來源讀取、SocketPoller 等待與 TCP／匯入進度，再評估喚醒策略。請勿將 1 ms 的 poll 參數視為實際延遲保證。見[成本對照](src/vinc/network/VALIDATION.md#cost)。

- [ ] 檢視 [TCP Listener](src/vinc/network/transport.cpp) 的獨占與位址重用政策，評估將平台差異交給 OSAL。須保留同埠衝突拒絕與重啟行為。
- [ ] 在受信任實體區網以三台不同主機驗證 Windows、Linux、macOS 雙向自動探索和指定端點，涵蓋同名衝突、跨介面隔離、移除網線再接回、慢端與大訊息並存。保留來源、各段遺失、控制延遲與回收證據，虛擬網卡結果不能取代這組測試。

## SDK 與 Module System

- [ ] macOS 原生機補驗 [vinc-pytools](src/vinc/control_api/PYTOOLS_VALIDATION.md)。從搬移 SDK 的工具副本裝入乾淨 venv，確認 CLI、版號、授權、AF_UNIX、六種分頁、直接 MID 查詢、總逾時和跨 App 世代拒絕。用 [Control 測試入口](src/vinc/control_api/tests/README.md) 複驗來源與安裝版。

- [ ] macOS 追查 [SDK 與 App 部署](src/vinc/sdk/DEPLOYMENT_VALIDATION.md#macos-followup)的 Data 卷掛載辨識，以及一鍵安裝強制中止後的暫存鎖檔。使用獨立目錄與 `--no-register`，複驗安裝、更新、復原、直接匯出雙向互斥及連結、掛載點、FIFO 邊界。
- [ ] 追查 macOS [Log 收尾的原生值 0](src/vinc/log/README.md#待處理事項)。比對正常退出與受監督終止時的 MID、fence、最後送達序號及退出順序，確認在途交付。與 Windows 10054 分開判讀。
- [ ] 追查 Windows [Log 通道 10054](src/vinc/log/README.md#待處理事項)。Module Health 的 `module.contract` 和 `module.python` 在通過時也有紀錄。補抓 MID、fence、最後送達序號和退出順序，確認是否影響在途 Log。
- [ ] 追查 macOS Debug [`module.process` 啟動偶發失敗](src/vinc/module_system/README.md#macos-process-start)。保留首個啟動與退出診斷，釐清 `type adapter starts and waits` 失敗原因。

## Message Bus — Subscriber 並行

- [ ] [應用層成本](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-5)中，WSL 每批 256 個 Topic、2,048 筆派送，新版無覆蓋與有覆蓋各增加約 2.75% 和 3.44%。若要優化，先以相同工具鏈分段量測擷取、派送和遺失計數，避免直接歸因於統計鎖。

- [ ] [稀疏傳送逐筆診斷](src/vinc/message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#sparse-trace)已確認一次 Windows Debug 在建置負載下積壓，994 筆交付、16 筆覆蓋。[Release 隔離量測](src/vinc/module_system/PUMP_READINESS_VALIDATION.md)已拆出閒置排隊、整理、擷取與讀取成本。仍須在 Windows Debug 固定發布負載，對照統計取樣與背景建置，追蹤各輪派送進度。保留零遺失斷言，不回推[早期中斷](src/vinc/module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)。[macOS 原生對照](src/vinc/sdk/MACOS_ENTRY30_VALIDATION.md)已完成 Debug 固定負載、統計開關與三個編譯程序的四格對照，每格交付 1,010 筆、零遺失。Windows Debug 建置負載下的覆蓋仍待該平台複核。

## Message Bus — Lazy Publisher

- [ ] WSL 首次訂閱到 callback 的 p99 在 Eager／Lazy 皆高於第二輪。補量註冊、需求同步、首次映射、發布及 pump 各段，見[三次對照](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6)。

## Bag Recorder：通用映像錄製

- [ ] UI 型別清單編譯成本另案審查：本輪 137 classes 的外部 App 在 MSVC 19.51 Release 的 `topic_monitor.cpp` 觸發 C1128，A/B fixture 兩組均加 `/bigobj` 才可完成大型清單建置。正式 UI 未改；見 [UI 待辦](src/vinc/ui/README.md#large-typed-catalogs)。這不是 Recorder runtime RAM 問題。

- [ ] Recorder 真實負載成本追蹤：Windows 1 KiB paced A/B 的 generic CPU 中位數較高但範圍重疊，WSL 未見同方向；原因未定位，24 次錄製內容／loss／退出驗證均通過。建議後續分段 profiling，不能把編譯節省外推成普遍 runtime 節省；見 [Bag 待辦](src/vinc/bag/README.md#驗證與待處理事項)。

## Module System：中央控制接收喚醒

- [ ] 釐清 WSL Debug 兩個 Bus 測試執行檔及對應 object 變成 0 bytes 的原因，並評估執行前原生產物檢查或明確完成證據（尚未實作）。原 70/70、95.21 s 含空檔誤判，不作完整驗收依據；重建後同版相關套件已實測 70/70、132.54 s，Windows Debug 另驗 23+1 項。功能補驗已完成，此項只追蹤產物完整性／驗收流程；不能把先前建置中斷直接認定為根因。原始紀錄與補驗邊界見[PR #35 更正](src/vinc/module_system/CONTROL_WAKEUP_VALIDATION.md#pr35-review-correction)。

- [ ] 外部應用另核對 callback 容量及 pin，保留原 491 筆／30 秒 Ready 條件，不以框架局部通過替代完整應用驗收。

## Context 大量訂閱與 Recorder 接續驗收

- [ ] [合併通知的尾端延遲](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#coalescing)。已移除舊提示表，正式版仍逐次通知。4,000 Topic 八端全量突發的最慢端單筆 p99，Windows 1.476 → 20.743 ms、WSL2 1.206 → 8.266 ms，整批反而更早到齊。[分段追蹤與重播](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#burst-backlog)已定位 Windows 主要等入列、WSL2 主要等 Worker 取件。[接收端排程複核](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#receiver-scheduling)已確認 CPU 競爭，減少鎖操作和喚醒仍無法穩定消除長尾。[離線對照](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#mmdd-offline)已測現行示範與舊錄製節奏。待補現行 MMDD 實機流量與視窗開啟時的處理成本，並在原生 Linux 核對八端發布落後。
- [ ] macOS 高容量機補驗 **4,000 Topic × 8／16 接收端**的直接與合併通知。本輪 M1 Pro 已完成可用 FD 範圍的測試：4,000 × 7、3,655 × 8、2,026 × 16 兩種模式全部通過、零遺失並完成回收。原生全規模仍超過本機現行開檔額度，全機 122,880、單程序 61,440。後續使用相同 SDK、32 槽及 1,024 bytes／槽對照。見 [Mac 原生實測](src/vinc/sdk/MACOS_ENTRY30_VALIDATION.md)及[通知契約](src/vinc/module_system/PUMP_READINESS.md#coalescing)。
- [ ] 追蹤 [WSL Debug 收尾](src/vinc/module_system/CONTEXT_CAPACITY_VALIDATION.md#stage-4)。256 筆序列案例曾於等待發布端關閉時中止，保留首個 pump／停止原因再判定，勿直接歸因於訊息遺失。

## 通知資源與定時發布（獨立待評估）

- [ ] **共用通知 Handle。** Windows 單一發布執行緒、4,000 個 Publisher 各通知相同 8 個接收 Module 時，依接收端共用後，通知目的端開啟次數從 32,000 降至 8，發布程序暖機後的 Handle 從 44,123 降至 12,131。評估在同一 Host 內共用同一接收世代的原生資源，保留[各路由的故障診斷與重試](src/vinc/message_bus/include/vinc/message_bus/detail/notifications.hpp)。驗證多執行緒發布的鎖競爭、退訂換代、故障恢復與 Handle／FD 回收。
- [ ] **評估 Windows 高解析度計時器。** 共享提示表原型每 20 ms 發 100 筆，8 個接收端各有雙 Worker，執行輕量 callback。改用高解析度 waitable timer 後，批次起發晚點 p99 從 16.732 降至 0.635 ms。先在[定時發布探針](src/vinc/module_system/tests/context_scale/module.cpp)對照一般等待，分開量測起發誤差、發送後延遲與 CPU 成本，驗證計時器不可用時的行為。此項不調整 pump 的 10 ms 補查。

## SDK 建置與搬移

- [ ] Windows 原生與 WSL 在同一提交複驗 [CMake 工具鏈與 App 路徑預檢](src/vinc/sdk/DEPLOYMENT_VALIDATION.md#cmake-preflight)。
  Debug／Release 各跑來源與搬移 SDK，核對缺少 `cxx_std_23` 時的查找結果、ABI 拒絕、
  兩處路徑診斷及配置後替換路徑的防護。Windows 補驗 junction 和 [中文 LINK 回應檔](src/vinc/sdk/DEPLOYMENT_VALIDATION.md#msvc-link-utf8)，
  WSL 補驗 symlink、掛載點邊界、`DESTDIR` 和非 MSVC 回應檔。

## Installed SDK：UI 測試埠隔離

- [ ] 追蹤 2026-11-17 Windows Debug consumer／搬移 App 首輪的 20 s／35 s guard 逾時；原期限乾淨重跑通過，但根因尚未定位。如再現先取得階段時間與堆疊，不直接延長期限；見 [SDK 待辦](src/vinc/sdk/README.md#待處理事項)及[驗收報告](src/vinc/module_system/CONTROL_WAKEUP_VALIDATION.md)。

- [ ] 拆開預設埠 31411 的驗證、HTTP 流程與刻意撞埠案例。在同機跨組態執行時，確認回覆來自本次啟動的服務。見 [SDK 待辦](src/vinc/sdk/README.md#待處理事項)。
  - [vinc-pytools 驗收](src/vinc/control_api/PYTOOLS_VALIDATION.md)再次重現。Windows 已有其他 App 監聽 31411，測試中的 Web UI 綁定失敗，HTTP 仍取得 400。隔離埠副本及 31411 釋出後的原始案例都通過。
  - `sdk.installed_application` 一般 CTest 流程已改為逐次選埠，仍須處理 `sdk.system_apps`、`sdk.multi_app` 等共用埠案例。[Lazy Publisher](src/vinc/message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6) 重現撞埠，[App 復原](src/vinc/module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)及 RPC 曾分別收到 HTTP 400、401，監聽者身分未確認。[提示表回歸](src/vinc/module_system/PUMP_READINESS_VALIDATION.md#topic-hints)的 `ui.shell` 綁定失敗後原設定重跑 5/5 通過。
  - [macOS 同機跨組態](src/vinc/sdk/MACOS_ENTRY34_VALIDATION.md#observations)有五種情境綁定失敗，分開重跑 15/15 通過。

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
