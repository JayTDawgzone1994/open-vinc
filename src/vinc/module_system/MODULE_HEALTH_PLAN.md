# Module Health 四階段交付與驗收

依 [Module Health 交付契約](MODULE_HEALTH.md) 分四層驗證。執行結果與環境另見[驗收紀錄](MODULE_HEALTH_VALIDATION.md)。

1. **共享診斷**。以原本的 1336 bytes 診斷映射為基準。`module.health` 與 `module.contract` 驗證初始值、重複寫入、UTF-8 邊界、格式錯誤、跨程序一致性、多執行緒、寫入中斷與致命故障互不影響。測量額外空間和寫入成本。
2. **Host 和 SDK**。`module.runtime_faults`、`module.contract_supervision`、`module.plugin`、`module.queries`、`module.lifecycle_*`、`module.python` 和 `module.python_shell` 涵蓋兩種 RunMode、Python 和 Manager。驗證啟停邊界、快速結束、崩潰、停止後快照、換代與歷史淘汰、失效 Python 參照、混版拒絕以及讀取壓力。確認查詢保留完整原因，單頁上限 8 筆，封包放不下時從上一筆 MID 繼續。
3. **管理工具**。使用 `module.management`、`control_api.*`、`app.control_*`、Shell 和 UI 測試，再依 [Control 測試入口](../control_api/tests/README.md) 驗證 Python client 與 CLI。驗證正常等待、降級、失效和恢復、未知狀態、命令卡住、關閉 Control、分頁、舊管理端與通知燈號獨立、深淺主題及手動刷新。使用 `userExampleModule` 比較第一次資料送達前後的同一個 MID，停止後重啟不得沿用原原因。
4. **整合交付**。每個平台以 Debug／Release 跑來源測試、乾淨 `sdk.installed_consumer`、`sdk.installed_application` 和 `sdk.installed_python`。隱藏原 SDK 後驗證 App、客戶端和 Python 回報。記錄資源和成本、原始失敗及複驗，最後清理臨時建置。原生 macOS 與 Control、生命週期使用同一提交驗收。
