# Context callback capacity / Context 訂閱容量契約

**Registration and parallel scheduling implemented / 登記與平行排程已實作。**
Neither path has a fixed callback count. The worker ceiling and Bus resource
limits still apply. Windows, WSL and Apple Silicon have integrated scale results.
[序列驗收](CONTEXT_CAPACITY_VALIDATION.md#stage-2) · [排程驗收](CONTEXT_CAPACITY_VALIDATION.md#stage-3) · [整合實測](CONTEXT_CAPACITY_VALIDATION.md#stage-4) · [macOS 4,000 Topic 原生驗收](../sdk/MACOS_ENTRY30_VALIDATION.md)

## Registration / 訂閱登記

- C++、Python、Recorder 及其他 System Module 共用同一套 Context 規則。
  登記與排程均無固定 Topic 工作筆數上限，不增加 Param、特殊訂閱入口或 Recorder 豁免。
  公開訂閱與 pump 呼叫方式不變。不帶 callback 的訂閱原本就不占 callback 名額。
- 每筆 callback 訂閱有自己的游標與生命週期。同名 Topic 可有多筆訂閱。
  例如 300 個不同 Topic 各一筆，不得因第 257 筆被 Context 拒絕。
  同一 Topic 的端點容量、App 的 Bus 預算、OS 資源與配置失敗政策仍適用。
- 正常新增不逐次掃描全部舊訂閱。已關閉項目要能批次回收，即使 Manual
  持續訂閱及退訂卻沒有 pump，保留量也不能隨歷史操作次數無限成長。
- Bus 登記、通知接線或本地登記未完成時，撤回該次已取得的資源，遵守
  [Bus 回收與確認契約](../message_bus/README.md)。可恢復失敗沿用 Result、
  原因鏈及 Python 錯誤轉譯。既有訂閱不因單筆資源不足失效。
  不擴大 STL、使用者 callback 或終止性故障的例外保證。

### Reclamation / 登記回收

每輪 pump 建立快照時整理已關閉項目。兩次 pump 之間，若一次整理後仍有 N 筆，
接下來可新增 N + 1 筆，之後再新增前重新整理。連續新增時掃描間隔會成長，
長期不 pump 卻反覆關閉及重訂時，清理時機仍由存活量決定。這只約束本地登記表，
不保證 `close()` 一返回就銷毀 callback 捕獲物件，也不強制縮小容器預留空間。

Host 與 Plugin 共享 Context 布局。新增本地計數器時已將 Plugin entry 升至 26，後續版本見[相容性說明](../message_bus/README.md)。
中央、Host、Plugin、Python 擴充與 SDK 消費端須一併重建，Bus 協定不變。

## Scheduling / 平行排程

**One scheduling state per exact Topic name in a Context.** At most one worker
may own it. Repeated signals request another check without accumulating messages.

| 資源 | 交付條件 |
| --- | --- |
| Topic 索引 | 同 Context 依完整名稱找工作，不逐筆搜尋所有 Topic。名稱相同的訂閱共用派送權，游標仍獨立。 |
| Ready Queue | 每個 Topic 最多一個待取項目。佇列只放待執行的檢查工作，不存訊息正文。 |
| 執行中工作 | 同 Topic 最多一個執行者。保留本批邊界與進度，多次新需求合併為一次後續檢查。 |
| 公平性 | 每回合最多交付一筆，有剩餘工作排回尾端。其他可執行 Topic 不必等熱點排空。 |
| 回收 | 移除失效的待派送工作。只要舊工作仍在執行，保留同名互斥。結束後釋放無用狀態。 |

協調端每輪比對訂閱快照。成員變動時重建分組，移除不再使用的名稱。
其餘輪次沿用分組與工作，逐筆檢查訂閱，[分批提交候選](PUMP_READINESS.md#平行模式的分批派送)。
索引使用 `std::unordered_map`，
依名稱查找平均 O(1)，取隊首、移出已知節點及回到隊尾均為 O(1)。
正式版每輪清理、快照比對與分批檢查都會走訪全部訂閱。[共享通知旗標](PUMP_READINESS.md#coalescing)僅限測試。

排隊但尚未開始的工作還沒有讀取邊界，新的喚醒直接合併。已開始或中途讓位的工作
保留當批進度，額外只記一次後續檢查。當批完成後才重新取得來源邊界。
最後一個 Worker 完成本批與新需求同時發生時，必須保留後續檢查，不能遺失或重複排入。
待處理量隨目前登記、尚未完成的批次與回收中的工作成長，不隨發布或通知次數累積。
資料仍留在 RingBuffer，過載時沿用 Bus 覆寫與遺失統計，不承諾零遺失。

**退訂後立即同名重訂**：已開始的舊 callback 可完成，尚未開始的舊 callback
不得再派送。新訂閱可以登記，必須等同名舊工作釋放派送權才能執行。
舊工作完成時不得刪掉新訂閱或套用舊游標。不能在持有登記鎖或排程鎖時執行
callback 或銷毀其捕獲物件。退訂自身不等待自己的 callback 結束。

## Preserved behavior / 不變的邊界

- [Parallel pump](PARALLEL_PUMP.md) 仍以零 Worker 為預設，最多額外 32 條。
  保留單一 pump 擁有者、控制工作順序、同步 RPC 防護、訊息所有權、
  Python GIL 規則及先停止派送、等 Worker 結束、再進入 `on_stop()` 的順序。
- [Pump wakeup](PUMP_WAKEUP.md) 保留 Host 單一通知接收者、10 ms 補查及既有故障復原。
  `pumpOnce()` 仍在派送前固定整輪訂閱與來源邊界。`waitForWork()` 不派送。
- 本輪不改跨程序通知格式。Ready 表示需要檢查，可能讀不到新資料。
  喚醒後仍可能檢查所有訂閱。[稀疏負載實測](CONTEXT_CAPACITY_VALIDATION.md#stage-4)已記錄成本，逐 Topic 通知仍須另行決策。
