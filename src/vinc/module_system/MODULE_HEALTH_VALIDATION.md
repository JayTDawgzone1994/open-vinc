# Module Health 驗收紀錄

2026-12-28，以 `develop` 的 `339aa0f` 加上本次修改驗證。[功能契約](MODULE_HEALTH.md)與[四階段驗收方式](MODULE_HEALTH_PLAN.md)分開維護。測試範圍為本次改動與相鄰元件，未跑全專案 CTest。

## 測試環境

同一台 AMD Ryzen 7 5700X3D，8 核心、16 執行緒、32 GiB RAM。Windows 與 WSL 共用實體資源。

| 平台 | 工具鏈 |
| --- | --- |
| Windows 11 x64 10.0.26300 | MSVC 19.51.36257、MSVC STL 14.51、CMake 4.3.2、Ninja 1.13.2、CPython 3.13.12 |
| WSL 2 Ubuntu 24.04.5 x86_64 | Linux 6.18.58.1、GCC 13.3、libstdc++6 14.2、glibc 2.39、CMake 3.28.3、Ninja 1.11.1、CPython 3.12.3 |

## 來源版

| 項目 | Windows Debug | Windows Release | Linux Debug | Linux Release |
| --- | --- | --- | --- | --- |
| Module、Shell、UI、Control、App 及 SDK 消費端 | 30/30 | 30/30 | 32/32 | 32/32 |
| Python Module、Python Shell | 2/2 | 2/2 | 含於 32 項 | 含於 32 項 |
| 同一 App 的三種查詢 | 通過 | 通過 | 通過 | 通過 |

- `module.health` 覆蓋 256 bytes UTF-8 邊界、非法內容、重複值、四條執行緒各寫 3,000 次與並行取樣。實際子程序先提交一筆，再直接改寫未選用的區域並以 17 退出。中央只讀到先前的完整狀態，沒有誤判為契約故障。
- `module.contract` 及監督回歸覆蓋命名、啟停、快速失敗、致命故障和重啟。查詢測試含八筆最大名稱、三路通知錯誤與完整健康原因、逐長度截斷和舊版拒絕。自訂超長錯誤鏈組態未另建。
- 使用獨立搬移的範例 App、隨機服務埠和私有資料目錄。以 Control 啟動 `userExampleModule`，分別透過 `module.health`、`shell health --mid` 和 Graph v5 比對。四組測試均在 MID 4 看到 `healthy / waiting_for_source`，送一筆資料後變成 `healthy / source_received`。正常停止後舊 MID 的 `current` 為 false。重新啟動的 MID 5 重新等待資料，三種查詢一致，App 正常退出。
- Windows 另以啟用 Python 的來源副本執行 `app_control.py --module-python`，兩組態均通過 19 種方法、換代、四態與發布。Windows CPython 3.14.4 的獨立管理端測試 27/27。舊管理端的相容測試使用模擬 1.1 公告和清單。
- Windows Node 24.19、Chrome 159。前端型別檢查、資料邊界 11/11、Playwright 12/12 通過。深淺主題及 390 px 畫面使用測試伺服器與受控資料。另有原生 `ui.module` 與上述真實 App 驗證，未將模擬資料當成 App 端證據。

## 安裝與搬移

| 測試 | Windows Debug | Windows Release | WSL Debug | WSL Release |
| --- | --- | --- | --- | --- |
| 搬移 C++ SDK | 通過 | 通過 | 通過 | 通過 |
| 搬移完整 App | 首輪失敗，原期限重跑通過 | 通過 | 通過 | 通過 |
| 搬移 Python SDK | 通過 | 通過 | 通過 | 通過 |

四組 Python SDK 都在兩版自訂訊息的 `flow-41` 和 `flow-42` 留下健康回報與完整通訊通過標記，並通過 ABI 不符隔離、修復、來源增刪與停用後清理。共用主機上的執行時間包含並行建置，未作速度比較。

建置啟用 `BUILD_TESTING` 和 `VINC_INSTALL_SDK`。Windows 執行 SDK 測試時使用與建置相同的 x64 MSVC 開發環境。WSL 在原生 Linux 檔案系統建置隔離副本，70 個非文件變更檔案已逐一核對 SHA-256。

