# Subscriber 並行交付契約

**Subscriber 的退訂、讀取與統計契約。** 現行限制以 [Message Bus README](README.md) 為準。
[驗證紀錄](SUBSCRIBER_CONCURRENCY_VALIDATION.md) 區分修正前證據與已驗收行為。

## 誰負責什麼

- 應用持有 Subscriber。可以在 callback 自行退訂，也可以在其他執行緒退訂，讓 Context 繼續服務其餘訂閱。
  同一個 C++ handle 的移動、銷毀、`close()` 和其他直接使用仍由應用同步。Context 持有自己的 core 引用。
- Message Bus 判斷這一筆訂閱能否讀取，管理來源、游標、統計和回收。以訂閱身分區別新舊登記，
  不靠 Topic 名稱推斷。一般訊息與 Recorder 的映像訂閱使用相同規則。
- Context 保留 [pump 執行模式](../module_system/README.md) 和[同名交接順序](../module_system/CONTEXT_CAPACITY.md)。
  序列與平行派送都只略過已關閉的訂閱，其他錯誤依原契約傳遞。不得一律吞掉操作衝突。

## 讀取、統計與關閉

| 交錯 | 交付要求 |
| --- | --- |
| 退訂已標記關閉，讀取尚未取得資格 | 擷取批次邊界或讀取回 `Closed / Next`，查最新值回 `Closed / GetLast`。不重新整理來源、不開新映射、不改游標。 |
| 讀取已在受保護的複製區間 | 退訂等複製完成。不可提前移除映射或讓中央重用 Reader 名額。已交付的本機副本仍然有效。 |
| 有效訂閱同時發生兩個互斥的資料操作 | 保留 `OperationInProgress` 和實際 operation。真正的解碼、映射、控制或 Session 錯誤也不可改寫成正常退訂。 |
| 另一執行緒查詢同一有效訂閱的 `stats()` | 觀測不能造成 pump 或正常資料操作回操作衝突。快照內的累計和當下來源資料須一致，不推進游標、不清零、不重複計數。 |
| 其他 Topic 仍有資料 | 一筆退訂不能中斷整個 pump。不得以重試忙迴圈、等待中央 ACK 或重新啟動 Module 來掩蓋讀取競爭。 |

關閉的判斷點是本機 core 的關閉標記。先前看過「仍開啟」不足以准入。
在嘗試取得讀取資格時，必須處理關閉者仍持鎖與已釋鎖兩種情況。
已開始的 callback 可完成，關閉後不得再准入新 callback。`close()` 不等待 callback 返回。

`stats()` 保留既有同步 API、來源退役後的累計值及按需建立快照的行為。
不要求跨訂閱的同一瞬間快照。不能為每筆正常收發複製整份來源統計、保留無界歷史或新增背景執行緒。
完整快照與資料操作如何同步須以受控測試及成本對照驗收。

## 不變的邊界

- 明確 `close()` 仍回 `Result<void>`，成功表示中央已確認回收。析構、容器 `clear()` 與後續控制請求
  維持 [FIFO、ACK 和期限](DESIGN.md#endpoint-release)。不在操作鎖內等待中央 ACK 或呼叫使用者程式。
- 保留 [RingBuffer 保護](DESIGN.md)、[Lazy 世代隔離](LAZY_PUBLISHER.md) 與 [Journal 復原](../module_system/INSTANCE_JOURNAL.md)。
  不修改共享布局、協定、公開 API、錯誤碼、通知週期或 pump 批次邊界。
- 高負載時仍可能覆蓋，必須照實統計。稀疏傳送中斷與退訂競爭分開追查。
