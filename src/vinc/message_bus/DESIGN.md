# Message Bus 實作紀錄

本文記錄目前實作及驗證邊界，公開使用契約見 [README](README.md)。

## 責任

- `BusManager` 在中央專用執行緒管理 topic schema、Publisher／Subscriber 註冊、共享記憶體名稱、
  reader index、預算及回收。ModuleManager 的監督執行緒只送控制工作、通知已確認程序退出。
- Module watchdog 是 Session application frame 的唯一讀取者，依 Domain 路由；Message Bus Client 以
  request ID 配對回覆，Attach／Detach 只更新小型 topology，mapping 在 Subscriber 呼叫執行緒完成。
- `Publisher`、`Subscriber` 在子程序直接操作 OSAL mapping。資料發布／讀取不經中央 BusManager 或 Socket。
- `message_storage` 負責生成 class 的 offset 映像、容量與驗證；`adopt_record` 接管已複製的 buffer，
  避免接收端再次複製整筆映像。C++ class、虛擬函式表與程序內的所有權物件不放在共享區。

<a id="dispatch-readiness"></a>

## Dispatch readiness / 派送前檢查

每筆訂閱有自己的來源狀態。第一次讀取會取得當前來源表。確認後的擷取與讀取可重用本機映射，
不再反覆複製整張表。控制端只保留訂閱的弱參照，不持有讀取鎖或延長訂閱的使用期限。

| 狀態 | 判斷與轉移 |
| --- | --- |
| `Changed` | 初始狀態。Attach、Detach、快照替換或來源確認結果使對應的訂閱重新進入此狀態。 |
| `Refreshing` | 讀取者在控制鎖內取完快照後設置，解鎖後才開啟映射。失敗時仍須重試。 |
| `Current` | 只有同步成功且狀態仍為 `Refreshing` 時才能切換。同步期間收到的更新優先，不會被舊快照蓋掉。 |

