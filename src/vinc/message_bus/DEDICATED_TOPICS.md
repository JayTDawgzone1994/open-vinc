# 專線 Topic 與 Publisher 等待期限

本機 Module 可互相指定實例，直接在接收 callback 內唯讀存取共享映像。
另見 [Message Bus](README.md)、[Python 介面](../module_system/python/README.md)、
[驗收紀錄](DEDICATED_TOPICS_VALIDATION.md)與[成本對照](benchmarks/DEDICATED_RESULTS.md)。

## 兩項可以分開使用的能力

| 需求 | 使用方式 | 保證 |
| --- | --- | --- |
| 限制寫入端等待讀者的時間 | 一般或專線 Publisher 設定 `reader_wait_timeout` | 到期放棄本次寫入，保護中的內容不變 |
| 兩個本機 Module 直接借讀 | 雙方用 `!對方名稱/Topic` 指定彼此，接收端使用 `subscribe_loaned` | 一對一、唯讀、借讀期間不覆寫 |

兩項都可搭配 [Lazy](LAZY_PUBLISHER.md)。原有一般 Topic 維持多發布、多訂閱。
一般 `subscribe<T>()` 與 `get_last()` 仍交付可獨立保留的副本。未設定等待期限時繼續無限等待。

## 使用者會怎麼寫

假設同一個 App 有 `frontCamera` 與 `detector` 兩個 Module 實例。
兩端各自保留註冊成功的 handle 至使用結束。範例省略 Module 成員與圖像處理實作。

```cpp
// frontCamera
using namespace std::chrono_literals;
auto publisher = context.advertise<Frame>(
    "!detector/image",
    {
        .slots = 8,
        .max_message_bytes = 32 * 1024 * 1024,
        .allocation = vinc::message_bus::Allocation::Lazy,
        .reader_wait_timeout = 5ms
    });
if (!publisher) {
    return std::unexpected(publisher.error());
}
```

```cpp
// detector
auto subscriber = context.subscribe_loaned<Frame>(
    "!frontCamera/image",
    [this](const auto& frame) {
        process_image(frame.data());
    });
if (!subscriber) {
    return std::unexpected(subscriber.error());
}
```

只想限制一般 Publisher 的等待時間時，使用 `context.advertise<Frame>("image", {.reader_wait_timeout = 5ms})` 即可。
容量省略時依[登記時的預設值](PUBLISHER_DEFAULTS.md)決定。單筆上限涵蓋完整映像及其保留空間。

### 怎樣才算零複製

| 發布端 | 接收端 | Bus 是否搬移整筆 payload |
| --- | --- | --- |
| `push(local)` | 一般訂閱 | 發布與接收各複製一次 |
| `get_next()` 填入後 `commit()` | 一般訂閱 | 接收時複製 |
| `push(local)` | 專線借讀 | 發布時複製 |
| `get_next()` 填入後 `commit()` | 專線借讀 | 兩端均免整筆複製 |

仍須驗證布局和身分，建立本機檢視及必要的索引。裝置輸入、應用自行複製、欄位轉換與容器搬移另計。
框架不保證零配置、固定延遲或每筆必達。

## 配對與所有權

**中央以同一 App 內有方向的 `(發布實例, 接收實例, Topic)` 識別專線。**
發布時指定接收者，訂閱時指定發布者。中央從已核准的 Module 名稱、MID 及 Session 取得本端身分。
ModuleType、PID、使用者傳入的自己名稱與訊息內容均不能代替它。

| 發布端 | 訂閱端 | 結果 |
| --- | --- | --- |
| frontCamera 發布 `!detector/image` | detector 訂閱 `!frontCamera/image` | 配成一條專線 |
| rearCamera 發布 `!detector/image` | detector 訂閱 `!rearCamera/image` | 第二條獨立專線 |
| detector 發布 `!frontCamera/image` | frontCamera 訂閱 `!detector/image` | 相反方向，獨立計數 |
| frontCamera 發布 `!detector/image` | viewer 訂閱 `!frontCamera/image` | 各自等待指定對端，viewer 讀不到 detector 的資料 |

