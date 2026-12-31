# VINC Control API 1.1 規格契約

**預設關閉，限受信任的本機環境。** 啟用後，能連入的程序可操作 Module、修改參數及要求 App 關機。
使用方式見 [Python 管理套件與 CLI](../../../tools/vinc-pytools/README.md)，職責與重建要求見[交付契約](DELIVERY.md)，
另見 [vinc-pytools 驗收](PYTOOLS_VALIDATION.md)、[1.0 原始紀錄](VALIDATION.md)與 [1.1 macOS 實測](../sdk/MACOS_ENTRY34_VALIDATION.md#control)。

管理工具可以連入已執行的 App，列出 Module、執行命令、調整 Param、診斷 Topic。
Module 作者保有命令語法和執行權。**命令描述與結構化回覆各自選配**，都不提供也能收命令。
`ready` 只表示框架就緒。作者可另行回報[業務健康](#health)，包括正常等待資料的狀況。

| 想做的事 | 先看這裡 |
| --- | --- |
| 讓管理工具連入現有 App | [探索與連線](#connect)、[方法清單](#methods) |
| 確認操作成功或處理斷線 | [追蹤操作](#operations)、[錯誤](#errors) |
| 讓 Module 回傳資料，讓 Agent 看懂重要參數 | [命令入口](#reply)、[選配描述](#descriptions) |
| 排查沒有資料、修改設定 | [Topic 診斷](#topics)、[Param](#parameters) |

<a id="connect"></a>

## 連入一個 App

1. 框架預設隨 App 交付第四個 System Module `vincControl`，固定名稱 `control`，預設不啟動。
   `MyApp --control` 只開本次，不改 Param。要持續啟用可用 Shell 執行
   `param set vinc.control_enabled true`、`param save` 並重啟。
   中央登記此 bool，預設 false、Limited、RestartHint::App。執行中修改不切換現有連線。
2. 從[目前使用者的狀態目錄](../module_system/INSTANCE_JOURNAL.md)讀取
   `control/app-<INSTANCE_NAME>.json`，取得本機端點。只列出已公告的 App，不能以檔案存在判斷存活。
3. 透過獨立的 [OSAL Local Socket](../osal/SOCKET.md) 串流連線，第一個請求送 `control.discover`。
   比對公告的 `name`、`appInstanceId` 與回覆，檢查 API 主版本和可用方法。失配就關閉並重新探索，
   不把舊操作轉交給新 App。App 每次中央啟動換新 ID，Control 單獨重啟則維持 App ID。
4. 先用 `module.list` 取得目前 MID。Module 每次啟動或重啟換新 MID，PID、名稱都不可替代。
   斷線不關閉 App，也不取消已受理工作。

公告範例中的路徑與 ID 僅供示意。`endpoint` 是實際的絕對路徑，不能靠 App 名猜測。

```json
{"name":"mmdd","appInstanceId":"a7c5ef12","pid":"18264","apiVersion":"1.1","transport":"local","endpoint":"/home/jay/.open-vinc-state/s/abc/control.sock"}
```

本版不做登入、角色、加密、遠端控制。實例核對只能防止誤操作。Control 不共用 Socket Shell、
不開 TCP 埠，不公開中央與 Host 的[內部 Control Channel](../control_channel/README.md)。

## 請求與回覆

採用 [JSON-RPC 2.0](https://www.jsonrpc.org/specification) 的單筆請求子集。UTF-8，每行一個物件，以 LF 結束。
字串換行必須跳脫。一次讀取可能只收到半行或多行。下列每組依序為請求與回覆。

```json
{"jsonrpc":"2.0","id":1,"method":"control.discover"}
{"jsonrpc":"2.0","id":1,"result":{"apiVersion":"1.1","name":"mmdd","appInstanceId":"a7c5ef12","methods":["control.discover","app.info","app.shutdown","module.types","module.list","module.health","module.describe","module.start","module.stop","module.command","topic.list","topic.describe","topic.stats","param.list","param.get","param.set","param.save","param.status","operation.get"],"features":{"authentication":false,"events":false,"batch":false,"topicPrefix":true}}}
```

- `id` 為字串或可精確表示的安全整數，同連線未完成的請求不得重用。允許多客戶端、多筆在途及不同順序回覆。
  `params` 是具名物件，省略視為 `{}`。不接受 Batch。無 `id` 的通知不執行、不回覆。
- 成功有 `result`，失敗有 `error`，兩者互斥。拒絕重複鍵、錯型、未知參數、無效編碼與超限輸入，不能執行半筆命令。
  語法錯誤無法取得 ID 時回 `id: null`。未完成或過大的行可直接關閉，不能無限緩衝。
- 框架的 64 位數值、累計統計與時間以十進位字串傳送。32 位的 `publisherCount`、`restarts`、格數及回傳碼用 JSON 整數。
  識別用途的 `appInstanceId`、`operationId`、游標均為不透明字串。
  `null` 表無資料或不可觀察，與實測零值區分。API 版本獨立於框架和內部通訊版本。
- 清單從省略 `cursor` 開始，後續原樣帶回 `next` 及相同篩選。**只有 `next: null` 才結束**，空頁仍可能有下一頁。
  游標綁定 App、方法及條件，涉及 Module 時綁定 MID。過期或條件不符明確拒絕。跨頁不承諾同一時間點的快照。

### 容量和期限

| 邊界 | 限制與處理 |
| --- | --- |
| 外部連線 | 16 個客戶端，每個最多 8 筆在途，全服務同時處理 32 筆。超量可拒絕或關閉連線。 |
| 每行 JSON | 請求 64 KiB、回覆 128 KiB。結構深度 16、節點 4,096。半行或回寫停滯有 5 秒傳輸預算。 |
| 中央與 Control Host | 每筆內部編碼須放入 16 KiB，包含外框內的欄位與識別碼。管理往返預算 5 秒，與操作完成期限分開。 |
| 命令 | argv 加上框架前綴最多 256 項。結構化回覆資料最多 8 KiB、8 層、512 個節點，描述目錄最多 12 KiB。 |
| 操作 | 操作 ID 至多 128 bytes，中央最多同時 32 筆工作，含完成結果共 256 筆。完成後保留 5 分鐘。滿載先拒絕新工作。 |
| 進度查詢 | 操作 ID 與連線無關。啟動沿用 Module 啟動政策，停止工作最多等待 10 秒，由中央持續監督尚未退出的程序。 |
| 游標 | 最多 512 筆，存續 2 分鐘。每頁 Module 至多 4 筆、Param 12 筆、命令描述 16 筆，仍受編碼大小限制。 |

外部 JSON 與內部二進位編碼的大小不同。請將大量資料放在 Message Bus。
若操作已送出且回覆無法確認，保留兩個識別碼，再查原操作。

<a id="methods"></a>

## 方法清單

共 13 個查詢、6 個操作。表中 `?` 表示可省略。所有操作另外必填 `appInstanceId`、`operationId`。
不提供任意 Shell 字串、Tcl、腳本路徑、載入任意 Plugin 或強制終止程序的通用入口。

| 方法 | 類型 | 方法參數 | 查詢結果或操作完成條件 |
| --- | --- | --- | --- |
| `control.discover` | 查詢 | 無 | API 版本、App 身分、方法與能力 |
| `app.info` | 查詢 | 無 | `name, appInstanceId, frameworkVersion, pid, uptimeMs, state, startupScript` 與 Module 數量摘要 |
| `app.shutdown` | 操作 | 無 | 受理後進入正常關閉，只承諾嘗試送回受理結果 |
| `module.types` | 查詢 | `includeSystem?, cursor?` | `types[]` 含 `name, language, kind, startable`，附 `next`，不傳內部檔案路徑 |
| `module.list` | 查詢 | `mid?, name?, type?, state?, includeSystem?, cursor?` | `modules[]` 含身分、狀態、健康摘要、故障與重啟資訊，附 `next` |
| `module.health` | 查詢 | `mid` | 該代的生命週期與[健康詳情](#health)，1.1 新增 |
| `module.describe` | 查詢 | `mid, cursor?` | 該 MID 公開的命令描述與完整性標記，附 `next` |
| `module.start` | 操作 | `type, args?` | 排入啟動後取得 MID，該代完成 Ready 才成功 |
| `module.stop` | 操作 | `mid` | 該代停止並確認退出，保留退出及清理診斷 |
| `module.command` | 操作 | `mid, args` | 該代唯一命令 Hook 的回覆 |
| `topic.list` | 查詢 | `search?` 或 `prefix?`，可加 `schema?, cursor?` | `topics[]` 含 `name, kind, schema, publisherCount`，附 `next` |
| `topic.describe` | 查詢 | `topic, cursor?` | 精確名稱、種類、schema、發布與訂閱端點、配置及 `next` |
| `topic.stats` | 查詢 | `topic` | 取樣時間、各 Publisher 統計與讀者合計 |
| `param.list` | 查詢 | `search?, cursor?` | `params[]` 與 `next`，涵蓋目前 live 項目 |
| `param.get` | 查詢 | `name` | 一個完整名稱的具型別參數 |
| `param.set` | 操作 | `name, type, value` | 中央提交後回傳該次版本及重啟提示 |
| `param.save` | 操作 | 無 | 保存中央處理該操作時的整份已提交快照 |
| `param.status` | 查詢 | 無 | `persistenceEnabled, lastError, notice`，不解析 Shell 文字 |
| `operation.get` | 查詢 | `appInstanceId, operationId` | 目前進度、已知目標、完成結果或錯誤 |

<a id="operations"></a>

## 操作與生命週期

`id` 只配對一次往返。客戶端在送出操作前產生唯一的 `operationId`（建議 UUID），斷線後仍保留。
以下命令先受理，再查結果。`args` 的每個元素是原始字串，不包含實例名稱。

```json
{"jsonrpc":"2.0","id":2,"method":"module.command","params":{"appInstanceId":"a7c5ef12","operationId":"op-001","mid":"7","args":["sensor","calibration","status"]}}
{"jsonrpc":"2.0","id":2,"result":{"operationId":"op-001","state":"accepted","mid":"7"}}
{"jsonrpc":"2.0","id":3,"method":"operation.get","params":{"appInstanceId":"a7c5ef12","operationId":"op-001"}}
{"jsonrpc":"2.0","id":3,"result":{"operationId":"op-001","method":"module.command","mid":"7","state":"succeeded","returnCode":0,"data":{"calibrated":true,"channels":[1,2]},"error":null}}
```

| 狀態 | 管理工具可以下的結論 |
| --- | --- |
| `accepted` | 中央已登記工作，尚不能推論副作用 |
| `running` | 正在執行，等待完成或再查詢 |
| `succeeded` | 已觀察到該方法的成功條件 |
| `failed` | 已知失敗，檢查命令回傳碼或錯誤鏈 |
| `outcome_unknown` | 可能已發生副作用，缺乏可靠結果。先核對實際狀態，不自動重做 |

- 以 `(appInstanceId, operationId)` 在中央原子登記。確認 App、方法與輸入格式後，先查重，再對新工作檢查目標狀態及預留容量。
  在保留期內，同方法、相同參數回傳既有操作，即使原 MID 已退出。忽略 JSON 排版、鍵順序或請求 `id`。
  保留陣列次序及字串內容。Param 依宣告型別比對，重送相同的 `"nan"` 可匹配，浮點正負零有別。不同內容回 `operation_conflict`。
- Control 重啟不丟失中央紀錄。未完成記錄不得因滿載被淘汰，無空間就拒絕新操作。
  完成結果有界保存，逾期或找不到回 `operation_unknown`，**不保證跨保留期去重**。客戶端不能因此推斷未執行。
- 斷線、等待逾時、回覆損壞或過大時，區分「確定未送出」和「送出後無法確認」。
  客戶端逾時不改中央狀態。重連後先核對 App，再查 `operation.get`。不自動重送有副作用的操作。
  中央仍在等待可靠結果時維持 `running`。結束追蹤而結果無法確認時記為終態 `outcome_unknown`，
  同樣受保留期保護。遲回覆只解除底層占用，不交給下一次呼叫。

### 判斷 App 與 Module 是否就緒

- `app.info.modules.total` 包含所有活躍、受保護系統紀錄與保留中的歷史。很久以前的紀錄會淘汰，這個值不代表累計啟動數。只計算正在運行的實例請看 `running`。
- `app.info.startupScript` 獨立保存啟動腳本的 `state` 和 `error`。狀態為 `none / pending / running / completed / failed / cancelled`。
  後續 `srun` 不覆寫這筆紀錄。腳本失敗不等於 App 已退出。
- `includeSystem` 預設 false。`module.list` 回 `mid, pid, name, type, kind, state, ready, health, stoppable, restarts`，
  區分本代故障、上次故障與清理故障，診斷附所屬 MID。沿用
  [ModuleState](../module_system/include/vinc/module/module_info.hpp) 的 `queued / starting / running / stopping / restart_waiting / stopped / failed`。
  `ready` 表示當代已 Ready 且仍在 Running。預設僅允許操作一般 Module，System Module 可查但不可由此啟停或轉交自訂指令。
- `module.list` 依 MID 遞增列出活躍與[近期歷史](../module_system/MODULE_LIFECYCLE.md)，同名可有多筆。
  後續各頁沿用第一頁查詢時的最大 MID，翻頁期間新增或重啟的 Module 要重新查詢才會出現。
  每頁仍讀取當下的狀態，期間已淘汰或忘記的歷史可能不再出現。
- `module.start` 只接受已登記的 ModuleType。沿用 `on_name()` 提案及中央核名，不加通用 `name` 覆寫。
  同名競爭只核准一個。以當代中央 Ready 記錄判斷，包含已就緒後迅速完成的 Manual Module，不依賴客戶端剛好看到 Running。
- `module.stop` 按 MID 走 Manager 停止流程。已在停止則等候同代完成，仍保留的終態只回既有事實。
  受理後即使歷史遭淘汰，該操作仍可取得同代完成的證據。若已換代，舊操作不得控制新 MID。
  尚未 spawn 或等待重啟時取消待啟動工作，無當代退出資料就回 `null`，不得套用前代退出碼。
  有程序時須確認退出。`exit` 含 MID、退出碼或 signal，`terminationRequested` 僅表示曾請求強制終止，
  不能單憑它推斷真正退出原因。`failure` 和 `cleanupFailure` 分開記錄當代故障。
  逾時仍由中央監督，不轉移到新 MID，也不據此宣稱全 App 已排空。
- `app.shutdown` 收件後停止接納新工作，走 Shell 正常關閉路徑。Control 也會退出，持有 App 程序的 Launcher 負責確認最終退出。

<a id="health"></a>

### 查詢 Module 健康

`module.list` 的 `health` 只列出 `unknown / healthy / degraded / unhealthy`。
需要原因時用同一 App 的 MID 查詢 `module.health`。例如來源仍在等待第一筆資料時，Module 可以正常運作。

```json
{"jsonrpc":"2.0","id":5,"method":"module.health","params":{"mid":"7"}}
{"jsonrpc":"2.0","id":5,"result":{"mid":"7","state":"running","ready":true,"health":"healthy","reason":"waiting_for_source","changedAgoMs":"300","current":true}}
```

- 中央從同一份快照取得狀態與回報。一般及 System Module 都可查，不呼叫命令 Hook、不占操作表、不建立訂閱或啟用 Lazy Publisher。
- `reason` 為作者提供的短字串，未提供時為 `null`。閒置、等待和故障的判斷由作者負責，見[回報契約](../module_system/MODULE_HEALTH.md)。
- `changedAgoMs` 是距最近變更的單調時間差，以毫秒十進位字串傳送。內容不會自動過期。無可用回報時為 `null` 且健康為 `unknown`，包括持續競寫而暫時無法取得一致樣本的情況。主動回報 `unknown` 仍有變更時間。
- `current` 只在 Running 且已有回報時為真。歷史保留最後回報，查不到該代回 `module_not_found`，不轉查同名新 MID。
- 1.0 管理端可忽略新增欄位。若 `control.discover` 未列出 `module.health`，應標示不支援，不能推定作者回報了 `unknown` 或改送自訂命令。

<a id="reply"></a>

## Module 作者契約

### 唯一的命令入口

C++ 直接替換既有虛擬函式，兩種 RunMode 共用。移除舊整數簽名，沒有第二個 Hook 或轉接層。
所有覆寫都要改簽名並重編。完整範例見 [userExampleModule](../../../examples/userExampleModule/cpp/user_example_module.cpp)。

```cpp
vinc::Result<vinc::CommandReply> module_interface(
    std::vector<std::string> args) override
{
    if (args.size() == 2 && args[1] == "status") {
        return vinc::CommandReply::success({
            {"exposure", exposure_},
            {"capturing", capturing_}
        });
    }

    return 1;
}
```

- `CommandReply` 保有 `int32_t return_code` 和可選的 `CommandObject data`。支援簡單的 `return 0;`、
  `return 1;`、`return -1;` 寫法，純整數不配置資料容器。只保留寫法，舊簽名不能載入。
- Python `module_interface(self, args)` 可回傳 int32 範圍的整數、dict（成功附資料）或顯式
  `vinc.CommandReply(return_code=1, data={"reason": "not_connected"})`。布林不能當回傳碼。
- 回傳碼為 0 時成功，非零時操作為 `failed`，保留原碼和資料，不能因此判定 Module 故障。
  `std::unexpected(error)` 走原有框架錯誤契約，無應用碼時 `returnCode` 為 `null`。保留既有 Hook 例外政策。
- `data` 未提供為 `null`，空物件為 `{}`。物件鍵為唯一 UTF-8 字串。值支援布林、int64／uint64、有限浮點、
  字串、陣列、物件及 null。保留巢狀結構。超出 JSON 安全整數範圍的整數對外轉十進位字串，不丟精度。
  拒絕循環、錯型、超深及超量資料，不能靜默截斷為成功。執行後無法編碼完整回覆時傳送有界診斷，
  記為 `outcome_unknown`，不捏造回傳碼、不重跑 Hook。Python Hook 自身拋出的例外仍依原有故障政策處理。
- Shell、Socket Shell、Tcl、Control 都只呼叫相同 Hook 一次。Shell 可排版資料且保留原回傳碼，
  Tcl 保留既有成功與非零錯誤語意。Control 只取該請求的回覆，不擷取 stdout、stderr 或 Log。
- 中央為啟動補 ModuleType、為命令補該 MID 的核准名稱。C++ 收到這個首項，Python 依原有轉接移除首項。
  呼叫端傳來的首參數即使恰與目標同名也要保留。空字串、空白、引號及多層子命令逐項原樣交付。
  仍遵守[每個 Module 一筆未回覆命令或補全](../module_system/README.md)的限制。送出後逾時仍 Busy，直至遲回覆或退出。

<a id="descriptions"></a>

### 命令描述與執行分離

作者可只描述重要的幾條命令。`module.describe` 只讀取當代已登記的描述，查詢不觸發使用者命令、補全或 Help。
描述可提供命令路徑、用途、參數名稱、型別、必填性、單位、範圍、預設值及選項。以字串陣列表示路徑，
保留每個 token 的邊界。在初始化時使用 C++ 的 `context.commands.describe(...)`
或 [Python](../module_system/python/README.md) 的 `self.context.commands.describe(...)`。
登記須回報無效描述或容量不足，不能默默丟棄。兩種語言使用同一份資料模型。

| 命令路徑 | 公開資訊 | 實際呼叫傳入的 `args` |
| --- | --- | --- |
| `exposure` | 必填整數 `value`，單位 ms，範圍 1 至 1000 | `["exposure","20"]` |
| `sensor calibration status` | 查詢感測器校正狀態，不需其他參數 | `["sensor","calibration","status"]` |

管理端用 `module.describe` 讀取相同資訊，以下只列 `result`。

```json
{
  "mid":"7",
  "acceptsCommandArgs":true,
  "commandDescriptionsComplete":false,
  "commands":[
    {"path":["exposure"],"description":"Adjust exposure","arguments":[
      {"name":"value","type":"int32","required":true,"unit":"ms","minimum":1,"maximum":1000}
    ]},
    {"path":["sensor","calibration","status"],"description":"Read calibration status","arguments":[]}
  ],
  "next":null
}
```

一般 Module 就緒但沒有描述時，`commands: []`、`commandDescriptionsComplete: false`、`acceptsCommandArgs: true`。
只有作者明確聲明完整時，`commandDescriptionsComplete` 才為 true。它指整份目錄，不指當頁。
System Module 或目前不能接收命令的實例回 `acceptsCommandArgs: false`。
描述不作白名單，也不代替 Module 的解析與驗證。Agent 不應猜測未描述命令的副作用。
作者可只回資料、只寫描述、兩者都用或都不用。此版不自動生成語法解析器、Help 或 UI。

<a id="topics"></a>

## Topic 診斷

已知完整名稱時直接用 `topic.describe` 查端點，或用 `topic.stats` 查計數。
要找一組名稱時，`topic.list` 可搭配非零十進位字串 `schema` 篩選，也會列出只有讀者的 Topic。
不篩選型別時請省略 `schema`。Control 也接受 `"0"` 表示不篩選，MCP 若指定此欄位則必須為非零。
**查詢不得建立 Subscriber、啟用 Lazy、借讀或讀取正文**。

| 已知資訊 | 查詢方式 |
| --- | --- |
| 名稱開頭 | `{"prefix":"camera/"}` 直接定位第一個候選。先確認 `control.discover` 的 `features.topicPrefix` 為 `true`。 |
| 名稱片段 | `{"search":"image"}` 比對任意位置，仍可能走完整份目錄。 |
| 全部名稱 | 省略兩個欄位。 |

兩種比對均區分大小寫，照原字串比對。斜線沒有特殊意義，`camera` 也能匹配 `camera2`。
`prefix` 必須是非空字串且不可含 NUL，與 `search` 同時指定會收到 `invalid_params`。
接續時必須帶回相同篩選，**即使 `topics` 是空陣列，也要讀到 `next: null`**。

每次 [Bus 查閱](../message_bus/DESIGN.md#topic-query-protocol)最多掃 128 筆登記、回 16 筆。
遇到空頁且仍有下一頁，Control 可重新排隊續查，一次請求合計最多 4 批，收到第一個非空頁就回覆。
從開始查詢算起滿 2 ms 便不再發起下一批。這只限制是否續查，已排入的讀取仍共用原本的 2 秒期限。
見[大量 Topic 查詢驗收](TOPIC_SEARCH_VALIDATION.md)。

- `kind` 分 `local`、`remote`、`dedicated`。遠端 `@robot/camera/image` 只回本機已知登記，
  匯入 Publisher 的 MID 屬於本機 Network，Subscriber 的 MID 屬於實際訂閱的 Module，尚無來源時仍可查。專線使用中央的完整方向鍵
  `!/camera/detector/image`，不接受猜測接收方的簡寫。
- `topic.describe` 提供發布者與訂閱者身分。端點過多時分頁，`next` 為空前不可宣稱已取得全部端點。
  `allocation` 來自登記，不依 `ringEpoch` 推測。`sharedBytes` 僅含現役 Ring，不能據此宣稱舊借用已釋放。
- `topic.stats` 回單調取樣時間 `sampledAtNs`。各 Publisher 含 `publisherId, ringEpoch, published, collisions`
  和 `readerTimeouts, totalWaitNs, longestWaitNs, currentWaitNs`。只用同 App、同 Publisher、同一非零 Ring 世代的兩次讀值算 Hz。
  閒置時沒有可比較的樣本。碰撞、等待逾時與已確認漏收各自計算。
- `readerTotals` 含 `lostMessages, overwriteEvents, oversizedMessages`，依該 Topic 存續期間累計。
  多讀者合計可能重複計入同一筆訊息。各項獨立取樣，不承諾全域一致的時間點。

下例是 `topic.describe` 查到一個閒置的 [Lazy Publisher](../message_bus/LAZY_PUBLISHER.md)，目前沒有訂閱者。

```json
{"topic":"camera/image","kind":"local","schema":"1847293042","publishers":[{"publisherId":"21","mid":"7","name":"camera","allocation":"lazy","ringActive":false,"ringEpoch":"0","requestedSlots":8,"effectiveSlots":8,"maxMessageBytes":"8388608","sharedBytes":"0"}],"subscribers":[],"next":null}
```

<a id="parameters"></a>

## Param 管理

依[既有 Param 契約](../param/README.md)使用完整名稱。`param.get` 與清單項目共用格式。

```json
{"name":"camera.gain","type":"double","value":1.5,"default":1.0,"permission":"limited","restartHint":"none","version":"5","timestampNs":"1938218475000"}
```

- `bool`、`string` 用對應 JSON 型別。`int8/uint8/int16/uint16/int32/uint32` 用範圍內的 JSON 整數，
  `int64/uint64` 一律用十進位字串。`float/double` 用 JSON 數字，非有限值限指定字串 `"nan"`、`"inf"`、`"-inf"`。
  不推測或變更登記型別，拒絕溢位或非法值。`timestampNs` 為同機單調時間。
  從 TOML 載入後尚未重新登記的項目沿用 `"0"` 表示沒有提交時間，此時 `limited` 與 `none` 是載入預設值。
- 中央代理管理操作，可寫 Limited 和 Public。Control Module 自己的 Context 不取得其他 Module 的擁有權。
  `param.set` 不建立新名稱、不隱含保存。成功只確認中央提交，作者仍可檢查後修正。
  已提交的 Log 設定若在立即更新時出錯，仍保留提交版本並附上 `applyError`。
  `restartHint` 為 `none / module / app`，不代表已套用，也不觸發重啟。
- `param.save` 與修改在中央同一序列處理，不等 Module callback。持久化失敗要回報，不回滾已提交的 live 值。
  沿用未重登記及已停止 Module 的參數保存規則，清單有值不等於目前有擁有者。

<a id="errors"></a>

## 錯誤與版本

下例中 MID 1 是受保護的 System Module，停止請求在受理前遭拒。

```json
{"jsonrpc":"2.0","id":4,"method":"module.stop","params":{"appInstanceId":"a7c5ef12","operationId":"op-002","mid":"1"}}
{"jsonrpc":"2.0","id":4,"error":{"code":-32005,"message":"System Module is protected","data":{"reason":"system_module_protected","retryable":false,"mid":"1"}}}
```

| 代碼 | 穩定的 `reason` |
| --- | --- |
| -32700 / -32600 / -32601 / -32602 / -32603 | `parse_error / invalid_request / method_not_found / invalid_params / internal_error` |
| -32001 | `permission_denied` 預留 |
| -32002 / -32003 / -32004 / -32005 | `app_instance_changed / module_type_not_found / module_not_found / system_module_protected` |
| -32006 / -32007 / -32008 / -32009 | `operation_conflict / operation_unknown / timeout / busy` |
| -32010 / -32011 / -32012 | `topic_not_found / capacity_exceeded / app_closing` |
| -32013 / -32014 / -32015 | `param_not_found / type_mismatch / not_ready` |
| -32016 / -32017 / -32018 | `invalid_cursor / module_name_exists / operation_failed` |

請求本身失敗才使用頂層 `error`。若 `operation.get` 查詢成功，操作失敗仍在 `result` 中回
`state`、應用回傳碼及適用的 `error`。`message` 供人閱讀。工具依 `reason` 判斷，
`retryable` 不授權盲目重送。來自框架的錯誤在 `data` 保留數值 domain、code、operation、
原生來源與數值、原因鏈和省略標記，不洩露啟動 token 或完整私有路徑。
新增可選欄位允許舊讀者忽略。破壞性變更升 API 主版，不支援的方法不送出。

## 已知限制

- 遇到 `module_name_exists` 請先列出現有 Module。持續改用新操作 ID 重試仍會消耗操作表名額。已完成的 Module 診斷另依[生命週期契約](../module_system/MODULE_LIFECYCLE.md)保留。
- [連續查詢短測](VALIDATION.md#cost)中，Windows 的三次往返合計 p99 超過 38 ms，WSL 則在無間隔查詢時有較高 CPU 用量。
  [健康查詢對照](../module_system/MODULE_HEALTH_VALIDATION.md#control-sampling)也在 Windows 的 `module.health`、`module.list` 和 `app.info` 觀察到單次超過 20 ms 的往返。
  兩端負載不同，成因未分離。後續應以相同請求率量測客戶端、Socket 和中央派送各段時間。
