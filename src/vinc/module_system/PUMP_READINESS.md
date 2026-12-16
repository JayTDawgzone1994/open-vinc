# Pump readiness / Pump 工作判斷交付契約

**正式版維持直接通知與分批掃描。** [單一共享通知旗標](#coalescing)僅限測試 Plugin。
舊的 Topic 提示表已移除。[實測與交付判斷](PUMP_READINESS_VALIDATION.md#coalescing)。
沒有使用者開關，SDK 的正式協調端和 Python 原生擴充不主動申請旗標。

**序列與平行 pump 均已接入 Bus [本機檢查](../message_bus/DESIGN.md#dispatch-readiness)。** 目前的排程與等待行為見
[Context 容量](CONTEXT_CAPACITY.md)、[喚醒](PUMP_WAKEUP.md)與[平行派送](PARALLEL_PUMP.md)。
參閱[平行提示表驗收](PUMP_READINESS_VALIDATION.md#topic-hints)、[分批派送基準](PUMP_READINESS_VALIDATION.md#delivery)、[原型及 Bus 檢查量測](PUMP_READINESS_VALIDATION.md#bus-check)與[稀疏交付診斷](../message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#sparse-trace)。

## 目標

降低大量閒置訂閱的 CPU 成本。十個 Topic 有工作時，儘量只為有工作或狀態待確認的 Topic
建立批次、複製訊息及派送 callback。允許多查，不能因優化漏查尚可讀的訊息。
不增加公開設定、訂閱上限、背景執行緒或每個 Topic 的 OS 通知物件。

## 哪一層負責判斷

- Bus 管理來源與讀取資格。優先用本機已驗證的來源、已提交的 `head` 與各訂閱的游標
  判斷是否值得讀取。沒有來源也要能接到首次發布。來源新增、退場、重新確認、Lazy 換代、
  尚未映射或狀態不確定時進入既有確認流程。不能用舊的空結果略過錯誤或永久略過新來源。
- 只有在來源與映射生命週期受保護時才能檢查。檢查不推進游標、不認領 Reader、
  不清統計，不和正在執行的工作搶讀取資格。原有 [Subscriber 契約](../message_bus/SUBSCRIBER_CONCURRENCY.md)
  仍適用。只有正式讀取處理排序、覆蓋、超大訊息、讀者保護及錯誤。
- Context 管理訂閱與批次。單一 Topic 可有多個 Publisher 和多筆獨立訂閱。
  同名工作維持單一派送者與有限批次，重複需求合併。保留公平輪轉、退訂後同名交接、
  先停止派送與等工作結束再進入 `on_stop()`。不持有排程鎖呼叫使用者或做跨程序等待。

## 入口與補查

序列模式每輪依登記順序檢查所有訂閱。已確認閒置的訂閱視為本輪空批次，
下一輪重新檢查。登記鎖內只做本機判斷並保留候選，離開鎖後才擷取來源邊界。
所有候選都完成擷取後才派送控制工作與訊息，沒有候選仍處理控制工作。
型別訂閱與 Recorder 使用的映像訂閱共用這條路徑。

### 平行模式的分批派送

建立或更新訂閱清單時，先依完整 Topic 名稱分組，沿用原本的首次派送與同名交接。
清單穩定後，正式版協調端依登記順序檢查全部訂閱。每檢查 `config::module_topic_scan_batch_size`
筆訂閱（預設 128，編譯期設定）就交付這段的候選。閒置訂閱也算一筆，
沒有候選就跳過，最後不足一批也交付。這個數字不限制訂閱數或每輪交付量。

檢查期間不持有登記鎖或排程鎖。協調端保留訂閱快照，候選只借用其中的名稱，
排程器在本次呼叫內完成查找。Worker 可在後段仍在檢查時執行前段工作。
同名候選即使分屬不同段，仍指向同一份[排程狀態](CONTEXT_CAPACITY.md#scheduling--平行排程)。
多筆同名訂閱共用派送權，Worker 仍按各自的游標與批次上限讀取。
平行模式仍需清理關閉的訂閱及比對登記快照，不能把整輪複雜度視為只取決於活躍 Topic 數。

### 各入口的補查與等待

| 入口 | 必須保留 |
| --- | --- |
| `pumpOnce()` | 呼叫端主動觸發。即使完全沒有提示，也要檢查本輪資格，在 callback 前固定各來源上限。不得新增等待或 Worker。 |
| `pumpLoop()` | 序列預設。可選 Worker，同一 Topic 序列、不同 Topic 可並行。活躍來源不能餓死其他 Topic、Param、Shell 或 RPC。 |
| `waitForWork()` | 只等待。返回不保證有資料，也不得消除後續 pump 應處理的工作。Manual Recorder 同樣適用。 |

沿用 10 ms 的 `module_pump_idle_interval` 補查。等待上限取呼叫端期限和補查間隔的較小值。
每輪都檢查所有本機訂閱，不靠再次通知才能前進。工作積壓時不保證 10 ms 內派送或過載零遺失。

<a id="coalescing"></a>
## 合併通知的邊界

合併只影響成功發布後是否呼叫 OS。每個接收世代共用一個旗標，不記錄 Topic、訊息筆數或游標。
例如 A、B 同時寫入不同的 RingBuffer，A 先取得通知責任，B 可以省略通知。
接收端會檢查兩份訂閱。兩筆訊息是否仍可讀取，由 Bus 的保留與覆寫規則決定。

1. 只有指定的測試 Plugin 以平行 `pumpLoop()` 且有 callback 時才開始申請。
   只有協調執行緒可以啟用合併。取得映射、收到確認、結束 OS 等待都不會自動啟用。
2. 每輪先處理控制工作，取得本輪登記清單後，在第一次檢查或交付前重設通知責任。
   新增、刪除或同名重訂需要重建分組，這輪也遵守相同順序。Worker 和批次邊界都不清旗標。
3. 先前已取得責任的發布者即使中途退出，補查仍能找到保留中的訊息。若發布發生在已檢查過的
   Topic，下一輪可由新通知喚醒。絕不能在掃描結束後清除，否則會吞掉這次喚醒。
4. 最後一筆 callback 退訂或平行迴圈結束時停用合併，撤銷未完成的申請。晚到回覆不重啟合併。
   已映射的共享區保留至世代結束，再訂閱時重用。停止、錯誤與例外路徑都在等待 Worker 前停用。
5. `pumpOnce()`、序列迴圈、`waitForWork()`、純 `get_last()` 和 Recorder 的 Manual 等待不啟用合併。
   Param、RPC、Shell、拓樸與停止沿用各自的通知。既有[派送及退訂契約](PARALLEL_PUMP.md)不變。

[Bus 協定](../message_bus/DESIGN.md#notification-flag)維護格式、所有權與重試，
[共享額度](../message_bus/SHARED_BUDGET.md)說明預算邊界。

## 交付判斷

保留 [Bus 契約](../message_bus/DESIGN.md)及 C++、Python、Recorder 使用方式。
同機比較無資料、少數 Publisher、所有 Publisher 均已登記但少量發布、全量突發與刻意過載。
同時看收發端 CPU、延遲分布、工作次數、記憶體、Handle／FD、回收及故障行為。
相同實際輸入速率下不得有穩定且明顯的延遲退化。即使整批更快，無節流突發若有數倍的
單筆 p99 退化，仍保留直接通知。不能把無法追上目標速率的組別當作等速證據。
