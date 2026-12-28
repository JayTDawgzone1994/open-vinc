<a id="bag-recorder"></a>

# Bag Recorder / Bag 錄製

Recorder uses the [generic image path](IMAGE_RECORDING.md): Bus copies and validates
one owned image, Context delivers it, and the existing disk worker canonicalizes
and writes it. Concrete message classes and per-type subscription/Encoder templates
are no longer compiled into Recorder. Unknown names do not prevent recording.
Windows/WSL Debug and Release regressions, clean relocated SDKs and controlled
cost comparisons passed; see [stage 4](IMAGE_RECORDING_VALIDATION.md#stage-4-validation).
Recorder compilation improved in this fixture; runtime is not uniformly faster.

Recorder 已改用通用映像路徑，不再編譯逐型別訂閱／Encoder。Bus 驗證結構及 hash，
不核對具體欄位 schema；未知型別名稱也保存合法正文。Windows／WSL 的乾淨 SDK、
搬移、多 App 與成本 A/B 已完成，結果見第四階段；不能外推所有負載或宣稱 runtime 全面更快。

The first version provides a Recorder Module, SQLite format, and metadata queries. Player is planned as a separate Module but not implemented. There is no dynamic message loader/schema interpreter.

第一版提供 **Recorder Module、SQLite 錄製格式及 metadata 查詢**。
Player 已決定另作 Module，播放功能不屬於本輪；沒有動態載入訊息或執行訊息描述的直譯器。

<a id="lazy-recording"></a>

## Topic coverage and overload / 錄製範圍與過載

Recorder uses the [ordinary Context subscription contract](../module_system/CONTEXT_CAPACITY.md)
with serial image delivery. There is no Recorder-wide Topic count limit.
`--topic` subscribes only to selected names. Listing [Lazy Publishers](../message_bus/LAZY_PUBLISHER.md)
does not activate them, but `--all` may activate every eligible Publisher. A scan handles one
page and up to eight subscription changes per pump turn. The next scan starts
500 ms after the previous scan ends by default.

Discovery reads only the local Bus directory. This includes already imported
`@instance/topic` sources. Neither `--all` nor `--topic` searches remote catalogs.
Remote prefixes have a separate 50-byte budget. The 256-byte limits on local
Topics, type names and Publisher names remain unchanged.

Recorder 只掃描本機 Bus，包含已匯入的 `@instance/topic`。全錄與指定錄製都不主動
搜尋遠端目錄。遠端前綴最多另加 50 bytes，本機 Topic、型別與發布者名稱各維持 256 bytes。

`--all` skips [dedicated Topics](../message_bus/DEDICATED_TOPICS.md) without
creating a Reader or reporting a coverage gap. Explicitly passing a dedicated
address or directory key to `--topic` returns `DedicatedTopicUnsupported`
before creating the Bag. Historical files retain their original names, including
local names that began with `!` and remote names such as `@peer/!old`.

`--all` 會略過[專線](../message_bus/DEDICATED_TOPICS.md)，不占 Reader 名額，也不計入錄製缺口。
`--topic` 明確指定專線位址或目錄鍵時，建立檔案前即回報 `DedicatedTopicUnsupported`。
舊錄製中以 `!` 開頭的本機名稱和 `@peer/!old` 等遠端名稱仍可照原樣讀取。

If a Topic cannot be covered because subscription resources are exhausted,
the schema changed during discovery or pending metadata is full, Recorder
continues other Topics and retries on subsequent scans. `status` lists the
uncovered names and reasons. `coverage_gaps` counts interruptions, including
recovered ones. `uncovered` counts those still open. A new scan can close a gap
by subscribing or observing that the source has disappeared. These live diagnostics
are not stored in format 3. A completed file confirms finalization, not full coverage.

- Recorder 與一般 Module 共用 Context 容量規則，採單執行緒映像訂閱。錄製沒有固定
  Topic 總數上限，仍受實際記憶體、FD 與 Bus 預算限制。探索清單不啟用 Lazy 來源，
  指定錄製只訂閱選取項目，`--all` 可能讓所有可錄製的 Publisher 配置 RingBuffer。
- 個別訂閱資源不足、探索時型別變動或待寫 metadata 已滿時，其他 Topic 繼續錄製，
  後續掃描再試。`status` 列出缺口名稱與原因。`coverage_gaps` 是累計中斷次數，
  同一段中斷重試不重算。`uncovered` 是尚未恢復或移除的筆數，結束後保留至下次錄製。
  未訂閱期間無法知道漏了幾筆，這些診斷不寫入格式 3，也不灌入遺失筆數。
- `queue_dropped`、`oversized`、`bus_lost` 分別計算佇列拒收、超大訊息與 Bus 覆寫。
  警告合併這三類及新增的缺口，首次立即輸出，之後每 5 秒最多一次，結束時補報剩餘增量。
- 磁碟滿、主資料庫達上限或 SQLite 寫入失敗會停止這次錄製，中央與其他 Module
  可繼續運作。`completed` 只表示錄製完成收尾，不保證完整覆蓋。

[Recorder validation / 實機驗收](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-4)

<a id="使用"></a>

## Usage / 使用

Installed C++ applications also build this same generic Recorder adapter through
[`vinc_add_app()`](../sdk/INSTALL.md); it is a mandatory App member. It is compiled
against the application's generated hash/name catalog only; the core Bag library remains prebuilt.

安裝式 C++ 應用也會透過上述 `vinc_add_app()` 編譯相同的 Recorder 接線，為固定 App 成員。
它只使用應用生成的 hash／名稱表，Bag 核心儲存庫仍使用預編譯版本。

`vinc_add_app()` builds/registers bagRecorder, default instance recorder. It is a Plugin loaded in its own Host process, not central.

`vinc_add_app()` 會建置並登記 `bagRecorder` ModuleType，預設 Module 名稱是 `recorder`。
它是由 ModuleHost 啟動的 DLL／共享 library，不在中央程序內執行。

Central starts `recorder` before the startup script and waits for Ready or failure.
It stays idle until a record command; an official Module failure does not stop central.

中央在啟動腳本前啟動 `recorder` 並等待就緒或失敗；預設待命不錄製，失敗不終止中央。
在 Vinc Shell 或 Tcl 腳本中：

```tcl
recorder record session01 --all
recorder status
recorder finish
# finish 非同步；status 的 finished=1 才表示 worker 已結束。
recorder info session01
```

Record selected topics:

只錄指定 topic：

```tcl
recorder record camera01 --topic camera/frames --topic camera/status
recorder status
recorder finish
```

The official Recorder is a protected **System Module** with one fixed instance.
Use `recorder --help`; ordinary launches of `bagRecorder`, debug start/stop, forget
and unregister are rejected. `finish` finishes the recording, not the process.
Crash recovery starts idle and never replays `record`, appends to an old Bag, or
claims that an interrupted recording completed. Normal framework shutdown still
finishes ongoing recording through the existing bounded stop contract.
See [System policy](../module_system/README.md#system-modules).

官方 Recorder 是固定單一實例的 **System Module**。以 `recorder --help` 查語法；
不接受一般 `bagRecorder` 建立、debug start/stop、forget 或 unregister。
`finish` 只結束錄製，不關閉程序。crash 重啟後回到待命，不重播 record、不追加舊 Bag，
也不宣稱中斷錄製已完成。完整框架正常關閉仍依既有有界收尾契約完成錄製。

The service acceptance test checks SQLite's `completed` metadata after crash and
normal shutdown, rather than only checking that a file exists. See
[System Module validation](../module_system/README.md#system-module-stage3).
服務驗收會檢查 crash 與正常關閉後 SQLite 的 `completed` 狀態，不只確認檔案存在；
驗證範圍與結果見上述 System Module 紀錄。

An idle Recorder can later run record DIR --all. Start another recording after its worker finishes. The target directory must not exist and its parent must exist; no overwrite/append/automatic deletion. Relative paths follow Host cwd; deployment should prefer absolute paths. recorder info DIR queries metadata while leaving the Module available for later recording.

待命時可執行 `recorder record DIR --all`。
上一份 worker 完成後可開始新的錄製。目錄必須不存在、父目錄必須已存在；不覆寫、
不追加既有錄製、不自動刪除舊 Bag。相對路徑依 ModuleHost 的工作目錄解析，建議部署使用絕對路徑。
執行 `recorder info DIR` 可只查資訊；Module 仍保持運作，之後可再下 record 指令。

Recording options:

record 選項：

- Choose --all or one/more --topic NAME, never both.
- --database-bytes N bounds the main database, default 16 GiB/min 4 MiB; transaction temporary space is extra.
- --queue-bytes N defaults 256 MiB pending data.
- --message-bytes N defaults 129 MiB complete shared image, including layout/alignment for typical 128 MiB payloads. It must fit compile-time and queue limits; accounting is complete-image bytes, not array length.

- `--all`，或一個以上 `--topic NAME`，兩者互斥。
- `--database-bytes N`：主資料庫大小上限，預設 16 GiB，最低 4 MiB；交易暫存空間另計。
- `--queue-bytes N`：待寫入資料預算，預設 256 MiB。
- `--message-bytes N`：完整共享訊息映像上限，預設 129 MiB，包含布局及對齊，容納典型 128 MiB payload。
  不能超過編譯期上限或 queue 預算。框架按完整映像計算，並非只算某個 array 長度。

<a id="元件與相依"></a>

## Component and dependencies / 元件與相依

**Notification wait integration (2026-11-09):** Recorder retains Manual mode and
uses [Context waiting](../module_system/PUMP_WAKEUP.md#manual-wait-api-2026-11-09--manual-等待介面).
After callbacks/commands it immediately returns through maintenance to the next
pump. Only empty, non-stopped batches wait. Active recording supplies the next
discovery deadline; idle/draining/finished recording supplies no extra deadline,
so an old discovery timestamp cannot cause a spin. Host still applies its 10 ms
fallback and notification recovery. No new thread or endpoint is introduced.

The obsolete `bag_pump_interval` setting is removed. Discovery resumes 500 ms after a full scan,
checked between batches rather than preempting a running callback. Worker failure
and loss accounting are also checked between batches, including continuous input.
SQLite's separate 100 ms batch interval, queue limits/DropNewest, ownership,
finish/drain and shutdown policies are unchanged. A public wait failure becomes
Bag `WaitFailed` (13), operation `Wait` (8), preserving the Context cause; it ends
the Module main loop through normal lifecycle policy. Native notification faults
that Host can recover remain diagnostics/fallback, not public wait errors.

**已接上通知等待：** 每批有 callback／命令就回到維護檢查再繼續 pump，空批次才等待。
錄製中帶入下次探索期限；待命／排空／完成後不用過期的探索時間。沿用 Host 10ms 補查
及通知恢復，移除固定睡眠參數，不新增執行緒。持續流量也會在批次間檢查探索、故障及
遺失統計；不搶占正在執行的 callback。SQLite 成批等待、滿載丟棄與收尾政策不變。
公開等待失敗以 Bag WaitFailed／Wait 包裝並保留原因鏈；原生通知降級仍由 Host 處理。

This removes unconditional receive-side sleep, not the finite capacity or cost
of copying/serialization/storage. `bus_lost` and `queue_dropped` remain distinct;
no universal zero-loss/Hz guarantee or Combat Bar workload result is implied.
移除的是收訊端固定睡眠，不代表吞吐無限；Bus 覆寫與寫入佇列滿載仍分開計數，
不保證任意流量零遺失，也不宣稱已驗證 Combat Bar 實際負載。

- `vinc::bag` owns SQLite, metadata and the bounded worker. SQLite remains private;
  it consumes the designated Bus image envelope through `vinc::message_bus_client`,
  not central control-service ownership.
- Recorder remains a Manual BaseModule using Context/pumpOnce/waitForWork and
  `detail::ContextImageAccess`. It never operates RingBuffer internals.
- Ribosome generates `message_names.hpp`, a standard-library-only hash/name table.
  `vinc::messages` supplies generation and include paths, but Recorder includes no
  `all_messages.hpp`, typed visitor or concrete message class. The table is metadata,
  not a decoder or runtime registry. Other Modules need no SQLite linkage.
- Expected failures use ErrorDomain::Bag=12 and native SQLite extended codes under
  source 11; error tables have no SQLite runtime dependency.

- Bag 透過指定的 Bus client 映像型別接收所有權，不依賴中央控制服務。
- Recorder 維持 Manual pump 與既有 worker；不直接操作共享 RingBuffer。
- 名稱表只包含 hash／字串；新增訊息會更新名稱表，但不再產生逐型別 Recorder 模板。
  沒有動態解碼或 runtime registry；其他 Module 不需連結 SQLite。
- 錯誤維持 Common Result／Error 與 Bag 分類，SQLite 原生診斷仍保留。

<a id="topic-探索與資料路徑"></a>

## Topic discovery and data path / Topic 探索與資料路徑

Context list_topics(after) discovers topics with Publishers, schema hashes, and Publisher counts over control Socket. Pages contain at most 32 sorted entries, individually consistent without a cross-page atomic snapshot. Recorder interleaves discovery with pump turns without central payload forwarding or another discovery thread.

Context `list_topics(after)` 經控制 Socket 取得有發布者的 topic、schema hash、發布者數。
每頁上限 32 筆，依名稱排序；每頁一致，跨頁沒有全域原子快照。每輪 pump 前最多處理一頁與 8 次訂閱變更或嘗試。整輪掃描完成後預設等 500 ms 再查。
不增加中央 payload 轉送或額外探索執行緒。

Every discovered schema uses the same image subscription from NewOnly. Bus copies
under Reader protection, releases it, then Storage validates the v2 image structure
and matching root hash. Context transfers an immutable owned image and metadata.
The worker calls `FrameworkAccess::canonical_image()` outside the queue mutex;
only canonical bytes enter SQLite. No second payload copy is made for admission.

每種 hash 都透過同一條通用訂閱接線。複製後先釋放 Reader 保護，再驗通用結構與根 hash；
callback 把不可變副本移入 queue。worker 在 mutex 外整理 canonical 映像再寫入。
此驗證不保證具體欄位語意正確；後續 typed 解碼仍須核對 schema。

SubscriberOptions::max_message_bytes is checked before receive-buffer allocation. Oversized callback reads advance that source cursor and increment oversized_messages; get_last returns CapacityExceeded without advancing. Default 0 preserves no extra receive cap.

`SubscriberOptions::max_message_bytes` 在 Bus 配置接收 buffer 前檢查。Callback 遇到過大訊息會推進
該來源游標並增加 `SubscriberStats::oversized_messages`；get_last 則回 CapacityExceeded，不推進游標。
預設 0 保留既有無額外接收上限行為。

All eligible sources are recorded, including fresh Publisher IDs after restart. No-Publisher topics close subscriptions and may reopen next discovery. Short-lived topics, data before subscription, and unread data retired at Publisher exit may be missed; --all is not lossless/all-time coverage.

所有符合錄製條件的來源均會錄製，Publisher 重啟後保留新 Publisher ID。沒有活動 Publisher 的 topic
會關閉訂閱，下輪可重新訂閱。短於探索週期的 topic、訂閱建立前已發布的內容、發布者退出時已退役
的未讀資料可能沒有錄到；`--all` 不代表無損或全時段覆蓋。

Unknown names preserve topic/hash with `type_known=false` and still record valid
payloads. `info` reports whether this build knows the hash/name, independently of
recorded row counts. A known name is not proof of payload semantic compatibility
or the presence of a Player/decoder in Recorder.

未知名稱以 `type_known=false` 保留，合法正文照常錄製。`info` 的本機名稱認識程度、
錄製時認識程度與實際筆數分開；沒有名稱不等於無法錄製，有名稱也不等於已解碼驗證。

<a id="有界-queue壓力與狀態"></a>

## Bounded queues, pressure, and status / 有界 queue、壓力與狀態

Default queue 256 MiB/4096 records includes worker-taken batches until commit/message release. Full queues DropNewest without waiting for disk or retaining Reader leases. A short mutex protects queue/counters/state, not serialization/SQLite I/O.

預設 queue 限制 256 MiB／4,096 筆，writer 已取出的當批資料仍占預算，直到交易提交且本機訊息釋放。
滿載丟棄新到的訊息（DropNewest），不等待磁碟，也不保留共享 Reader lease。
短 mutex 只保護 queue／計數／狀態；序列化與 SQLite I/O 都在 mutex 外。

Pending Topic metadata has its own 4,096-entry budget in the same FIFO.
A full metadata queue defers new subscriptions without consuming payload credits.
待寫 Topic 資訊與訊息共用 FIFO，另計 4,096 筆待寫名額，滿載時延後新訂閱，
已訂閱的 Topic 仍可依訊息佇列預算錄製。

The budget counts pending payload vector capacity, not process RSS. In-progress receives, indices/wrappers/current Snapshot, default 8 MiB SQLite cache, and OS cache are extra. Message/snapshot bounds, metadata string lengths and inspection budgets apply separately.

此預算是待寫入映像的 payload vector capacity（含預留容量），不是整個 process RSS。
接收中訊息、儲存結構索引、訊息 wrapper、當前 Snapshot、SQLite cache（預設 8 MiB）及 OS cache 另計。
單筆接收與 Snapshot 有 message_bytes 上限，metadata 另有字串長度及查詢預算。

Counters are distinct:

計數分開：

- received: messages reaching enqueue.
- written: SQLite-committed messages.
- queue_dropped: byte/count admission refusal.
- oversized: Bus/Recorder size rejection.
- bus_lost: measured ring overwrite loss, not all unobservable pre-subscription/exit loss.
- unknown_type_topics: discovered topic/hash pairs absent from the name catalog; they are still recorded.

- received：進入 Recorder enqueue 的訊息。
- written：已提交 SQLite 的訊息。
- queue_dropped：byte／筆數預算滿而拒收。
- oversized：Bus 接收限制或 Recorder 單筆限制而略過。
- bus_lost：Bus 回報的 ring 覆蓋遺失；不宣稱涵蓋訂閱前或 Publisher 退出時所有無法量測的遺失。
- unknown_type_topics：名稱表未知的 topic/hash 組合；合法正文仍錄製，名稱認識狀態持久保存。

Batches default to 256 records, 16 MiB, or 100 ms; one larger message occupies its own batch. Slow disks do not promise 100 ms persistence. No empty transactions occur without data/metadata/counter changes.

批次預設最多 256 筆、16 MiB 或 100 ms；單筆超過 16 MiB 時獨占一批。
磁碟慢時不保證 100 ms 持久化；沒有新資料／metadata／計數時不進行空交易。

<a id="sqlite-格式及容量"></a>

## SQLite format and capacity / SQLite 格式及容量

A Bag is a dedicated directory with recording.sqlite and transaction files. Atomic directory creation prevents shared output paths. Partial failed directories remain for diagnosis and are not complete Bags.

一份 Bag 是獨立目錄，內含 `recording.sqlite` 及 SQLite 交易所需檔案。
原子建立目錄避免兩個 Recorder 共用同一路徑。建立失敗後的部分目錄保留供診斷，不能當完整 Bag。

Format v3 uses application_id0x56424147/user_version3; old/unknown versions return InvalidFormat without conversion/deletion:

格式 v3 使用 application_id `0x56424147`／user_version=3；舊版與未知版本回 InvalidFormat，不自動轉換或刪除：

v3 replaces v2's `supported` column with `type_known`; old v2 Bags are explicitly
rejected, not silently reinterpreted. Message image version remains 2.
v3 不沿用 v2「未知即不錄製」的欄位語意，舊 Bag 明確拒絕；訊息映像格式仍為 v2。

- recording: uint64 start UTC nanoseconds as 20-digit TEXT, completion flag, counters.
- topics: name, class name (empty if unknown), schema hash, `type_known` name-catalog knowledge.
- messages: topic/hash, Publisher name/ID, original topic count, source_utc_ns/source_monotonic_ns/receive_monotonic_ns, image_version2, canonical BLOB. Recorder retains received publication times, not resampled replacements.
- TopicSummary first/last timestamp is min/max recorded Unix nanoseconds, not necessarily insertion endpoints after clock adjustment. Shell displays UTC; future playback ordering requires monotonic time.
- Info.start_utc_ns is uint64; unrepresentable current time returns TimestampUnavailable with Common cause.
- Full uint64 metadata uses fixed 20-digit decimal TEXT to avoid signed SQLite truncation; payload is separate.

- recording：開始 UTC nanoseconds（uint64，20 位 TEXT）、完成旗標、統計。
- topics：topic、訊息類別名稱（未知則空）、schema hash、`type_known`（錄製時名稱表是否認識）。
- messages：topic/hash、Publisher 名稱與 ID、原始 topic count、發布 `source_utc_ns`、
  發布 `source_monotonic_ns`、接收 `receive_monotonic_ns`、image_version=2 及 canonical BLOB。
  Recorder 保存收到的兩個發布時間，不重新取樣覆蓋它們。
- `TopicSummary.first_timestamp/last_timestamp` 為已錄資料的最小／最大 Unix nanoseconds；
  系統校時時不一定對應第一／最後插入的訊息。Shell info 顯示 UTC 日期；播放排序仍需使用單調時間。
- `Info.start_utc_ns` 改為 uint64。建立時系統時間無法表示回 Bag TimestampUnavailable，保留 Common 原因。
- 完整 uint64 metadata 使用固定 20 位十進位 TEXT，避免 SQLite signed INTEGER 截斷；payload 與 metadata 分開。

DELETE rollback journal, synchronous=EXTRA, and batch transactions retain SQLite synchronization. database_bytes/--database-bytes limits only the main file, including messages/metadata/indexes/pages. Default 16 GiB/min 4 MiB. No journal reserve or quarter factor remains; max pages=floor(bytes/4096). Values exceeding 4294967294*4096 are rejected before directory creation, not silently reduced; applied page limits are checked. Legacy capacity_bytes/--capacity-bytes aliases are removed.

採 DELETE rollback journal、synchronous=EXTRA、批次交易；未關閉 SQLite 同步保障。
`Options::database_bytes`／`--database-bytes` 只限制主資料庫，包含訊息、metadata、索引及頁面成本。
預設 `config::bag_database_bytes` 為 16 GiB，最低 `config::bag_min_database_bytes` 為 4 MiB。
不再扣除 journal 預留或除以四；最大頁數為 `floor(database_bytes / 4096)`，非整頁設定向下取整。
目前 SQLite 上限是 4,294,967,294 頁；超過其與 4,096 bytes 的乘積便回 InvalidArgument，
不默默縮小，且在建立目錄前拒絕。建立時會核對 SQLite 實際套用的頁數上限。
舊的 `capacity_bytes`／`--capacity-bytes` 名稱已移除，不提供相容別名。

This is neither total-directory nor filesystem-block quota. Journals add space and total usage may exceed the setting; no disk preallocation. Limits apply through this connection and cannot constrain external edits.

這不是目錄總容量或檔案系統 block quota。SQLite journal 另外占空間，錄製期間總占用可能
超過指定值，也不預先向 OS 保留磁碟空間。Recorder 以本次連線執行限額，不能限制外部工具改寫檔案。

A batch that cannot fit, disk exhaustion, or permanent I/O failure stops that recording with diagnostics, without rotation/overwrite. Prior commits remain; the failed batch rolls back and pending queue data drops, without split/retry-to-fill. Stop may precede the byte limit; written counts commits only and completed remains false. SQLite FULL can mean page quota or disk full; return CapacityExceeded/native code without claiming which. Other I/O is DatabaseFailed. Recorder remains operable and may record to a new directory; central does not exit.

不能再容納本批交易、磁碟不足或永久 I/O 錯誤時，停止該次錄製並回報，不輪替、不覆蓋舊資料。
先前已提交交易保留；當批交易整批回滾，連同 queue 中未提交資料捨棄，不拆批重試填滿剩餘空間。
因此可能尚未填滿主資料庫上限就停止，只有已提交資料才計入 written；completed 保持 false。
SQLite FULL 可能代表頁數上限或實際磁碟不足，回報 CapacityExceeded 並保留 SQLite 原生碼，
不僅憑 FULL 就聲稱已確定是哪一種。其他 I/O 故障維持 DatabaseFailed。
Recorder Module 保持可操作，可用新目錄再開始錄製；不因這項錄製故障要求中央退出。

Database lock contention waits at most 2000 ms on its owning thread, configured centrally. Remaining contention reports DatabaseFailed; external tools should avoid long locks on active recordings.

短暫資料庫鎖競爭等待最多 2,000 ms，由 config 控制，只阻塞資料庫所屬執行緒。
超過仍回報 DatabaseFailed；請避免外部工具長時間鎖住正在錄製的檔案。

<a id="停止崩潰與查詢"></a>

## Stop, crashes, and queries / 停止、崩潰與查詢

finish closes subscriptions/admission then drains the worker; Module stays alive with status. Normal stop joins the worker; Recorder stop_timeout defaults 30 s, then Host policy terminates without extending global shutdown or other Module timeouts. Simultaneous Publisher shutdown does not guarantee their final samples.

finish 先關閉訂閱、停止入列，再由 worker 排空。Module 保持 alive，status 可查收尾進度。
正常 Module stop 會等待 worker，內建 Recorder 的 stop_timeout 預設 30 秒（config）；超時仍依
既有 ModuleHost 政策終止程序，不延伸全域關閉期限，也不改其他 Module 的 stop timeout。
不保證中央同時停止所有 Publisher 時能收齊它們的最後一筆資料。

Completed means the final successful transaction committed, **not zero loss, known schemas, or full Publisher coverage**. Disk/callback/discovery failure leaves incomplete, without stopping central/peers. Sudden exit may lose queues/uncommitted transactions; persisted counters reflect the last successful commit.

完成旗標表示最終成功交易已提交；**不表示沒有丟訊息、沒有未知型別或完整涵蓋所有 Publisher**。
磁碟故障、callback／探索故障保留 incomplete；中央及其他 Module 不因 Bag 故障而退出。
突然終止可能丟失 queue 與未提交交易，統計以最後成功提交的版本為準。

Shell `info` prints batches of up to 128 summary rows in one read transaction.
A later failure marks any output incomplete. C++ `inspect()` collects the results
and limits the estimated summary size to 64 MiB.
Shell `info` 在同一筆讀取交易中每批輸出最多 128 行摘要，途中失敗會標記輸出不完整。
C++ `inspect()` 一次回傳整份摘要，估算上限為 64 MiB。

Info reads topic/name/hash/count/times/original Publisher metadata without payload schema knowledge. Missing hashes show unknown type, same-name/different-hash schema mismatch. Queries are read-only with untrusted-schema features disabled and SQLite VM budgets; very large queries may fail.

info 不需認識訊息布局即可讀 topic、名稱/hash、筆數、時間與原 Publisher metadata；
本機沒有 hash 時顯示 unknown type，同名不同 hash 顯示 schema mismatch。它不解碼 payload。
查詢採唯讀、關閉不可信 schema 功能並限制 SQLite VM 執行預算；超大型查詢可回錯誤。

Hot rollback journals can require write access for recovery; read-only info may fail. Use a normal writable SQLite connection for rollback recovery; no automatic repair command exists. Move/backup an incomplete Bag as the whole directory, not the database alone.

崩潰留下 hot rollback journal 時，SQLite 復原需要寫入權限。唯讀 info 可能回報 read-only recovery 錯誤，
須先用 SQLite 正常讀寫連線完成 rollback recovery；第一版不提供自動修復命令。
移動／備份未正常完成的 Bag 時要保留整個目錄，不能只複製主資料庫。

<a id="驗證與待處理事項"></a>

## Recorded validation and outstanding work / 驗證與待處理事項

Current generic Recorder evidence: [stage 4 validation](IMAGE_RECORDING_VALIDATION.md#stage-4-validation).
通用路徑、乾淨 SDK／搬移及成本見上述連結與 [Mac 原生補驗](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。以下保留歷史 typed Recorder 結果。

Outstanding performance investigation: Windows' three 1 KiB paced runs measured
higher generic median Recorder CPU (0.641 vs 0.281 seconds per 1,000 records),
with overlapping ranges; WSL did not show the same direction. All payload/loss/
shutdown assertions passed. The cause is unconfirmed. Profile image receipt,
canonicalization and worker/commit costs under a real workload before claiming
uniform runtime savings or changing those paths. This is not a proven functional bug.

待確認的效能現象：Windows 1 KiB 小樣本 CPU 中位數較高、範圍重疊，WSL 未見相同方向；
正文、零 loss/drop 與退出均通過。原因未定位，建議真實負載下分段 profiling，
不先更動收訊／canonical／worker 路徑，也不宣稱已確認功能缺陷。

Recorded 2026-10-12, Windows x64/MSVC 19.51.36257.0/CMake 4.3.2: initial Recorder Debug/Release full suites **70/70**. The later capacity policy has separate evidence below.

2026-10-12：Windows x64、MSVC 19.51.36257.0、CMake 4.3.2。
Recorder 初版 Debug／Release 全專案 CTest 均為 **70/70 通過**；下方容量政策修正另行驗證。

Added/extended coverage:

本輪新增／擴充的驗證包括：

- SQLite round-trip payloads 1,2,4,8,16,32,64, 128 MiB with nested fields.
- Queue bytes/count, worker-held budget, DropNewest, async draining.
- Late topics, multiple/restarted Publishers, oversized skips, unknown/schema mismatch.
- SQLite FULL, external lock timeout, new recording after failure with central/Publisher responsive.
- Child crash/hot-journal recovery retains committed transactions only.
- Unicode/emoji paths, orderly stop drain, actual Shell/Tcl launch commands.

- 1、2、4、8、16、32、64、128 MiB payload 與巢狀欄位的 SQLite 寫入／解碼比對。
- queue byte／筆數上限、worker 已取出資料仍占預算、DropNewest 及非同步排空。
- 晚出現 topic、多發布者、發布者重啟、過大訊息略過、未知型別與 schema mismatch。
- SQLite FULL、外部持鎖超時、Recorder 故障後再次錄製，中央／發布者保持可操作。
- 子程序突然退出留下 hot journal，經 SQLite 復原後僅保留已提交交易。
- UTF-8 中文／emoji 路徑、Module 正常停止排空，以及真正 Shell／Tcl 啟動命令。

FULL is induced by page quota, not by filling a real disk. These tests are not recording-throughput benchmarks.

SQLite FULL 由 page quota 製造；未將測試磁碟實際寫滿。上述測試不構成錄製吞吐量 benchmark。

- The initial round did not validate Linux/macOS. Later WSL evidence is recorded under [Recorder wait validation](#recorder-wait-validation); later native macOS evidence is in the [Mac report](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md).
- Main-database-only capacity, no directory-total hard cap.
- No read-only hot-journal auto-repair or Bag repair command.
- Player/speed/timing replay, file rotation, dynamic schemas remain unimplemented.
- Tests do not cover actual power loss, hardware corruption, or every filesystem synchronization behavior; transactions are not a hardware durability guarantee.

- 初版未驗 Linux／macOS；後續 WSL 證據見下方通知等待驗收，後續原生 macOS 結果見 [Mac 報告](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。
- 已確認邊界：只限制主資料庫；交易暫存空間另計，不提供目錄總容量硬限制。
- 已知限制：唯讀查詢不自動修復 hot journal；未做 Bag 專用復原命令。
- 尚未實作：Player、播放速度／重播時序、錄製切檔、動態 schema 擴充。
- 驗證不可涵蓋真實磁碟斷電、硬體損壞或所有檔案系統同步行為；SQLite 交易測試不是硬體持久性的保證。

<a id="主資料庫容量政策修正"></a>

### Main-database capacity policy correction / 主資料庫容量政策修正

The quarter reserve was removed and failed batches are not split/retried. Recording is best effort without matching Publisher Hz, retains original timestamps, and invents no missing data. Related Windows Debug/Release builds and bag.storage/module/shell **3/3** each passed, not another full 70-test run; Linux/macOS were not tested. Cases cover exceeding the old quarter limit, non-page-aligned limits, unsupported values creating no directory, whole-batch rollback, pending drops, and continued Recorder/central/peer operation after exhaustion.

已確認取消四分之一預留、整批失敗不拆批重試。錄製盡力收錄，不保證與發布者相同 Hz，
保留原始時間戳，不補造遺失資料。此輪 Windows x64 Debug／Release 的 bag.storage／bag.module／bag.shell 均 **3/3 通過**。
相關程式與 Module 已重新建置；本次未重跑全專案 70 個測試，Linux／macOS 未驗證。
測試涵蓋超過舊四分之一容量、非整頁上限、超出支援範圍時不建目錄、整批回滾、
丟棄等待中的資料，以及容量不足後 Recorder／中央／其他 Module 仍可操作。

### macOS Recorder 後續驗收（2026-11-11）

目前 entry-19 的原生 Debug／Release 均完成 `bag.storage/module/loop/shell`，
含受控等待分支、512 筆逐筆內容／順序、故障與排空，見
[第二階段主報告](../module_system/MACOS_SOURCE_FUNCTIONAL_VALIDATION.md)。
第一階段另有[installed_recorder 搬移證據](../module_system/MACOS_CONTEXT_SHUTDOWN_VALIDATION.md)；
第二階段沒有建立新的 SDK-only producer，不將兩輪相加成新的完整交付矩陣。

<a id="recorder-wait-validation"></a>

### Recorder notification wait validation / Recorder 通知等待驗收

2026-11-09: the Recorder adapter now uses `waitForWork()`; the Bag worker, SQLite
format, queue budgets and public recording commands are unchanged. No further
Plugin/Bus protocol bump is needed beyond Context's entry 17.

2026-11-09：Recorder 已接等待介面，worker、SQLite 格式、佇列預算與錄製指令不變。
沿用 Context 的 Plugin entry 17，本輪沒有再改協定。

| Environment / 環境 | Validation / 驗證 |
| --- | --- |
| Windows x64, MSVC 19.51.36257, CMake 4.3.2, Ninja | Debug **5/5** (23.16 s), Release **5/5** (20.62 s): `bag.storage`, `bag.module`, `bag.loop`, `bag.shell`, `module.context_wait`. Final test-only lifetime/discovery additions rebuilt and `bag.module`/`bag.loop` passed **2/2** each (15.79/12.83 s). |
| WSL Ubuntu 24.04.5 x64, GCC/libstdc++ 13.3.0, CMake 3.28.3, Release | The same five tests passed **5/5** (17.85 s); final `bag.module`/`bag.loop` passed **2/2** (11.52 s). |
| Fresh Release installed SDK, Windows and WSL | `installed_recorder.cmake` passed on both: moved SDK, external custom message/Module build, moved App with original consumer/SDK paths hidden, unrelated working directory, 64-record capture with separate loss counters, finish and complete process shutdown. Windows final run: 102.82 s. |

`bag.loop` compiles the real Recorder and uses actual Host attachment with a
controlled Runtime. It checks busy batches never wait, empty batches do, stop
skips waiting, only active recording supplies the discovery deadline, and busy
traffic cannot skip failure or due-discovery checks. It does not use a short
wall-clock threshold as a substitute for branch verification. Host services
outlive the test Module, including assertion cleanup.

`bag.module` now waits for an observable Subscriber before sending a **512-record
burst**, with 1,024 slots and 8,192 bytes per slot. The 64-byte payload and nested
message are recorded through the real Plugin/Bus/worker path. Every serialized
record is decoded, checking sequence and payload bytes. Received/written are 512;
`bus_lost`, `queue_dropped` and oversized are separately required to be zero for
this bounded fixture. Existing cases cover late/restarted Publishers, oversized
data, disk contention/quota, recovery, and normal queue drain.

受控測試驗證忙碌不睡、空閒等待、停止跳出、探索期限與故障不餓死，不靠毫秒門檻猜測。
跨程序案例先確認訂閱，再連發 512 筆，逐筆解碼核對順序及內容，分開核對 Bus 覆寫與
佇列丟棄。既有晚出現／重啟 Publisher、過大訊息、磁碟故障、容量與排空案例維持通過。
Windows／WSL 乾淨 Release SDK 也通過外部自訂訊息 App 建置與搬移錄製：隱藏原消費端
build／SDK 路徑、由無關目錄啟動，核對 64 筆錄製計數、finish 及全程序正常退出。

First attempts remain recorded: Windows loop assertions passed but its temporary
directory cleanup comparison rejected a trailing separator; canonical comparison
fixed the test. The WSL source mirror initially contained an older RPC example;
syncing the current example fixed that build. Neither required a production
Recorder/OSAL workaround. Installed SDK's first WSL script treated a nonzero Module
command as a normal Tcl return; Shell actually raises an error. Its bounded poll
now uses `catch`, matching the existing command contract.

首次 Windows 測試清理路徑比較、WSL 副本舊 RPC 範例及 SDK Tcl 等待腳本的失敗紀錄
保留；已修正各自測試／驗收環境，未為通過測試改動正式 OSAL 或 Shell 契約。

Evidence is local generated output, not committed: Windows `build/recorder-*.log`
and `build/recorder-sdk-release/`; WSL validation workspace `recorder-*.log` and
`recorder-sdk-release/`. This is targeted functional acceptance, not full-project
CTest, a throughput/CPU benchmark, or Combat Bar workload validation. Native macOS,
minimum MSVC 19.44 and Debug installed SDK were not tested in this round; macOS
acceptance is tracked in the root TODO.

本輪是功能驗收，不宣稱全專案、CPU／吞吐基準或 Combat Bar 真實負載通過。
原生 macOS、最低 MSVC 19.44 與 Debug installed SDK 未重驗，Mac 已列根目錄 TODO。

### macOS 新 SDK-only Recorder 補驗（2026-11-11）

[第三階段](../sdk/MACOS_SDK_DEPLOYMENT_VALIDATION.md)已由新 Debug／Release SDK-only producers
重跑 installed Recorder，含搬移後 64 筆錄製與關閉；另驗兩個 C++ App 的 Recorder／退出隔離。
512 筆內容／順序及受控等待分支仍由第二階段來源測試負責，不混成相同工作負載。

2026-11-19 macOS 原生 Debug／Release 的 Bag v3、乾淨 SDK／搬移雙 App 及 Release 成本結果
見[Recorder 與控制面補驗](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。
