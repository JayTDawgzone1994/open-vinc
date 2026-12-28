# App 資源復原契約 / App resource recovery

中央已採用本契約。[Instance](INSTANCE.md) 說明服務與 Host 的接線。
另見[驗收與成本對照](INSTANCE_JOURNAL_VALIDATION.md#stage-4)。

Journal 是中央為了在程序崩潰後回收原生資源而留下的清單。使用者只需要重新啟動同名 App。
每個中央只讀寫自己的清單。不同 App 可同時啟動、執行和回收，即使 Topic 同名也彼此獨立。

## 狀態目錄

Windows 使用目前使用者暫存目錄下的 `open-vinc-state`，POSIX 使用絕對路徑
`$HOME/.open-vinc-state`。範圍限同一使用者、同一本機狀態目錄與 OS 命名空間。
支援全新環境，不提供舊版升降版、混跑、遷移或舊目錄自動清除。Clean build 只清建置產物，
不會移除系統上的舊 `*-v1` 目錄。

```text
instances/app-<instance>.lock
epochs/<epoch>/app-<instance>/
journals/app-<instance>/<epoch>/
    r<epoch><sequence>/
    n<epoch><sequence>/
```

- `instance` 沿用 [App 命名規則](INSTANCE.md#中央名稱與-admission)。固定的 `app-` 前綴避開 Windows 裝置名稱。
- 同名中央持有同一份永久鎖檔的排他鎖，直到所有使用此身分的服務完成收尾。鎖檔存在不表示正在運行。
- `epoch` 是 12 位小寫十六進位世代代號。所有 App 共用前綴空間，靠排他建立目錄取得新前綴。
  所有權以不可變的空子目錄表示。永久保留前綴和標記，避免重用仍有舊映射的名稱。
  每次成功啟動增加少量檔案系統中繼資料。歷史筆數不限制啟動，不列舉全域世代。
- `r` 是共享記憶體，`n` 是通知。序號為 11 位小寫十六進位，不回繞。每個 24 字元名稱對應一個空目錄。
  保留每代 16,384 筆未退役預留與最多 32 次前綴嘗試。這兩者和歷史世代總數無關。

## 啟動與回收順序

1. 驗證名稱和私有根目錄。OSAL 只負責通用的單層私有目錄建立與驗證。POSIX 建立時即限制為
   owner 存取，驗證擁有者與權限。Windows 驗證目錄類型、存取保護並拒絕 reparse point。
   詳見 [OSAL 路徑契約](../osal/README.md#private-directories)。
   不追蹤連結，不擅改既有不安全目錄的權限。
2. 取得同名鎖。只列舉本 App 的 journal。逐代核對合法世代、唯一且相符的所有權標記，
   以及該代**全部**紀錄的名稱、類型、數量與空目錄條件。驗證通過才可清理該代。
   遇到不明內容、權限問題或歸屬不明就停止該 App 啟動，保留可診斷的現場。禁止遞迴刪除。
3. POSIX 僅 unlink 已驗證的舊名稱，已不存在可視為完成。Windows 由最後的 handle 或 view
   釋放物件，中央不重新開啟或改寫舊映射。逐筆完成才移除紀錄，最後移除空的世代 journal。
4. 排他保留新前綴，完成所有權標記，再建立本代 journal，最後才能交付服務。若建立 journal 前崩潰，
   孤立前綴仍保留，尚無資源需要回收。中途再崩潰，下一次同名啟動從剩餘紀錄繼續。

## 執行中與失敗邊界

- 原生建立前先預留。建立失敗且已確認沒有自有物件待清理才撤銷。狀態不確定時保留紀錄。
  正常退役須先完成既有生命週期與原生清理，再移除紀錄。正常關閉後無待回收資源紀錄。
- Module 故障報告的 `ContractReportStorage::create_reserved()` 依 OSAL 的建立結果處理預留。
  若排他建立失敗且沒有自有名稱待清理，只撤銷這筆登記，不刪除其他持有者的同名物件。
  若建立成功但映射失敗，先確認自有資源已關閉才撤銷登記。原始故障與清理錯誤分開保留。
  `module.contract` 用單筆測試清單和真實共享記憶體驗證名稱衝突、撤銷失敗及重試。
- 沿用 Reader、Loan、Lazy Publisher 的存活與交接保護。心跳逾時不能證明持有者退出。
  不增加全域啟動鎖、背景執行緒、睡眠重試或一般收發路徑的磁碟操作。
- 沿用 `Result` 與 ModuleSystem 錯誤。區分同名執行中 `InstanceRunning`、儲存失敗
  `InstanceStorageFailed`、損壞 `InvalidInstanceJournal`、清理失敗 `CleanupFailed`、
  前綴嘗試耗盡 `ResourceExhausted` 與登記容量不足 `CapacityExceeded`。
  保留 `OpenInstance`、`CleanInstance` 或 `RecordResource`、底層原因與原生診斷。
  故障診斷要能定位 App、階段及相關路徑，不改公開 Error 布局。
- 涵蓋程序崩潰。斷電交易、使用者刪改狀態目錄、同帳號程式繞過框架搶占內部名稱不在保證內。
  Bus、RPC、Param、Context、Python 公開介面及共享記憶體布局維持不變。