- 一條專線只有一個 Publisher 和一個 Subscriber。中央在同一次登記操作檢查並取得角色。
  相同角色重複登記只允許一筆成功，包含同一 Module 重複建立、並行建立與尚未配置的 Lazy Publisher。
  另一角色先到可以配對。schema 衝突只拒絕新端，既有端不變。
- 先到的一端可登記，不等待另一個程序啟動。登記成功不代表已接通。無對端時不改連其他同名 Topic。
  未配對端仍占一筆 Topic 名額，同一三元組只計一次。最後一端回收後才釋放此鍵及 schema。
- Eager 登記即配置，可在無讀者時發布。Lazy 只由匹配的讀者啟用。查詢、預覽要求或不匹配的登記均不計入需求。
  已配置的 ring、控制區與計數器適用[同一份共享預算](SHARED_BUDGET.md)。
- 斷線後活的一端可以等待同名實例重新登記。重新核對 MID、Session、端點 ID、schema 與 ring 世代。
  舊通知、舊 ACK 和舊讀取保護不能作用於新登記。名稱代表框架核准的角色，不驗證程式作者或二進位身分。

### 首次配對與重新接通

專線只接收中央完成本次配對後成功提交的資料（`NewOnly`）。以提交時點判斷。
配對前已發布的資料即使仍在 RingBuffer 內也不重播，不計為遺失。
Eager 在配對前借到、配對後才成功提交的 WriteLoan 算新資料。
已退役 Lazy 世代的借用仍然無效。一般訂閱的起始位置規則不變。

### 位址與可見性

- 保留開頭的 ASCII `!`。第一個 `/` 之前是對方的完整 Module 實例名，後面是完整本機 Topic，
  可以含 `/`，例如 `!detector/camera/image`。遵守[名稱規則](../../../NAMING.md)。
  對方或 Topic 不得為空，不將 `!`、`@` 巢狀套用。舊有 `!` 開頭的一般 Topic 須雙端更名。
- `image`、`@robot/image` 與本機專線各自獨立。不允許 `@robot/!detector/image` 或
  `!detector/@robot/image`。一般訂閱不能接專線，借讀也不能指向一般或遠端 Topic。失敗不自動換模式。
- UI 可顯示兩端、方向、狀態與傳輸統計，不得預覽內容。Recorder 全錄略過專線，不列為待補訂。
  明確指定專線時回報不支援。網路服務不得匯入或匯出專線。這些限制由 Bus 執行，不能只靠前端隱藏按鈕。
  不承諾防範同帳號原生程式繞過框架直接操作共享資源。

## Publisher 等待契約

`PublisherOptions::reader_wait_timeout` 採用可省略的毫秒值，登記時固定。
不新增全域 Param、Kconfig 或隱藏重試。只計算本次預留下一格時等待既有讀者的時間。
不限制配置、借出後填值、`commit()`、通知、回呼或整個 API 的耗時。

| 值 | 下一格可用 | 下一格仍受讀者保護 |
| --- | --- | --- |
| 省略 | 照常取得 | 等到安全、關閉或資源退役 |
| `0ms` | 照常取得 | 不等待，回 `ReaderTimeout` |
| 正值 | 照常取得 | 從首次確認碰撞起，共用一個單調時鐘期限。到期回 `ReaderTimeout` |
| 負值或換算溢位 | 拒絕登記 | 拒絕登記 |

不跳格、不覆寫借讀中資料、不自動擴充。多個 Reader、重查或排程延遲都不重設期限。
已進入等待後，恢復執行時若期限已到，即使這時 Reader 已離開也不再搶寫。OS 排程可能讓實際返回晚於期限。

