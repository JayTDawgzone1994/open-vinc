# VINC to VINC / 跨 App 的 Topic 訂閱
本機 Bus v12、RingBuffer v6 和 Plugin entry 32 需一起重建。線上協定 v1 獨立編版，只可交換一般本機 Topic。
使用 `@robot1/camera/image` 訂閱另一個 App 的資料。本機發布方式不變。
**預設關閉，只適用於受信任的 IPv4 網路。** 啟用後對端可以查詢及訂閱一般本機 Topic。
見[操作範例](#quick-start)、[元件與協定](network/README.md)及[實測範圍](network/VALIDATION.md)。

Subscribe to `@robot1/camera/image` through the existing Context. Local publication
has priority. This built-in service is disabled by default. Use it only on trusted
IPv4 networks. There is no encryption, device authentication or per-Topic authorization.
Only ordinary local Topics can be listed or subscribed remotely.

## 使用方式與範圍

假設 `desk`、`robot1`、`robot2` 都發布 `camera/image`。在 `desk` 上，Module 仍使用
`context.subscribe<T>()`，透過訂閱位址明確選擇來源。C++ 與 Python 使用同一套位址規則。

| 訂閱位址 | 收到的資料 |
| --- | --- |
| `camera/image` | 本機 Topic，可有多個 Publisher |
| `robot1/camera/image` | 本機恰好叫這個名字的 Topic |
| `@robot1/camera/image` | `robot1` 上的 `camera/image` |
| `@robot2/camera/image` | `robot2` 上的 `camera/image` |

[專線](message_bus/DEDICATED_TOPICS.md)只限同一個 App 的兩端使用。網路不列出、匯出或匯入專線。
`@robot1/!detector/image` 和 `!detector/@robot1/image` 都會被拒絕。

- **內建、預設關閉。** 每個 App 都建置並部署這項框架能力。使用者無須選配 Kconfig 功能、
  安裝 Plugin、建立第二份 Context 或管理 Socket。關閉時不啟動網路服務程序，不探索、不監聽、不傳輸。
- **本機優先。** Publisher 照常在本機發布。遠端斷線或跟不上時，允許丟棄該路徑的訊息，
  保留訂閱，讓使用者看到丟棄筆數與丟棄率。本機發布成功僅代表本機已提交。
- **探索與傳輸分開。** 區網可自動找到對方，也能手動指定端點。需要交換資料的兩端直接連線，
  無須中央目錄、全網互連或第三台轉發。遇到同名 VINC 不任選一台。
- **先訂閱，稍後接通。** 對方未啟動或 Topic 尚未出現時可先登記。斷線後自動重連並重新核對
  對端與 schema，不承諾補送離線資料。訂閱本機名稱永遠不會自動搜尋遠端。
- **首版只交換 Topic。** 啟用後允許其他 VINC 訂閱一般本機 Topic 發布的資料。收到的遠端資料不得再次由框架匯出。
  此通道不開放 Shell、Module 管理、Param 或 RPC。使用者自行在 callback 重新發布，仍是一次新的本機發布。

**不相容變更。** v0.3.0 可用 `@` 作為本機 Topic 的第一個字元。升級前須替這類 Topic 改名，
並同步修改發布、訂閱、腳本與設定。新版本一律保留開頭的 `@`，即使服務關閉也不回退成本機名稱。
既有 Bag 中保存的 Topic 字串仍是錄製當時的資料，讀取檔案本身不會建立網路訂閱。
本機 Bus v12、RingBuffer v6 和 Plugin entry 32 需一起重建。線上協定 v1 獨立編版。

<a id="quick-start"></a>

## 同一台電腦的兩個 App

使用不同 `INSTANCE_NAME` 的兩個 App，在各自的 Shell 執行以下指令。
範例只開放本機 loopback。兩邊都要儲存並**重啟 App**，僅重啟網路服務不套用新設定。

來源 App 已在本機發布 `camera/image` 時，只需啟用服務。

```text
param set vinc.network_name robot1
param set vinc.network_interface 127.0.0.1
param set vinc.network_enabled true
param save
```

接收 App 要用另一個 TCP 埠。同一台電腦另有 Socket Shell 或 Web UI 監聽時，
也要為各自的服務安排不同的埠，見[服務網路設定](shell/NETWORK_PARAMS.md)。

```text
param set vinc.network_name desk
param set vinc.network_interface 127.0.0.1
param set vinc.network_port 31413
param set vinc.network_enabled true
param save
```

重啟後，在 `desk` 的 Module 使用原本的訂閱 API，把 Topic 換成 `@robot1/camera/image`。
兩端的型別必須符合。若尚未建立任何訂閱，可先用 `network topics robot1` 查看可用的來源。

| Shell 指令 | 用途 |
| --- | --- |
| `network status` | 確認本次啟動名稱、VID、TCP 埠、探索狀態及最近故障 |
| `network peers` | 查詢發現的端點、已連線的 VID、收送資料流數與同名衝突 |
| `network connect robot1 127.0.0.1 31412` | 群播不可用時指定對端。只保留到本次網路服務結束 |
| `network topics robot1` | 非同步查詢來源目錄。顯示 pending 時重複指令取結果 |
| `network stats @robot1/camera/image` | 查看等待原因、最近十秒與累計收送結果 |

若能探索到對端卻連不上，先看 `network status` 的[連線方向、實際端點與失敗階段](network/README.md#tcp-diagnostics)。
一條已建立的 TCP 連線可以雙向傳輸。要驗證哪一端可接受連入，請分別由單一端發起連線。

要跨主機使用，將 loopback 改成各主機的本地 IPv4 介面位址。未指定介面時，
TCP 監聽全部 IPv4 介面，探索使用 OS 預設介面。持久化手動端點可用
`param set vinc.network_peers robot1=192.168.1.20:31412`，多筆以逗號隔開，合計最多 256 bytes。
可保留少數固定端點，其餘透過探索或 `network connect` 加入。

## 服務與信任邊界

**首版只適用於受信任區網。** 啟用後，可連入服務的對端可查詢及訂閱一般本機 Topic。
不提供逐 Topic 授權、加密或裝置認證。手動指定端點只協助尋址，不構成存取白名單。
探索、連線或自報名稱都不授予管理權限。此服務不對外暴露本機 Control Channel 或共享記憶體。

| 負責者 | 責任 |
| --- | --- |
| 中央 | 讀取啟動設定，持有本次 App 身分與有效訂閱需求，保護服務角色並監督其生命週期 |
| [System Module](module_system/README.md#system-modules) | 使用同一 App 的 Host 獨立程序，負責探索、傳輸、資料驗證、流量控制與統計 |
| [Bus](message_bus/DESIGN.md) 與 Context | 管理本機端點、資源預留、映像交付與 callback。正文不經中央轉送 |
| [OSAL](osal/SOCKET.md) | 提供通用 Socket 與等待能力，無須理解 VINC 名稱、Topic 或連線政策 |

中央在 [Param](param/README.md) 載入後、啟動腳本前，驗證啟用狀態、網路名稱、介面、服務埠與手動端點。
啟動設定由中央以 `Limited` 管理，標記 `RestartHint::App`。保存後於下次 App 啟動套用，
服務程序重啟仍取本次 App 的設定。設定無效時回報原因，不擴大監聽範圍或自行改埠。

每個已啟用的 App 只啟動一個網路服務程序。就緒表示本機服務已可工作，無須等任何對端上線。
啟動失敗不阻止本機服務與腳本繼續。沿用 System Module 的角色保護、重啟間隔與次數限制，
確認舊程序退出、回收端點後才能重新啟動。App 關閉時取消重啟。普通 Module 不可取得匯入權限或控制此程序。

## 名稱、探索與連線

| 識別 | 範圍與用途 |
| --- | --- |
| [`INSTANCE_NAME`](module_system/INSTANCE.md) | 既有本機排他、狀態目錄與復原範圍，維持不變 |
| 網路名稱 | 使用者寫在 `@` 後的穩定名稱，預設取 `INSTANCE_NAME`，可為同一 App 的不同部署分別設定 |
| [`VID`](../../NAMING.md) | 每次啟用服務的 App 啟動時由中央產生，網路程序重啟時沿用，中央重啟時更新 |
| 連線與資料流識別 | 每次握手和訂閱建立各自的新世代，避免舊回覆、舊資料或遲到的取消操作影響新訂閱 |

`@名稱/Topic` 只按第一個 `/` 拆分。名稱沿用 `INSTANCE_NAME` 字元與長度規則。Topic 保留原字串與
[256 bytes 上限](message_bus/README.md)，前綴另計。兩欄分開保存，不能截斷、拼回舊控制欄位或靜默改名。
`advertise()` 僅接受本機名稱。空名稱、空 Topic、巢狀遠端位址與指向自己的訂閱都明確拒絕。

1. UDP 群播只公告協定版本、名稱、VID、服務埠及有效期。以封包來源 IP 和公告內的 TCP 服務埠組成候選端點。
   UDP 來源埠可以與探索目的埠相同或不同，也可能改變。不得用它識別對端或決定 TCP 連線埠。
   手動端點走相同握手。公告不附 Topic 清單、正文或本機資源名稱。
2. 有需求才建立點對點 TCP 連線。雙向同時發起也只保留一個邏輯工作階段，以雙方一致的規則去重。
   多個 Topic 共用連線。握手核對版本、名稱、VID 與能力。拒絕連回自己、與本機同名及不相容的協定。
3. 同名同 VID 的多個位址可屬於同一對端。同名不同 VID 同時有效時，保留已確認的連線、
   拒絕替換並顯示衝突。尚未連線時暫停選擇，待衝突消除才重試。只保證處理本機能觀察到的衝突。
4. 公告過期只移除探索線索。已連線對端的健康由連線本身確認。舊連線失效且名稱唯一後，
   允許同名新 VID 重新握手。VID 與名稱都不能證明對方是獲授權的裝置。

TCP 服務埠預設 `31412`，同機不同 App 可各自設定。UDP 探索共用 `239.255.122.180:31412`，
每 2 秒公告，8 秒到期。改 TCP 埠不改 UDP 端點。群播失敗時保留手動連線並回報原因。
服務埠綁定失敗時停止公告該端點，明確回報失敗，不中止本機 App。

## 一筆訂閱的生命週期

| 事件 | 對 Module 的行為 | 框架的責任 |
| --- | --- | --- |
| 本機功能關閉、位址非法或本機資源不足 | 建立失敗，回傳具體錯誤 | 不留下半套登記，也不改訂本機同名 Topic |
| 本機接受訂閱 | 取得 handle，尚未保證資料可讀 | 保存需求，背景探索及連線。可查等候原因 |
| 對端上線但尚無 Publisher | 保持等待，不派送 | 來源端只保存遠端意圖，不替來源 Bus 建立空 Topic 或占用 schema |
| Publisher 出現 | 相容才開始交付 | 在來源端一併確認 Publisher 仍存在、核對 schema 並建立讀取需求。退場競爭回到等待 |
| 型別不符或遠端資源不足 | 可查明確原因，不派送錯誤內容 | 型別變更後重新協商，資源不足時有退避地重試，不影響其他資料流 |
| 斷線或來源消失 | 不再選取失效來源的舊資料 | 撤銷來源及舊世代待送資料，保留本機訂閱。已交付的自有副本仍有效 |
| 最後一個本機訂閱關閉 | [`close()`](message_bus/DESIGN.md#endpoint-release) 沿用本機回收規則，不等遠端確認 | 停止接收舊世代，非同步取消遠端需求。若取消確認逾時，重新同步有效需求。連線失效則釋放該連線的需求 |

同一對端、Topic 和 schema 的本機訂閱共用網路傳輸，保留各自的游標與 callback。
首度接通及重連只取接通後的新資料。`OldestRetained` 與 `NewOnly` 作用於本機已匯入的資料。
沒有可讀資料時 `get_last()` 立即回 `NoPublishedData`，不推進游標。pump 不等網路，也不新增使用者 callback 執行緒。

對端只查目錄不算訂閱。第一筆有效需求才觸發 [Lazy](message_bus/LAZY_PUBLISHER.md) 配置。
`network topics NAME` 查詢對方的本機 Publisher。收到 pending 後重複同一指令取結果。
有 `next=N` 時用 `network topics NAME N` 續查。游標只在這條連線的本次查詢有效，重新連線後請從頭查。
專線、匯入自第三方的 Topic 和本機 Bus 的續頁鍵都不會送給對方。若一整頁都經過濾，空頁仍可能提供 `next`。
多個對端可共用來源讀取，最後一筆需求消失時釋放。`subscriber_count()` 和 `subscribers_info()`
仍按本機訂閱端點計算，共用一個匯出端點就只計一次。遠端 VINC 數量另外顯示，不替遠端 Module 偽造本機 MID。
最後一個本機 Publisher 退出時，匯出需求不可繼續占住舊 schema，否則日後同名、不同型別的本機 Publisher 會被遠端阻擋。

網路服務重啟後，中央只重建仍有效的本機訂閱需求。重連、退訂與重新訂閱交錯時，
在途回覆與正文必須核對世代。來源端的舊連線消失後，不能保留讀者席位等待重連。
已接受的需求在重試期間仍可關閉。可查詢目前等待、傳輸、衝突或失敗的原因。
`NoPublishedData` 只回答此刻有無資料，背景連線失敗不結束使用者的 pump。

建立、查詢和關閉遇到可回報的失敗時，沿用 `Result` 與錯誤原因鏈。外部資料錯誤不得觸發
`contract_violation()`。診斷保留對端、Topic、失敗操作與本機原生錯誤，避免記錄訊息正文。

## 訊息與傳輸邊界

1. 來源 [Bus](message_bus/DESIGN.md) 依既有讀者保護取得獨立映像。複製完成即解除保護，
   再交給網路服務排隊與傳送。沿用 [Recorder 也使用的通用映像](bag/IMAGE_RECORDING.md) 路徑，免逐一實例化訊息模板。
2. 正文用 [Message Storage](components/message_storage/README.md) 的序列化格式。
   已有合法、可傳送的映像時無須先還原成 C++ 物件再序列化。網路封包另有版本、種類、長度、
   資料流、來源 Publisher、傳輸序號與時間。名稱和 schema 在建立資料流時協商。
   序號在每條資料流內按 Publisher 分開編排，重建資料流時重設。它只能描述進入傳輸服務後的順序。
   明訂欄位寬度與位元組序，不傳指標、原生結構、RingBuffer 描述或本機控制協定。
3. 接收端處理 TCP 拆包與黏包。依版本和協商上限檢查長度、溢位及資源餘額後才配置。
   只接受目前連線且已協商的資料流。失去封包邊界時關閉該連線，不能用資料封包自動建立 Topic。
4. 匯入前驗證映像版本、完整長度、結構、單一 record 根與 schema hash。
   交給 `subscribe<T>()` 或 `get_last()` 前仍須按 `T` 驗證具體欄位。欄位不符時隔離該來源並回報，
   不派送、不反覆讀取同一壞樣本，其他 Topic 繼續派送。
5. 不認識的型別可列名稱與 hash，顯示 `unknown type`。只有通過通用驗證的映像可交給
   明確要求映像的框架功能。首版不動態載入訊息定義，瀏覽或本機全錄不自動訂閱整個網路。

每個遠端 Publisher 各自維持順序，無跨主機全域排序。保留來源 VINC、原始 Publisher 名稱及發布 UTC。
接收端以本機匯入時的單調時鐘參與本機排序，不能直接比較兩台主機的單調時間。
`topic_name()` 顯示完整訂閱位址，`publisher_name()` 顯示來源 Module。
`publisher_instance()` 由接收端在本次中央生命週期內配置。遠端 Publisher ID 只在其來源世代內有意義，不能當作 MID。

## 壓力與故障

- **保護本機。** 限制探索紀錄、待處理請求、各對端與整體的訊息筆數、在途 bytes 和單次工作量。
  匯入與 Lazy 啟用遵守既有[共享預算](message_bus/SHARED_BUDGET.md)，配置失敗須回滾。已接受的網路需求
  會占用資源，無法保證未來所有本機配置都成功。本機 Writer 仍可能等待受保護的複製，禁止持有讀取保護等網路。
- **隔離慢端。** 某個對端跟不上，優先丟該流最舊且尚未送出的完整訊息。無可淘汰項目時丟新訊息。
  已送出部分內容的 TCP 封包必須完成或關閉連線。大訊息與匯入端受阻時，其他對端、控制工作與停止仍須有進度。
  大訊息分段傳送，段與段之間可處理控制工作。若連線已無法推進，依停滯期限清理。
- **限制等待。** 握手、控制請求、傳輸停滯及關閉都要有期限或取消路徑。重連採有上限的退避。
  關閉時先停止接收新需求、取消重試，再回收本機端點與資源。遠端無回應不得卡住 App 退出。

<a id="statistics"></a>

## 最近與累計丟棄率

使用者可按對端與 Topic 查詢收、送兩個方向。每個方向同時顯示最近 10 秒與本次統計期間的
累計完成筆數、丟棄筆數及比例。同一條網路傳輸供多個本機 callback 使用，仍只算一筆。
`network stats` 顯示摘要。大量串流時會在約 64 KiB 處截斷並提示用 `network stats @NAME/topic` 精查。
同名衝突時會標記 `name conflict`，已連線者仍顯示其 VID。斷線摘要另列 `disconnected`。

| 同一條傳送路徑的範例 | 完成 | 丟棄 | 丟棄率 |
| --- | ---: | ---: | ---: |
| 最近 10 秒 | 580 | 20 | 3.33% |
| 累計 | 359,820 | 180 | 0.05% |

**丟棄率 = 壓力丟棄筆數 ÷（完成筆數 + 壓力丟棄筆數）。** 先加總筆數再計算比例。
送端完成指整筆交給傳輸層，收端完成指成功提交本機 Bus。兩者分開呈現，不能相加、
相減推算端到端遺失率，也不要求每筆 ACK。無樣本顯示 `—`，有完成且未丟棄才是 `0%`。

- **何時計數。** 以結果確定時刻歸入時間窗。每個方向每筆只結算一次，分段傳送仍算一筆。
  因佇列過載或無空間而拒收、淘汰的完整訊息算丟棄。排隊中、正常退訂、格式錯誤、
  斷線後結果不明和離線期間未觀察到的資料都不進分母。來源 Bus 覆蓋及本機 Subscriber 落後另外記錄。
  `bus_lost` 是匯出讀者遭覆蓋的筆數，`bus_oversized` 是超過匯出上限而跳過的筆數。
  接收端也可在 `peer send` 看到這兩個來源計數。另查本機 `Subscriber::stats()` 才知道接收端是否來得及讀。
  不從多個 Publisher 共用、可能缺號的 `get_topic_count()` 推算遺失。
- **最近 10 秒。** 依各端的單調時鐘切成一秒區間。以最近完成的秒界 `T` 為準，統計 `[T−10s, T)`，
  累計也取到同一秒界。啟動不足十秒只算已有區間，閒置滿十秒舊資料自然移出視窗。
  使用固定數量的計數器，不保存每筆事件，不為每條路徑新增計時執行緒。
- **累計。** 以對端 VID、Topic、方向和同一次訂閱需求識別統計，標明起點。短暫斷線重連、資料流換代或增減共用者
  不清零。斷線時只保留本機計數摘要，最長 60 秒，服務合計最多 16,384 筆，滿載先淘汰最舊摘要。
  不保留舊端點或待送正文。最後取消、對端 VID 改變、
  計數程序重啟或斷線摘要到期後，下一輪須標示新的統計起點，不能把兩段當成連續紀錄。
- **顯示與交換。** 低頻交換帶有統計世代與順序的摘要，接收端取最新快照，不能重複累加。
  對端摘要尚未抵達、已斷線或超過 5 秒未更新顯示 `unknown`，本機已知的統計仍可查。
  每秒只標記一次更新需求，閒置串流降低更新頻率。每條連線保存一個進度游標，能送出時才把最新值
  合併進單幀。控制命令優先，有正文積壓時每送 32 個資料片段才讓一幀摘要通過。

## 驗證範圍

[驗收紀錄](network/VALIDATION.md)區分同機多 App、Windows 與 WSL 虛擬網路及未驗的實體區網。
參數與統計不保證端到端交付時限。判斷漏收時，也要檢查本機 Subscriber 的覆蓋計數。
[群播端點驗收](network/VALIDATION.md#multicast-endpoint)分開記錄探索、TCP 連入與正文交換。
macOS 同機結果分為[舊版收發路徑](network/VALIDATION.md#macos-discovery)與
[OSAL 端點原生複驗](network/VALIDATION.md#macos-multicast-endpoint)。
[Windows TCP 入站複查](network/VALIDATION.md#tcp-inbound)涵蓋 WSL 私有 NAT。
[三平台 TCP 診斷複驗](network/VALIDATION.md#tcp-refusal)列出各平台拒連碼與逾時提示的驗收結果。
尚待驗收的實體區網與平台項目見 [TODO](../../TODO.md#vinc-to-vinc)。
