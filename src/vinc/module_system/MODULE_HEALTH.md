# Module Health 交付契約

[驗收方式](MODULE_HEALTH_PLAN.md) · [平台結果](MODULE_HEALTH_VALIDATION.md) · [Control 查詢](../control_api/README.md#health) · [Shell](../shell/README.md) · [Web UI](../ui/README.md)

Module 作者決定業務功能是否正常。框架獨立監督程序、Ready、心跳和通知故障，四者均不能推論業務狀態。健康回報不會觸發故障分類、停止、重啟或改寫命令結果。

## 給 Module 作者

| C++ / Python | 對外值 | 意義 |
| --- | --- | --- |
| Unknown | `unknown` | 尚未回報或主動撤回判斷 |
| Healthy | `healthy` | 正常，包含符合設計的等待或閒置 |
| Degraded | `degraded` | 部分功能受影響 |
| Unhealthy | `unhealthy` | 主要功能無法提供 |

C++ 使用 `context.health.report(vinc::Health::Healthy, "waiting_for_source")`，回傳 `vinc::Result<void>`。Python 使用 `self.context.health.report(vinc.Health.Healthy, "waiting_for_source")`，成功回傳 None。兩者均不必預先登記或定時回報。原因可省略，建議用穩定的短字串，不放機密。接受最多 256 bytes 的 UTF-8，拒絕內嵌 NUL、無效狀態或編碼及超長輸入，失敗保留舊值。省略原因即清除舊原因。

例如等待相機的第一張影像時，Module 可以正常待命。改用備用相機時才需要呈現降級。

```cpp
// Inside a hook returning vinc::Result<void>.
return context.health.report(vinc::Health::Healthy, "waiting_for_source");
```

```python
self.context.health.report(vinc.Health.Degraded, "using_backup_camera")
```

一般與 System Module、Manual 與 FrameworkLoop 共用此契約。`on_start` 起到收尾前可回報，命名期間與 `on_stop` 不可回報。進入收尾前已受理的回報可完成。C++ 對無效資料回 `InvalidArgument`，對未就緒或已停止的 Context 回 `NotRunning`。Python 的輸入型別和失效控制代碼見 [Python 綁定](python/README.md)。多執行緒依提交順序更新。相同狀態及原因不更新時間。僅保留最後一次完整變更，不保證看見每次轉換。只有實際完成提交才算成功，不等待管理端讀取。

## 一個 MID 一份狀態

沿用中央已為該代建立的共享診斷映射。新增一個 64 位版號和兩份 280 bytes 的資料，每份包含狀態、單調時間、長度及原因。寫入者在未選用的那份填妥所有欄位，最後提交版號。讀取者核對前後版號一致，才接受該份資料。Health 和致命契約故障各有獨立區域、發布字與同步方式。致命路徑不得取得業務鎖或依賴 Health。Host 序列化本機寫入，使用雙緩衝和 OSAL 跨程序原子字發布完整版本。中央按需取得一致副本，最多嘗試三次，不等待已停滯的寫入者。遇到持續競寫或無效內容時，該次查詢視為無可用回報，下一次重新取樣。無完整可用資料時不得拼接新舊內容或誤判為健康。寫到一半退出仍能取回前一份提交。

中央在確認退出後、解除映射前保留最後狀態，沿用[生命週期與歷史](MODULE_LIFECYCLE.md)的保留和淘汰政策。重啟分配新 MID，初始 Unknown。沒有額外 Socket、FD、Thread、定時查詢或每筆業務訊息的工作。Control 關閉時也可回報與查閱。

## 管理介面

- Control API 1.1 透過 discovery 公告 `module.health`，以字串 MID 查詢，`module.list` 只加健康摘要。Python 管理端支援 `module.health()`，CLI 支援 `vinc-control APP health NAME`。唯讀查詢不呼叫 Hook、不占操作表、不增加訂閱或 Lazy 配置。
- 詳情同時提供生命週期、`ready`、`health`、`reason`、`changedAgoMs` 和 `current`。無可用回報時健康為 unknown，原因與時間為 null。主動回報 Unknown 仍有變更時間。current 僅在當代 Running 且已有回報時為真。非運行紀錄須註明歷史或非當前。已淘汰的 MID 不得指向同名新實例。
- 時間以本機單調時鐘計算，對外 64 位毫秒為十進位字串。**不自動過期**，經過時間表示內容多久沒變，不證明業務仍有進展。
- Shell 提供 `shell health NAME` 和 `shell health --mid MID`，保持 help 精簡。Web UI Module Graph 手動刷新，在通知邊框以外另列有文字的業務健康狀態及詳情，不增加輪詢。兩者不依賴 Control 開啟。
- Host、C++ Plugin、Python 原生擴充及 SDK 一起重建。Plugin entry 34、bootstrap v18、Module 查詢 v3、Graph API v5 和診斷格式 v2 須拒絕不相容版本。Bus 及 RingBuffer 格式不變。