| 結果 | `push()` | `get_next()` |
| --- | --- | --- |
| 可發布 | 成功提交後為 `Published` | 可用 WriteLoan，尚未發布 |
| Lazy 無需求或交接 | `NoSubscribers` 或 `NotReady` | 不可用，保留相應原因 |
| 讀者等待到期 | `ReaderTimeout` | 不可用，原因為 `ReaderTimeout` |
| 參數、容量、重入、關閉或實際資源故障 | 原有 Result 錯誤 | 原有 Result 錯誤 |

`ReaderTimeout` 是有值但未發布的結果，與控制請求失敗的 `ErrorCode::Timeout` 分開。
以 `WriteLoan::skip_reason()` 查詢此次未取得借用的原因。可用借用沒有略過原因。
不可用借用不占名額，不能解參考或提交。過期與移出仍依[既有借用規則](LAZY_PUBLISHER.md)。

下例為回傳 `vinc::Result<void>` 的單次發布函式片段。`publisher` 是登記成功後保留的 Publisher。

```cpp
auto loan = publisher.get_next();
if (!loan) {
    return std::unexpected(loan.error());
}

if (!loan->available()) {
    if (loan->skip_reason() == vinc::message_bus::PublishStatus::ReaderTimeout) {
        ++frames_skipped_by_reader_timeout;
    }

    return {};
}

fill_frame(**loan);
return publisher.commit(*loan);
```

到期時保留原資料與讀取順序，不推進 head、發布序號、Topic 計數、時間戳或訂閱游標，不發送新資料通知。
Publisher 下一次仍可嘗試同一格。讀者尚未保護的歷史資料仍可能正常被覆蓋。
每次實際碰撞計一次，到期另計一次，記錄目前、累計與最長等待時間。碰撞、逾時及確認遺失分開顯示。

例如兩格中已有 A、B，讀者仍在處理 A。下一筆 C 等待 5 ms 後逾時，兩格仍是 A、B。
此時碰撞與逾時各增加一次，C 從未發布，不算訂閱端遺失。讀者釋放 A 之後，下一次成功寫入才取代 A。

## 借讀期間

1. Context 保留現行批次上限。輪到這一筆時才取得讀取保護，核對映像、schema 和來源，交付唯讀檢視。
   每個訂閱同時最多一筆借讀。相同專線循序派送，不同專線可由不同 Topic worker 處理。
2. 檢視、子欄位、陣列元素與迭代器只限此次 callback 的執行緒、此次 callback 期間使用。
   需要保留或移交其他執行緒時，在 callback 內明確 `copy()`，取得含訊息身分與時間的獨立副本。
3. 正常返回、例外、停止或已讀取但取消派送，都先撤銷檢視，再交回讀取保護。已開始的合法讀取不能因退訂、
   來源消失或 Lazy 交接而失去映射。只有安全釋放或中央確認持有程序已退出，才可重用 Reader 名額。
4. 逾時、暫停及心跳中斷均不能強制解除借讀。應避免雙方各自持有借讀再無限等待寫回對方。
   若需要雙向處理，可先複製必要資料並退出 callback，或在相關 Publisher 設定有限等待並處理未發布結果。

## 專線退訂

| 操作 | 結果 |
| --- | --- |
| 借讀期間呼叫 `close()`，包括在自己的 callback 內呼叫 | 立即回 `OperationInProgress`。本次關閉失敗，訂閱仍有效，後續訊息仍可觸發 callback。框架不排隊、不自動重試。 |
| 沒有進行中的借讀時呼叫或重試 `close()` | 等中央確認退訂與回收後才回報成功。 |
| 借讀期間銷毀 Subscriber，包含容器 `clear()` | 立即停止新派送，讓已准入的借讀安全結束，再由框架送出退訂。 |

只有收到 `OperationInProgress` 時才適用上表的保留訂閱保證。
若退訂已送出但未收到確認，依[既有回收契約](DESIGN.md#endpoint-release)處理，不能推定訂閱仍有效。
