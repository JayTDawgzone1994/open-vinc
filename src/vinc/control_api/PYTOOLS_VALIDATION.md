# vinc-pytools 驗收紀錄

2026-12-28，Open-VINC 工作樹基於 `86c75c6`，含同一工作樹的 SDK 部署重構。
框架和管理工具共用 0.3.1，Control API 1.1。以下為 Release 定向驗收，未跑全專案回歸。

| 測項 | Windows 11 x64 | WSL2 Ubuntu 24.04.5 x86_64 |
| --- | --- | --- |
| 來源與安裝版 Python 測試 | 各 34 + 11 通過 | 各 34 + 11 通過 |
| Control、App、Module Manager、Bus | 9/9 | 9/9 |
| SDK consumer | 通過 | 通過 |
| SDK App 搬移 | 原案例重跑通過，隔離副本也通過 | 原案例通過 |
| 乾淨 venv 管理實機 App | 通過 | 通過 |

兩側皆用 Ryzen 7 5700X3D、Ninja、Node 24.19.0 和 npm 11.17.0。
Windows 使用 MSVC 19.51.36257、MSVC STL 145、CMake 4.3.2、Python 3.13.12。
WSL 使用 GCC 13.3、libstdc++ 14.2、glibc 2.39、CMake 3.28.3、Python 3.12.3。

## 驗證範圍

依[測試入口](tests/README.md)執行。從[搬移後的工具副本](../../../tools/vinc-pytools/README.md)
離線安裝，移除來源路徑與 DLL 覆寫後確認 CLI、版本、LICENSE 和 NOTICE。
安裝版可直接管理未啟用 Python Module 的 App。兩代 App 驗證 19 個方法，舊實例識別遭拒。

- 單頁查詢涵蓋六種目錄與描述，測試空白頁、重複游標、錯誤識別、期限和寫入結果不明時不重送。
  實機分頁可跨連線延續。更換篩選條件遭拒，同名新 MID 不混入原歷史列舉。
- 4,360 個 Lazy Publisher 的查詢無副作用由 `message_bus.topic_queries` 在 Bus 層驗證。
  沒有透過 Python 建立 4,360 個 Publisher。
- Windows 核對安裝的 DLL 與建置產物一致。獨立 SDK 副本缺少 `setup.py`、`errors.py`、
  DLL 或工具版號與 SDK 不一致時，安裝完整性檢查均拒絕，復原後通過。
- WSL 額外以兩代 App 各啟動五個 Module，核對 4 + 1 分頁、直接 MID 健康查詢與停止後紀錄。

## 首輪失敗與限制

Windows 臨時腳本誤設 `RC=0`，CMake 因此找不到資源編譯器。移除這個環境變數後，
`sdk.installed_application` 進入實機測試。另一個 App 已監聽 127.0.0.1 的 31411 埠，
測試 App 回報 Web UI 綁定失敗，HTTP 仍收到 400。保留原服務，在獨立測試副本中設定
`ui.port=1668`，同步調整 Tcl 與埠斷言。搬移、UI 預覽、Bus、Bag、增量重建和獨立
`installed_control.py` 均通過。31411 釋出後，以原始測試不改任何設定完整重跑通過
（140.13 秒）。兩平台各 11 項 CTest 最終都通過，固定埠衝突仍需另案處理。

WSL 首輪暫存目錄在工作階段間消失。改用專屬工作目錄完整重建，表內只計最後一輪。
macOS 待原生機複驗。
