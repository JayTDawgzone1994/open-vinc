# Lazy Publisher / 按需配置發布資源

The C++ API supports [subscriber queries and Lazy allocation](LAZY_PUBLISHER_VALIDATION.md#stage-3).
Eager remains the default. [Recorder](LAZY_PUBLISHER_VALIDATION.md#stage-4)
supports selective and full recording. [UI and Python](LAZY_PUBLISHER_VALIDATION.md#stage-5)
use the same demand model. See the [scale and resource measurements](LAZY_PUBLISHER_VALIDATION.md#stage-6).

**C++ 與 Python 預設仍為 Eager。** Recorder 訂閱與 UI 預覽都會啟用 Lazy，單純瀏覽不會。
使用者不需要因為退訂或重新啟用而更換 Publisher。

## Allocation / 配置模式

`PublisherOptions::allocation` defaults to `vinc::message_bus::Allocation::Eager`.
Lazy keeps a Publisher discoverable without retaining samples while idle.
There is no new Param or Kconfig switch.

| 模式 | 無訂閱者 | 有訂閱者 |
| --- | --- | --- |
| `Eager`（預設） | 登記即配置，可發布並保留歷史 | 沿用現有 RingBuffer |
| `Lazy`（明確選用） | 保留登記，安全回收後不占 RingBuffer | 首次有需求時配置，後續訂閱共用同一來源 |

```cpp
auto normal = context.advertise<vinc::Frame>("camera/frames");

auto lazy = context.advertise<vinc::Frame>(
    "camera/preview",
    {.allocation = vinc::message_bus::Allocation::Lazy}
);
```

同一 Topic 可混用兩種模式。所有登記都要檢查名稱、schema、尺寸、溢位與端點限制。
未指定的容量在登記時依[預設值契約](PUBLISHER_DEFAULTS.md)解析並固定。
先有訂閱者時，新增 Lazy Publisher 就有配置需求。Idle 期間不補錄、不排隊；
重新啟用不重播上一輪資料。`get_last()` 無可讀資料時仍回 `NoPublishedData`。

## Publication and loans / 發布與借用

A successful Result describes the outcome. Only `Published` represents a new
sample. Check `available()` before editing or committing a Lazy loan.
An unavailable loan holds no slot and can be discarded safely.

| 當次操作 | `push()` → `Result<PublishStatus>` | `get_next()` → `Result<WriteLoan<T>>` |
| --- | --- | --- |
| 可發布（含無訂閱者的 Eager） | `Published` | `available() == true` |
| Lazy 無訂閱需求 | `NoSubscribers` | 成功，`available() == false` |
| 有需求但資源尚在切換 | `NotReady` | 成功，`available() == false` |
| 已配置但[等待讀者到期](DEDICATED_TOPICS.md) | `ReaderTimeout` | 成功，`available() == false`，`skip_reason()` 回 `ReaderTimeout` |
| 關閉、未提交的借用、實際配置故障等 | 相應 Error | 相應 Error |

表格假設其他前置條件成立。真正失敗不能藏在「沒人訂閱」或「尚未就緒」裡。
正常略過不推進計數、時間戳與序號，不喚醒讀者，也不逐筆輸出警告。
`Result` 依是否含值判斷成敗，不用錯誤碼正負號。明確依賴 `Result<void>` 的
`push()` 呼叫端須調整，只有真正發布才可計入成功送出筆數。

```cpp
// In a function returning vinc::Result<void>. The caller owns publisher.
auto loan = publisher.get_next();
if (!loan) {
    return std::unexpected(loan.error());
}

if (!loan->available()) {
    return {};
}

fill_frame(**loan);
return publisher.commit(*loan);
```

- 保留單一 `get_next()`，不增加 `try_get_next()` 或外層 `optional`。
  `available()` 檢查這筆借用本身，不依即時訂閱數改變。未取得 slot 的物件
  不持有共享映射、不占 outstanding 名額，也不會在訂閱出現後自行變成有效借用。
- C++ 不可對不可用的 Loan 解參考或取成員。沿用 `contract_violation()`。
  對有效且開啟的 Publisher 提交不可用、錯誤來源或過期的 Loan 回 `InvalidLoan`，
  不寫入、不消耗其他有效借用。移出、成功提交或被撤銷後皆不可用。
- 真正借到的 Loan 仍為 move-only，限原 Publisher 與原資源世代使用。
  原持有人提交已退役世代的 Loan 時，回 `InvalidLoan` 並自動解除這筆借用。
  原 Publisher 仍可直接再借。沒有新訂閱時，下一筆仍可能是不可用的 Loan。
  未提交就丟棄仍保留 `OutstandingLoan`，依[既有規則](README.md#容量與借用契約)
  關閉 Publisher。退訂不能擅自撤銷使用者仍在寫入的記憶體。

## Demand and identity / 訂閱查詢

Counts are local hints. Identity lookup is a separate read-only central query.
A count check never reserves a publish or guarantees delivery.

| C++ 介面（[目前可用](README.md#subscriber-demand)） | 行為 |
| --- | --- |
| `publisher.has_subscribers()` | 最後同步的訂閱端點數大於零 |
| `publisher.subscriber_count()` | 同一 MID 的多次訂閱分別計數，含只用 `get_last()` 的訂閱 |
| `context.subscribers_info("camera/preview")` | `Result<std::vector<SubscriberInfo>>`，每筆含 `mid`、`module_name`、`subscription_id` |

兩種 Publisher 都支援本地查詢，不配置記憶體、不發 Socket 請求、不依賴使用者 pump。
Host 沿用[控制面同步](CONTROL_PLANE_REPAIR.md)，包括補查與完整快照。
通知路由會合併相同 MID 並略過部分訂閱，只能用來喚醒，不能代替訂閱計數。
狀態可能短暫落後，`push()`、`get_next()` 仍須自行檢查資源。

詳細查詢只查指定 Topic，由中央提供身分，內部有界分頁，共用同一期限。
合法但不存在或無訂閱的 Topic 回空集合。非法名稱、逾時及查詢失敗回 Error，
不可把部分清單當完整結果。跨頁有登記變化時不保證同一瞬間的全域快照。

## Resource lifetime / 資源生命週期

BusManager owns registration and admission. Publisher identity survives each
allocation cycle. A retired mapping must never be reused as a live generation.

1. **Idle** 只保留登記、容量及必要的本地狀態。沒有其他來源需要時，純 Idle
   Topic 不保留共享計數器。保留 Topic 邏輯計數，重新啟用不從零開始。
2. **Activating** 首次訂閱按當次[共享預算](SHARED_BUDGET.md)審核新增資源。
   同 Topic 多個 Lazy 來源需整批成功，否則拒絕本次訂閱並回滾本次新增資源。
   保留既有登記與收發，允許重試。已確認可清理的名稱撤銷預留，不確定的依
   [復原契約](TOPIC_REGISTRATION_RECOVERY.md)處理。資源不足不能偽裝成沒有訂閱。
3. **Active** 每個 Publisher 各自擁有 RingBuffer。維持原本的讀者保護、排序、
   起始游標與背壓。只有實際配置計入共享額度，不能重複計入共用計數器。
4. **Draining** 最後一個訂閱離開即開始回收，停止接受新的 Lazy 寫入。
   既有寫入、Loan、Reader 安全結束前保護其資源，不以固定時間或心跳逾時強拆。
   回收期間再次訂閱也不得使舊 Loan 寫入新世代。完成後回 Idle。
5. **Closed** 關閉或退出後不再啟用。沿用端點回收 ACK 與程序退出確認，
   晚到的通知、回覆及舊快照不得復活端點。控制工作不得阻塞中央等待使用者操作。

Publisher ID 只在重新登記時改變。每次新建 RingBuffer 使用獨立世代，與 slot
reservation generation 分開。無需新增背景執行緒，發布資料仍走共享記憶體。

## Handoff / 交接時序

Central registration determines subscription success. Host mapping is local to
each writer and can fail independently. A stale commit consumes only its own
outstanding loan. Retired mappings can coexist with their replacements.

```text
首次訂閱  → 中央整批配置、登記成功 → 訂閱者取得回覆
                                      ↘ 發布端同步世代 A → 首次寫入才映射
最後退訂  → 讀者完成複製 → 中央退役 A → 舊 Loan 仍持有 A 的記憶體
再次訂閱  → 中央啟用 B → 原 Publisher 提交 A 被拒 → 重新借用 B
```

- 訂閱成功以中央完成登記為準，不等待發布端確認。發布端未同步前仍可能看到舊需求。
  首次寫入的映射故障由發布端回報，後續寫入可重試。若名稱消失，先依
  [CheckSource](DESIGN.md) 非同步確認世代，期間回 `NotReady` 或不可用 Loan。
  同世代仍在且名稱持續缺失才回報原始錯誤。
- 退役時不等待使用者交回 Loan。舊映射由持有人保護到釋放，可能與新世代同時占用
  OS 資源。共享額度只計在役資源。並行中的寫入只能完成在原映射，不能寫入替代世代。
  已退役的 Loan 可以安全結束編輯，`available()` 不保證提交仍能成功。
- 最後一個使用中 RingBuffer 和訂閱都離開時，中央封存共享計數器並留下邏輯計數。
  同 Topic 還有 Eager 時沿用現有計數器。整個 Topic 刪除後不承諾保留計數。

## Integrations / 整合契約

- **UI** — Idle 在 Topic Monitor 與 Graph 仍可見，採中性色、Hz 顯示未量測。
  瀏覽清單、搜尋和診斷不建立訂閱。真正預覽才訂閱，釋放後照一般流程回收。
  跨資源世代不得沿用舊樣本計算 Hz。
- **Recorder** — 探索不喚醒 Publisher，實際訂閱才產生需求。全錄可能啟用全部
  Lazy 來源。詳見[錄製範圍與過載](../bag/README.md#lazy-recording)。
- **Python** — 同一預設、狀態及查詢。無人訂閱或準備中不拋例外，借用先檢查
  `available()`，不可用時拒絕 `data()` 與提交。真正失敗沿用 Python 錯誤轉換。
- **相容性** — 更新 Bus 控制協定和受影響的 Plugin ABI，拒絕不相容版本。
  Host、Plugin、Python 擴充及 SDK 消費端一起重建。訊息映像格式維持不變。