待中央確認的缺失來源不反覆重開，其餘來源照常交付。收到確認後，下一次讀取重試或移除。
Session 關閉時必須回到正式讀取路徑取得錯誤。這些狀態只存在於本機，不改變跨程序 RingBuffer 布局。
同一程序內的 Host 與 Plugin 都會存取本機來源表，須遵守[入口相容性契約](../module_system/README.md#plugin-compatibility)。

`detail::needs_dispatch()` 給排程端判斷本輪是否值得擷取。本機已關閉的訂閱略過。
檢查以非阻塞方式取得統計鎖，讓來源和映射在比較期間有效。取不到鎖、狀態未確認或有未讀資料
都回報需要檢查。逐來源比較共享 `head` 和本機原子游標，只有原本的資料操作持有人能推進游標。
檢查不取讀取鎖、不開映射、不碰 payload 或 Reader 保護，也不保證下一次讀取成功。

排程端必須再檢查先前無工作的訂閱。等待、補查期限及批次規則見
[Pump 契約](../module_system/PUMP_READINESS.md)，Bus 不建立計時執行緒。

<a id="endpoint-release"></a>

## Endpoint release / 端點回收

- Each registration reserves one local release record before sending its request. Local retirement waits for the protected read/write operation, detaches the endpoint, and appends its record in FIFO order. A full control queue never forces a destructor to drop that record.
- A dedicated read keeps its own mapping and Reader token through callback return. During this interval `close()` fails with `OperationInProgress` and leaves the handle usable. Destruction stops new dispatch immediately. The lease revokes views and returns the token before it enqueues any deferred release.
- Bus v12 carries at most 16 releases in a request. The Host allows one outstanding batch. Its existing watchdog advances cleanup independently of pump. A send rejected before admission can retry within the batch deadline. Once admitted, a batch with an unknown outcome is recovered through session failure and confirmed process exit.
- 中央先驗證整批長度、端點種類、重複 ID 與持有人，再回收；清除空 Topic 後才回覆。ACK 確認中央登記與預算已釋放，其他 Module 處理拓樸通知仍各自進行。同一 Host 的後續控制請求只等進入時已排入的回收序號。共享記憶體收發維持原路徑。
- 等回收 ACK 與送出後續請求共用原期限。等待 ACK 到期回 `Timeout / CloseRegistration`；ACK 已確認、呼叫端恢復時期限已到則回 `Timeout / Request`。兩者都在分配新 request ID 之前返回，Session 可繼續使用。變更請求已送出後才逾時，結果仍屬未知，依既有政策關閉 Session。

## RingBuffer 布局與原子操作

每個已配置的 Publisher 有 control 與 payload 兩個命名共享區。同 Topic 共用 counter。純 Idle Lazy 登記不配置上述資源，詳見[交接契約](LAZY_PUBLISHER.md)。
建立期間，每個名稱從 reserve 成功起各自負責回滾。排他建立失敗且 OSAL 確認無自有名稱時只撤銷 journal 預留；已取得的名稱依平台清理；無法確認者留給同名 App 重啟復原。control 與 payload 都完成映射後，兩筆名稱才交給 RingBuffer。Publisher 註冊保留最初失敗，清理錯誤另按名稱記錄。此流程只在建立或回收時執行。

固定 header 128 bytes，每 slot metadata 64 bytes，每訂閱 reader token 64 bytes。
payload 有 N 個固定 byte budget 的位置，stride 對齊 8 bytes。現行[控制區 v6](include/vinc/message_bus/detail/ring_buffer.hpp)
的 128-byte header 將 slots 和 readers 存為相鄰 u32，保留配置世代、匯入隔離旗標及讀者逾時計數。開啟時核對 magic、版本、schema、尺寸、實例與 epoch。
訊息映像維持 message_storage v2。

不可變 header 在對外註冊前建好；運作中的共享欄位一律透過 OSAL `SharedWord` 存取。
OSAL 提供 native sequentially-consistent 64-bit load/store/CAS/add，不使用程序內 mutex fallback，
也不使用可能依賴程序內位址的 `std::atomic::wait/notify`。Windows 的 atomic load 以 Interlocked RMW 實現，
所以控制區各端都需 ReadWrite；Subscriber 的 payload mapping 是 ReadOnly。

gate 高 62 bits 是該 RingBuffer 全域遞增的 reservation generation，低 2 bits：

| 值 | 狀態 |
| --- | --- |
| 0 | generation 為零時為 Empty，非零時為可恢復的暫時關閉。候選讀取延後判定缺口。 |
| 1 | Ready |
| 2 | Draining：拒絕新讀者，等待既有讀者 |
| 3 | Writing：只有 Publisher 可寫 |

generation 每次成功保留位置就增加，包含之後發布失敗的 reservation；不會因重用不同 slot 而重複。
每 slot 有自身 sequence、Unix timestamp、monotonic timestamp、topic count、image size。
兩個時間皆用 SharedWord 寫入及讀取，排序只比較 monotonic timestamp；額外欄位使用原 reserved word。RingBuffer head 是最後成功發布的 sequence。
`gate=Ready` 後最後更新 head，這次 head store 是 publication point；讀者不接受 sequence 大於所觀察 head 的 slot。
正常Publisher操作在本機序列化，所以 head 按自身FIFO增加。

## 讀取保護與寫入期限

1. Reader 原子讀取候選 gate、metadata，再驗 gate 未變。
2. Reader 在其專屬 reader index 寫入該候選的完整 gate token，再驗 gate 仍相同且 RingBuffer alive。
3. 一般讀者只在受保護時複製 payload。專線讀者在保護內驗證映像並派送唯讀檢視，回呼返回或失敗後先撤銷檢視，再清 token。
4. Writer 以 CAS 關閉 Ready。無限等待使用 Draining，有限等待或匯入使用同 generation 的暫時關閉狀態，逐一檢查 reader tokens。
5. 全數釋放後才配置新 generation 並寫入。有限等待從首次碰撞計算，期限優先。到期時原樣恢復 gate，增加一次逾時計數，不提交也不跳格。詳見[等待契約](DEDICATED_TOPICS.md)。

SC 順序使「Reader 宣告／再驗」與「Writer 關閉／掃描」可比較：
若 Reader 再驗先於關閉，Writer 掃描會看到其 token，除非 Reader 已完成並清零；
若 Writer 掃描先於 Reader 宣告，Reader 再驗時只可讀取仍為 Ready 的同一筆資料，包括未寫入即還原的原始 token。
因此 Writer 不會覆寫正在成功保護的 payload。metadata 本身也是原子 word，候選檢查不先碰非原子 payload。
新讀者無法延長已關閉 slot 的舊世代，避免不斷加入讀者造成該回收等待永遠清不完。

這不保證 OS 一定排程 Reader，也不保證 memcpy 有固定時間上限。等待中 yield 後每 1 ms 再檢查，
有限等待每次最多睡到剩餘期限。OS 排程仍可延後實際返回。碰撞統計只計 Writer 確實觀察到占用的嘗試。

reader index 屬於訂閱而非執行緒或 OS PID；同一 Subscriber 的 read 序列化。
中央只在該訂閱已正常 quiescent 退訂，或其唯一 process generation 確認退出後清 token／重用 index。
單憑 heartbeat 逾時不可清 token。Writer 可依設定放棄這次寫入，預設持續等待。
只有 Reader 主動釋放或中央確認持有程序退出才能回收。使用者回呼在本機派送執行緒執行，期間不持有 Bus 操作鎖。

<a id="notification-flag"></a>
## Notification coalescing / 合併發布通知

Only the candidate parallel coordinator requests this optional resource. Each
receiver generation has one 24-byte layout with three aligned OSAL shared words.
The creator publishes the signature last, after the owner and initially disabled
state. Check the owner, format and wire version before using the mapping.
The retired v9 bitmap and v10 flag must never be interpreted as each other.

- 中央用已驗證的接收世代與 App Journal 配置一份共享區，中央獨占名稱回收權。
  Host 透過既有控制執行緒申請、映射及確認，重試沿用原物件。中央確認後才把名稱交給相關
  Publisher Host。公告與復原快照走原分頁協定，不擴大 Advertise 回覆。
- 每個發布 Host 依接收世代共用映射。快照持有舊路由至最後一次使用結束，接收端重啟取得新物件。
  準備或映射失敗沿用直接通知與既有低頻重建，記錄獨立診斷。OS 發送成功不能清掉映射故障。
  錯誤的控制格式、世代或矛盾的名稱依原協定拒絕。
- 原子狀態字的低兩位為 enabled、pending。只有平行協調端能開啟合併。在掃描前把整個狀態
  交換為 enabled。尚未開啟或已停用時忽略 pending，即使最後確認延遲也維持直接通知。
- 成功提交後，健康的發布路由對狀態字做一次原子 OR 設定 pending。僅當先前兩位都已設定才省略
  OS 通知。所有提交都參與原子交接。失敗、未提交 Loan、無訂閱而略過的 Lazy 發布不參與。
  路由安裝、故障重建及退避後的試送不合併。沒有可用 sender 的路由不取得通知責任。
- 取得責任後若發送失敗，保留提交、記錄失敗，不反向清除可能已屬於下一輪的 pending。
  發布程序此時退出也可能漏掉一次喚醒，接收端依[分批掃描與補查](../module_system/PUMP_READINESS.md#coalescing)前進。
  省略通知不算成功、失敗或恢復。成本仍隨目標 Module 數增加。

<a id="network-endpoints"></a>

## Network endpoints / 網路端點

Only the central Manager grants the network role, bound to a Module generation
and Session. A remote registration carries two fields, an instance of at most
48 bytes and an unchanged local Topic of at most 256 bytes. Browsing and
metadata show the complete `@instance/topic` address. The central registry
serializes admission, schema checks and retirement.

- Export attaches to a live local Publisher set. Losing the last Publisher revokes
  all export readers, freeing the old schema. Independent images already copied
  remain valid. The service observes `Closed` once its topology catches up.
- Import uses one local Publisher per remote source. The first local subscription
  establishes the demand ID, shared until the last one leaves. That last release
  retires every imported ring before its ACK. A late advertisement cannot reuse
  the previous ID. Already-revoked handles still owe one release, matched by
  owner, operation and endpoint ID.
- An imported image retains its source Module name and UTC. The receiving Bus
  assigns the Publisher ID, Topic count and monotonic timestamp. Generic
  validation precedes reservation. A typed layout failure quarantines only that
  ring and is visible to the importer. The pump skips the rejected source.
- For imports, a writer temporarily closes a ready gate using its nonzero
  generation and state bits `00`. If a reader still holds the slot, the writer
  restores the original token. The incoming image is dropped with
  `NotReady`. Readers encountering this tentative gate defer gap accounting.
  A local Publisher with a finite reader deadline also uses this reversible
  gate, reporting `ReaderTimeout` on expiry. An unlimited local wait still drains.

中央以 Module 世代及 Session 授權網路服務。登記時 VINC 名稱與原本的 Topic 分開編碼，
瀏覽與訊息顯示完整位址。匯出只在本機有 Publisher 時建立，最後一個 Publisher 離開
即撤銷匯出訂閱，避免舊 schema 占位。相同位址的本機訂閱共用需求世代，最後一筆
退訂確認前撤銷所有匯入來源，舊世代無法重新加入。已撤銷端點仍按原持有人與 ID 回收。

匯入保留來源名稱與 UTC，由本機配置 Publisher ID、Topic 計數與單調時間。通用驗證
先於占用寫入空間。具體欄位不符時隔離這個來源並回報給匯入端，其他來源繼續派送。
匯入端遇到讀者保護時復原原始 gate，略過新資料並回 `NotReady`，暫時關閉的 gate
不算覆寫。一般發布者仍依既有契約等待讀者。驗證入口為 `message_bus.network`。

## Message Bus Domain=3 的 v12 控制協定

沿用共用 Socket v1 framing、big-endian 整數與 u32 長度字串。
Operation 的高 byte 為 Bus 版本 12，低 byte 為操作編號；v1 的 1–6 及 v2 至 v11 的 wire 操作已退休。
中央 `submit()` 在工作入列前驗證，Client dispatcher 在處理回覆／拓樸前驗證，
舊／未知版本拒絕並由接線關閉會話，不做 capability negotiation 或舊格式 fallback。
新 Client 的 v12 request 對舊 BusManager 是未知操作；不因 payload 長度碰巧可解析而接受。
此變更不修改共用 Socket framing、當時的 Module bootstrap（目前版本見 Module System）、Lifecycle／Command 欄位。

| Operation | Kind | Payload |
| --- | --- | --- |
| `0x0c01` Advertise | Request | topic string、schema u64、presence u32、存在時的 slots u32／bytes u64 |
| `0x0c02` Subscribe | Request | topic string、schema u64、start u32（0 oldest、1 new-only） |
| `0x0c03` ClosePublisher | Event | Publisher ID u64 |
| `0x0c04` Unsubscribe | Event | Subscription ID u64 |
| `0x0c05` Attach | Page record | Descriptor、reader count u32、每筆 subscription ID u64／reader index u32／起始 floor u64 |
| `0x0c06` Detach | Page record | Publisher ID u64、count u32、該 Host 的 Subscription IDs u64 |
| `0x0c07` ListTopics | Request | 字典序游標 string；回覆已登記 Publisher（含 Idle）的 Topic 清單 |
| `0x0c08` InspectTopics | Request | 字典序游標 string；回覆單一 Topic 的有界診斷 |
| `0x0c09` ListTopicConnections | Request | 有界連線分頁游標；回覆發布／訂閱登記 |
| `0x0c0a` EnableNotifications | Request | Subscription ID u64；成功後空 body，只啟用該 owner 的訂閱 |
| `0x0c0b` NotificationRoutesChanged | Page record | Publisher ID u64、route count u32、各 route 的 MID u64／name string |
| `0x0c0c` ReleaseBatch | Request | count u32、每筆 release operation u32／endpoint ID u64 |
| `0x0c0d` CheckSource | Request | Topic、Subscription ID、Publisher ID，訂閱 ID 為零時附寫入端 epoch u64；成功回覆 present u32 |
| `0x0c0e` SyncPage | Event | generation、transfer serial、page index、base／target revision、mode、final、records |
| `0x0c0f` SyncAck | Event | generation、transfer serial、page index、Staged／Applied／Resync |
| `0x0c10` QueryTopics | Request | versioned, filter-bound lightweight Topic pages |
| `0x0c11` InspectTopic | Request | versioned exact-name diagnostics |
| `0x0c12` QueryTopicDiagnostics | Request | filtered, bounded Topic summaries |
| `0x0c13` SubscriberCountChanged | Page record | Publisher ID u64、訂閱端點總數 u32，僅 Lazy 且數量非零時附 Descriptor |
| `0x0c14` ListSubscribers | Request | 精確 Topic string、after u64、ceiling u64 |
| `0x0c15` PrepareNotificationFlag | Request | u32，0 請求、1 確認。成功回覆接收世代 u64、共享區名稱 string |
| `0x0c16` NotificationFlagTarget | Page record | 接收世代 u64、共享區名稱 string，僅傳給有關發布端 |
| `0x0c17` ImportSource | Request | instance string、Advertise 的本機 Topic 及容量欄位、來源 Module 名稱 string、需求世代 u64 |
| `0x0c18` ExportSource | Request | 與 Subscribe 相同，僅限目前已有 Publisher 的本機 Topic |
| `0x0c19` SubscribeRemote | Request | instance string、Subscribe 的本機 Topic 及 schema、start |
| `0x0c1a` ListDemands | Request | 排除式 after string。回覆 count u32（最多 32）、每筆 instance string、Topic string、schema u64、需求世代 u64，最後 next string |
| `0x0c1b` AdvertiseDedicated | Request | 接收者名稱 string，接著是 Advertise 欄位。等待期限屬於本機 Publisher，無須傳送。 |
| `0x0c1c` SubscribeLoaned | Request | 發布者名稱 string，接著是 Subscribe 欄位，start 必須是 1。 |

專線只傳對方名稱與一般本機 Topic。中央依可信 Session 補齊本端身分，取得 [完整方向鍵](DEDICATED_TOPICS.md)。每個角色限一個，配對時記錄已提交的 head。目錄、診斷、連線分頁同時受列數與實際編碼長度限制，完整鍵最多 516 bytes。

中央按 Host 世代維護一頁在途。每頁上限 16 KiB，記錄使用 u32 類型及 u32 長度。
差異按 Publisher 分組，一組最多 128 筆 reader。中央寫入佇列暫滿時，工作執行緒
10 ms 後重試；等待 ACK 時沒有輪詢。Host 的 ACK 若遇背壓，由既有 watchdog 重試。
`BusManager::topology_status(generation)` 供框架查詢 applied、target 與最後進度的單調時間。

每個 Host 最多保留 64 筆／64 KiB 待送差異，另有最多 64 KiB 用來保存快照中尚未讀取、
卻正在被修改的 Topic 舊紀錄。這兩種歷史共用全 App 的 4 MiB 預算。
已準備的單次差異傳輸最多另占 64 KiB／Host；快照逐頁編碼，同時僅保留一個待送頁及
單一 Topic 的編碼工作空間。以上是控制資料預算，容器管理、OS 佇列及原有關係表另計。
Host 收件端保留單次傳輸的暫存關係，直到完整提交或被新 transfer 取代。

快照第一筆為 SnapshotCut（tag 1，u64 最後已分配端點 ID）。中央按 Topic 名稱排序分頁，
僅保存這個 Host 尚未讀到、又將改變的關係。若舊紀錄預算耗盡，當前頁收到 Staged
後換用新序號重新補查；舊版從未對使用者可見。變更停止後，健康的 Host 可以在原
Session 收斂。登記回覆先安裝初始來源或路由；快照只取代 cut 以內仍在本機的端點。
讀者按 Publisher ID 保留既有游標。端點回收 ACK 與拓樸套用 ACK 分開。


Advertise presence bit 0 表示 slots、bit 1 表示 bytes，bit 2 選用 Lazy（不另附值）。依序只傳存在欄位，拒絕未知 bit、截斷及尾隨資料。
省略值與框架驗證／修正見 [Publisher 預設契約](PUBLISHER_DEFAULTS.md)。
Advertise 成功 body 為解析後 requested slots u32、Descriptor、訂閱端點數 u32、完整 route list。route 依非零 MID 嚴格遞增，
名稱僅允許 1..24 ASCII 字母、數字、底線、連字號；來源為中央可信的啟動紀錄，非 Module payload。
v12 不接受舊端。控制 framing 與錯誤 envelope 未改版，RingBuffer 使用 v6，訊息映像維持 v2。

路由依 Publisher／目標 Module 世代合併，只有 Context callback 訂閱啟用；純 get_last 不啟用。
route count 受 reader 上限約束，也受 16 KiB 控制封包 byte 上限約束。啟用時預留最大 Descriptor
及回覆 tag／resolved requested slots／訂閱端點數的空間；超限回 CapacityExceeded，保留既有路由，不以斷線代替容量錯誤。
發布後的通知失敗只更新診斷，不反轉提交成功。退訂／確認退出時先回收 reader，再更新路由；
拓樸編碼／傳送的配置例外沿用 Detach 邊界，關閉無法同步的接收會話，不中斷其他 owner 的清理。
跨元件等待、重試、生命週期與診斷契約見 [Pump wakeup](../module_system/PUMP_WAKEUP.md)。

Response 沿用 request／operation，先放 u32 tag：0 成功、1 失敗，其他值拒絕。
失敗 body 為 Error envelope：u32 version=1、u32 record count（1..16）、u32 flags
（0 或 1；1 表示省略中間原因）。每筆 record 依序為 domain u32、code i32、operation i32、
native source u32、native value i64，共 24 bytes。全部 big endian，有號數保留位元表示。
第一筆 domain 必須為 MessageBus，原因 domain／code／operation／native source 的未知值保留；
目前層的未知錯誤碼與操作碼亦保留，不以 enum 最大值拒絕。

錯誤版本、非法 tag／flags／筆數、截斷、額外 bytes，以及只有一筆卻宣告省略原因均拒絕。
wire 最多 16 筆，不隨本機原因鏈容量改變；超出 wire／本機容量時保留目前層、最近原因與最深原因，
並標記省略。完整驗證後才重建 Error，不直接傳輸 C++ 布局。
合法的遠端 `Protocol` 錯誤與損壞封包是不同結果：前者交付呼叫端，後者關閉會話。
Subscribe 成功附 subscription ID u64、count u32、Attachments。
Descriptor 依序為 id、owner generation、schema、rank、epoch（皆 u64），slots、readers（u32），bytes（u64），
control name、payload name、counter name、publisher name（strings）。Attachment 再接 reader index u32、floor u64。
Eager 使用 epoch 0。Idle Lazy 登記回覆使用 epoch 0 與三個空共享名稱。已啟用的 Lazy 使用非零世代與完整名稱，Attachment 不可指向 Idle。
floor 是該來源初始游標，只影響 callback 批次讀取。

接收 Subscribe Response 時先建立 topology 才喚醒等待者，避免後續 Attach 先被當成未知訂閱而丟失。
正常 Unsubscribe 後抵達的舊拓樸事件可忽略。Publisher retire 與讀者尚未處理 Attach 可競爭；
若首次開啟 control 或 payload 共享區收到 OSAL NotFound，略過該來源。其他來源仍可讀；
所有來源皆無可讀資料時，`get_last()` 回 NoPublishedData，pump 繼續下一項工作。
其他原生錯誤照常交付。控制面補查期間，讀取與 pump 均不等待回覆或重開該來源。

Bus v12 的 CheckSource（`0x0c0d`）為唯讀 Request，body 依序為 Topic string、Subscription ID u64、
Publisher ID u64。訂閱 ID 為 0 時另附非零 epoch u64，中央核對發布者持有人和在役世代，避免舊確認影響新映射。
訂閱 ID 非零時，中央依已驗證的 Session owner 確認這筆訂閱與來源的關係，回覆標準成功 envelope
與一個 u32（0 已移除、1 仍存在）。後者允許下次讀取重新開啟；同一名稱仍不存在時回報首次原生錯誤。
每筆尚待確認的關係只入列一次，既有 Host 控制執行緒每次最多送一筆在途查詢。
傳送背壓、中央工作佇列滿或回覆遺失時，依既有 Bus 請求期限延後重試；查詢逾時讓其他待查來源先行。
Detach／本機退訂會撤銷相關待辦，晚到的舊回覆不會恢復端點。新舊程序混搭時，舊中央遇未知操作依原協定拒絕。

## 驗證對照

- `message_bus.cleanup`：請求送出／回覆複製／註冊解碼／部分映射後的配置失敗、pending 名額回收、
  已知 ID 回滾與未知結果關閉、畸形 Advertise 成功回覆拒絕、單一註冊名額及精確預算重用。
  跨 topic 退出案例驗證 Detach 例外／Result 失敗不阻斷其他通知或死亡 Reader token 清理。
  使用同元件原始碼的編譯期測試入口、真實 Socket 與 mapping；退出 owner 為停止存取的 fixture，
  不代表實際 OS 記憶體耗盡。詳細邊界見 [README 重審修正](README.md#2026-10-05-重審修正註冊回滾與退出回收)。

- `message_bus.error_protocol`：原因鏈 round-trip、未知負數代碼、不同接收容量截斷、
  靜態 catalog、Storage 轉接、非法版本／tag／flags／筆數／長度／目前層 domain，
  以及中央在入列前拒絕 v1 與未知操作。
- `message_bus.error_process`：父程序透過真實 Socket 回覆合成 OSAL 原因、未知 Bus 代碼、
  截斷鏈與合法 Protocol 錯誤；子程序經 Client 訂閱／Runtime dispatcher 取得並檢查完整 Error。
  驗證失敗回覆不建立拓樸，v1 Detach 事件被拒絕，以及請求編碼失敗保留 Control Channel 原因。
  此 fixture 注入數字診斷，沒有注入 OS 資源耗盡。

- `message_bus.ring_buffer`：不同程序／不同虛擬位址的共用 counter（4 × 20,000 次）、同主機時間，
  timestamp／Publisher順位比較、schema與溢位拒絕、gate關閉拒絕新讀者、保護中不覆寫、
  ABA世代拒絕、保留最新、慢讀者跳過、碰撞統計、3,000次併發payload完整性、
  非8倍數byte上限、世代及counter耗盡拒絕。
  可讀性整理另補控制區與 payload 名稱衝突，確認建立失敗只回收本次建立的資源。
- `message_bus.module`：真正獨立Module程序，多Publisher加入與退出、2 MiB及巢狀生成訊息，
  本機push／直接loan、schema不符／超量拒絕、未commit／丟棄loan仍禁止再借，
  oldest／new-only游標、last 不推進內部批次游標、讀者落後、Publisher崩潰隔離及重新加入。
  測試專用入口將讀者停在保護複製邊界，讓Writer等待超過heartbeat timeout；
  驗證heartbeat持續，再讓讀者程序崩潰，確認中央回收lease後Writer繼續並記錄等待時間。
- `message_bus.shell`：真實Shell啟動兩個messageBusExample程序，執行push、重複last、loan、commit、callback 與 stats。

測試有 CTest 總時間限制及 OSAL 子程序回收。通過測試不代表窮盡所有排程／故障時序，
亦不構成Linux／macOS驗證、吞吐量結果或硬即時保證。

### 本次執行結果

2026-10-05 回收修正：Windows Debug／Release 相關目標重建成功，六項 Message Bus 測試與
`module.process` 各 7／7 通過（24.61 秒／20.27 秒）。Linux／macOS 未驗證。

2026-10-05 統一錯誤遷移：Windows Debug／Release 完整建置及相關測試各 17／17 通過；
最終 Debug 的兩個錯誤測試另重跑通過。範圍、工具鏈與限制見 [README 本輪驗證](README.md#本輪驗證2026-10-05)。

2026-10-03 可讀性整理：Windows x64／MSVC Debug、Release 完整建置及 SDK header smoke 通過，
CTest 各 26／26 通過（46.91 秒／40.78 秒）。RingBuffer 名稱衝突回收案例納入既有 `message_bus.ring_buffer`。
共享布局欄位、控制 codec 與關鍵原子操作順序已比對；Linux／macOS 未執行。

2026-10-01：Windows x64、MSVC 19.51.36257、Windows SDK 10.0.26100.0、
CMake 4.3.2、Ninja 1.13.2。Debug／Release 都完整重建，最終兩種組態各 15 套 CTest 全部通過。
Debug 總測試時間 24.52 秒，Release 20.81 秒；這是測試執行時間，不是效能基準。
沒有執行 Linux／macOS 原生驗證，沒有建立跨平台部署保證。

## Diagnostic response v3 / 診斷回覆

InspectTopics 沿用 Response tag／Error envelope。成功 body 為 version u32=3、topic count u32（0..1），
每筆 name string、schema u64、subscriber count u32、lost／overwrite／oversized u64、publisher count u32（0..32）。
每 Publisher 依 id u64、owner u64、name string、requested／effective slots u32、
max message bytes／shared bytes／published／collisions／total wait／longest wait／current wait／reader_timeouts／ring_epoch u64 編碼。
`ring_epoch` 是同一 Publisher ID 內的監測世代。零表示未配置。Eager 只有一個世代，
固定回 1，原始 Descriptor 的 epoch 不變。Lazy 使用當前 RingBuffer 的世代。
ListTopicConnections 的請求與回覆使用[查詢標頭 v4](#topic-query-protocol)，每筆在 MID 後附 ring_epoch u64。
Subscriber 的該欄必須為零。連線分頁順序及游標仍依登記，不依配置世代。
最後為 next string。非空時必須等於該頁最後名稱。本機名稱最多 256 bytes，遠端位址最多 306 bytes，專線完整方向鍵最多 516 bytes。ID 嚴格遞增且非零，
schema 非零，slots 與 readers 依既有布局範圍驗證；不以同時一致為前提比對統計大小。
最壞單頁小於既有 16 KiB frame，與診斷版本常數集中於 detail/diagnostics_protocol.hpp。
沒有 Publisher 但仍有 Subscriber 的 Topic 可以出現；多頁掃描不是登記表的交易快照。

ReaderSlot 的診斷原子不參與保護判斷；只清 lease 與回收 index 時重設是不同操作。
CPU／控制開銷來自查詢及有漏失時更新共享計數，不掃描 payload 或每筆送 Socket 通知。

<a id="subscriber-demand"></a>

## Subscriber demand / 訂閱端點同步

Each Publisher receives its initial count in Advertise. Subscription changes send
absolute counts through the existing paged topology stream, including snapshots.
Only the affected Publishing Hosts receive them. A count update alone never opens
notification handles or wakes readers. The Host installs the initial count on
receipt so a delayed registration caller cannot overwrite a newer update.
For active Lazy sources each update includes a complete descriptor. The Host
switches the epoch with the topology commit and maps on the first write.
The central worker never waits for that mapping.

啟用中的 Lazy 來源每次都附完整 Descriptor，讓 Host 經快照直接取得最新世代。退役時清除目前映射，但既有借用仍持有舊映射。
中央按訂閱端點計數。登記、退訂或確認程序退出時更新，啟用 callback 不重複計數。
快照保存變更前的值，對每個仍在快照範圍內的本機 Publisher 各送一筆計數和路由。
Host 驗完最後一頁才套用。相同端點的多筆差異取最後值。舊 transfer、
已關閉端點和其他世代的頁面不能覆蓋新狀態。讀取單一計數不保證多個 Publisher
之間的一致快照。

`ListSubscribers` is a read-only request. Look up the exact Topic and seek the
first subscription ID greater than `after`. The initial cursor is (0, 0).
The first response sets `ceiling` to the largest current subscription ID, or
zero for an empty Topic. Each continuation uses the last returned ID and the
same inclusive ceiling. The server keeps no cursor state.

成功回覆依序為 ceiling u64、count u32（0..32）、more u32（0 或 1），再附
count 筆 subscription ID u64、MID u64、Module 名稱 string。MID 與名稱取自
中央認證的 Session。ID 嚴格遞增且不得超過 ceiling。有下一頁時本頁必須
滿 32 筆。新登記留待下次查詢，尚未讀到的退訂可消失。只查單一 Topic，
不掃全域圖、不讀共享訊息、不建立訂閱。所有頁共用呼叫期限，任何一頁失敗
皆捨棄已收資料，遲到的唯讀回覆沿用現有回收規則。

<a id="topic-query-protocol"></a>

## Topic query protocol / Topic 查閱協定

On Bus v12 the Topic query requests (0x0c10–0x0c12) and ListTopicConnections
(0x0c09) use a big-endian u32 header. Bits 0–23 carry payload version 4.
Bits 24–31 select All (0), Subscribed (1) or InUse (2). Reject unknown values,
older headers and inconsistent responses. Exact InspectTopic uses zero in the
high byte and keeps its diagnostics v3 response. All other replies echo the
request header. The opaque Topic cursor includes the same header. A connection
cursor carries its mode in the request header and its position in the body.
Keep the mode unchanged across pages. Rebuild all connected artifacts together.
Ring layout remains v6.

QueryTopics request: version u32, schema u64, search string, cursor string.
Response: version u32, count u32 (0..16), each name string/schema u64/publishers u32,
then next cursor string. Maximum response 12 KiB. Central stops after 128 scanned
entries or 16 matches; it resumes using ordered upper_bound, never rescans the
prefix. The hexadecimal opaque cursor encodes version, generation/search/after
strings and schema u64; maximum 2624 bytes. It is not a security credential.
Decoder checks version, truncation/trailing bytes, filters, names, ordering,
count, response size, generation consistency and cursor progress.

InspectTopic request: version u32, exact name string. Response uses the existing
version-3 diagnostics encoding, count 0..1, empty next cursor, and matching name.
It shares readonly admission and late-reply retirement with other browsing queries.
All errors retain the existing response Error envelope and component wrapping.

QueryTopicDiagnostics (0x0c12) shares the QueryTopics request, cursor format
and read-only admission policy. Success body, big endian, payload version 4:

- version u32, count u32 (0..16)
- per Topic in increasing name order: name string, schema u64, subscriber
  count u32, lost u64, oversized u64, Publisher count u32 (0..32)
- inside each Topic, per Publisher in strictly increasing nonzero ID order:
  ID u64, published u64, collisions u64, current wait in ns u64, ring_epoch u64
- next cursor string, empty only at the end

A row costs 36 bytes plus its name and 40 bytes per Publisher. Admission
reserves 12 bytes for version, count and cursor length plus the entire
2624-byte cursor allowance. All rows and cursor fit the 12 KiB body. A
516-byte key and 32 Publishers fit as the first row. Count each
Publisher/Subscriber pair before sampling shared Reader counters. See the
[work budget and one-row rule](TOPIC_DIAGNOSTICS.md). Resume after the last
consumed key, including filtered-out names. Never advance past a deferred row.
The decoder rejects malformed sizes, ordering, IDs, filters, work overflow,
invalid continuation and trailing bytes. Single-record diagnostics use the same monitoring epoch.

0x0c12 共用輕量清單的搜尋、游標與唯讀期限處理。每筆摘要保留 Publisher ID、
發布次數、碰撞、目前等待時間與 RingBuffer 監測世代。統計包括仍在登記的 Topic 已退場來源之漏收與
超量略過。先檢查剩餘預算，放不下的整筆留至下一頁，不掃描訊息內容。

Bus v12 的登記查詢使用 v4 標頭，高 8 位表示可見範圍，低 24 位表示版本。
InspectTopic 精確查詢使用 All，保留診斷回覆 v3。共享記憶體使用 v6。
QueryTopics 游標綁顯示模式、搜尋、schema 與中央 Bus 生命週期，
最多掃 128 筆／回 16 筆，不累積完整清單。InspectTopic 直接查完整名稱，
回覆 count 0 表示沒有登記，不把它當作通訊錯誤。每頁各自有期限、無全域一致性快照。