- `sdk.installed_consumer` 驗證移動安裝前綴後使用 C++ SDK。另由標頭測試獨立編譯 `vinc/module/health.hpp`。
- `sdk.installed_application` 用外部 App 測試 C++ 回報，在 Control 關閉時從 Tcl 呼叫 Shell 並在 Graph v5 查到 `reader_ready`。使用另一次部署隱藏原 SDK，透過獨立客戶端確認回報與未回報兩個案例。
- 選配的 Python 驗收另外以 `cmake -P src/vinc/sdk/tests/installed_python.cmake` 傳入各組態的 SDK_BUILD、FIXTURE、COMPILER、CONFIG、MAKE_PROGRAM、GENERATOR 和 PYTHON。核對 Tcl 讀到 `health=healthy current=true reason="python_peer_ready"`，再驗證訊息重建與異常隔離。

## 成本

共享診斷映射由 1,336 增至 1,904 bytes，每個 MID 增加 568 bytes。頁面取整由 OS 決定，這個差額不等於程序 RSS。既有映射持有原本的名稱與生命週期，未新增專用連線、執行緒或計時器。

Release 單獨執行 `module_health_tests` 七輪，列出每輪 30,000 次操作平均值的中位數，單位 ns。寫入包含 Host 內部序列化，短原因採 `ready` 或 `source`。讀取透過同一原生共享區的另一份映射。

| 平台 | 既有 fatal 狀態字讀取 | 重複回報 | 切換狀態 | 健康快照 |
| --- | ---: | ---: | ---: | ---: |
| Windows | 3.33 | 53.06 | 89.45 | 30.74 |
| WSL | 3.03 | 57.81 | 85.22 | 48.37 |

此處只比較紀錄操作。既有狀態字讀取只檢查單一欄位。測量期間有其他建置或測試負載，結果無法推論整體 App、Python、網路或管理介面的延遲，也沒有宣稱舊版與新版整體效能相同。

<a id="control-sampling"></a>
## Control 查詢與資源

Release 搬移 App 使用單一管理端連線。暖機 30 次，接著連續查詢同一個 MID 的 `module.health` 1,000 次，每 250 次取樣。四次取樣均與暖機後相同。依中央、受查 Host、Control 的順序，Windows 為 215、121、158 個 Handle，WSL 為 46、19、16 個 FD。等待資料期間原因一致，變更經過時間未倒退，兩個訂閱者未改變，發布數仍為零，正常停止並退出。此短測只能排查持續增長，無法排除所有洩漏。

另開一輪，三個方法每輪輪換先後順序，各自暖機 30 次後量測 1,000 次。以 Python 同步呼叫計時，`module.list` 依單一 MID 查詢並讀完一頁。表中為毫秒，中位數及 p99。

| 平台 | module.health | module.list | app.info |
| --- | ---: | ---: | ---: |
| Windows | 0.827 / 23.017 | 0.841 / 23.661 | 0.823 / 21.449 |
| WSL | 0.541 / 0.743 | 0.572 / 0.793 | 0.553 / 0.736 |

Windows 超過 20 ms 的次數依序為 25、18、13，WSL 三組均為零。這輪有 SDK 建置負載。三種查詢都觀察到長尾，尚無證據能將延遲歸因於共享記憶體回報。後續依 [Control 已知限制](../control_api/README.md#已知限制) 分段追蹤。

## 原始失敗與後續驗證

- WSL 初次建立副本時缺少依賴版本資訊與前端套件。補齊固定版本資訊並在副本執行 `npm ci` 後完成兩組態建置。Windows 最初的瀏覽器測試受沙箱本機連線限制，改在可存取測試伺服器的環境後通過。
- Windows Release 最初的 `module.python` 在查詢已失敗的 MID 時收到 `ModuleNotFound / Command`。隔離探針定位到舊測試預期空命令清單。Manager 在同一臨界區提交終態並移出 active，歷史只保留診斷。現測試同時驗證錯誤身分和最後健康回報，未放寬正式生命週期。
- Windows Debug 的 `sdk.installed_application` 首次在 `PackageApp` 建置第 23/26 步部署後中止，測試共 198.65 秒。當時有多組並行建置，腳本未列印子命令結果，尚不能確定是 180 秒內部期限或其他原因。保留原期限、檢查和兩個平行工作，單獨重跑該測試通過，整個測試共 445.20 秒。詳見 [SDK 待追蹤](../sdk/README.md)。
- Windows 在通過及失敗的測試中都出現過既有 Log 關閉診斷 `domain=11 code=5 operation=4 native=10054`。保留原始輸出，未確認其根因，見 [TODO](../../../TODO.md)。

## macOS 原生驗收

2026-12-28 使用 `e6278bb` 與 Control、生命週期同版驗收。
見 [Health、Graph v5 及搬移 SDK](../sdk/MACOS_ENTRY34_VALIDATION.md#health)
和 [Apple Silicon 成本對照](../sdk/MACOS_ENTRY34_VALIDATION.md#cost)。
