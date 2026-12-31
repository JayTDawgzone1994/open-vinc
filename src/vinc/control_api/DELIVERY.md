# VINC Control API 1.1 交付契約

對外行為以[規格契約](README.md)為準。以下是交付門檻。[1.0 驗收紀錄](VALIDATION.md)僅涵蓋該版功能。1.1 的健康查詢見 [Module Health 驗收紀錄](../module_system/MODULE_HEALTH_VALIDATION.md)。

## 交付目標

讓一個外部工具連入已經在執行的 App，找到可啟動的 ModuleType，啟動後以 MID 下命令，
查詢 Topic、調整 Param、正常停止，最後由 Launcher 確認 App 退出。
全程只依賴協定，不解析畫面、日誌或業務訊息。保留未啟用 Control 的一般 App 使用方式。

```text
Launcher / Agent / vinc-pytools
  └─ Control Socket ── control（獨立 Host，外部 JSON）
                           └─ 內部 Control Channel ── 中央管理服務
Shell / Socket Shell / Tcl ──────────────────────────┤
                                                      ├─ ModuleManager → 目標 Host → module_interface()
                                                      ├─ BusManager 唯讀查詢
                                                      └─ ParamManager 序列化工作
```

## 責任與相容性

| 交付單位 | 應負責的工作 |
| --- | --- |
| [App](../../../apps/vinc/README.md) 與 [SDK](../sdk/INSTALL.md) | 來源版和 installed SDK 都部署 `vincControl`，以可信入口登記 System Module。保留名稱 `control` 及類型 `vincControl`，衝突須指出名稱和來源。關閉時不建立 listener、公告或常駐管理工作。 |
| [中央](../module_system/README.md#system-modules) | 持有 App 身分、當代 Control Session、啟動腳本狀態、命令目錄、操作紀錄和關機流程。啟用失敗顯示原因，中央及其他 Module 繼續服務。 |
| Control System Module | 負責外部連線、JSON 編解碼、格式檢查、請求配對和每客戶端的流量控制。只透過正式的內部請求查詢或操作中央。 |
| [OSAL](../osal/SOCKET.md) | 提供通用本機 Socket、等待與檔案操作。平台能力不足先補通用 OSAL，App 公告、JSON 和重試策略留在上層。 |
| [Module Runtime](../module_system/include/vinc/module/detail/module_object.hpp) 與 [Python Binding](../module_system/python/README.md) | 唯一的命令 Hook、資料所有權、值轉換、描述登記、命令回覆及原有 pump 順序。Module 作者不需引入 JSON 函式庫。 |
| [Shell](../shell/README.md)、[Socket Shell](../shell/SOCKET.md)、Tcl | 共用中央操作及結果。保留各自顯示、指令 return code、Tcl 錯誤與取消語意。外部管理連線不消耗 Shell Session 或搶走 ScriptService 回覆。 |
| [Message Bus](../message_bus/TOPIC_DIAGNOSTICS.md) 與 [Param](../param/README.md) | 擁有各自的查詢、資料驗證、寫入和保存規則。管理服務經指定的整合介面取值，不讀任意私有資料、不解析 Shell 文字。 |
| Python 管理套件 `vinc_pytools` 和 CLI `vinc-pytools` | 提供探索、連入、查詢、操作、等待、逾時與結構化錯誤。可獨立安裝，不依賴 `vinc._native`、完整 SDK 或 App 自身支援 Python Module。 |

### 外部相容與內部重建

- Control API 1.1 新增唯讀 [`module.health`](README.md#health) 和清單摘要，沿用管理通道編碼。
  ModuleManager 提供同代快照，Control 無須直接存取 Host 的診斷映射。
  外部管理工具可繼續使用原有 1.0 方法。

- 1.1 保留 1.0 的 C++ `module_interface()` 簽名和 Python 的整數回傳用法。
  從更早的 C++ 整數簽名升級時，即使未啟用 Control 也須改用[現行命令入口](README.md#reply)。
  沒有舊簽名轉接、雙 Hook 或執行失敗後的第二次派送。命令補全和中央 micro-program 沒有因此取得 Module 管理能力。
- 升級 [Plugin entry](../module_system/include/vinc/module/detail/plugin.hpp) 與
  [Host 啟動及命令協定](../module_system/include/vinc/module/detail/module_protocol.hpp)的相容性識別。
  [Module Health](../module_system/MODULE_HEALTH.md) 使用 Plugin entry 35、bootstrap v18 和 Module 查詢 v3。混版在呼叫新介面前拒絕。
  全量重建中央、Host、Plugin、SDK 與 Python 擴充。不要求更改 Bus 共享布局或 VINC to VINC 線路。
- 對外 `vinc::CommandReply` 不得混用 [Shell 內部同名型別](../shell/include/vinc/shell/detail/command_router.hpp)。
  Module 資料不能觸發 Shell 的 shutdown 等控制旗標。外部元件使用 `control_api`，避開既有 `vinc::control` 內部通道。
- 隨附最小 C++／Python 使用範例、管理工具連線範例、SDK 部署說明、保留名稱、重編要求及已知限制。

## 內部處理規則

**身分與回收。** 以中央啟動世代識別本次 App，Network 關閉時也要有效。中央只接受目前指定的 Control
角色、MID、Session 和協定版本，不能憑名稱或呼叫端聲稱取得管理能力。每次 listener 使用獨立短路徑，
確認可接收後才原子公告。依[私有目錄契約](../osal/README.md#private-directories)處理路徑。
關閉、崩潰和重啟只回收本次擁有的公告與端點。舊 Host 延遲收尾不得移除新公告或其他 App 的檔案。

**排程與去重。** 中央先核對實例，再檢查既有操作，最後才對新操作進行目標驗證、容量預留及派送。
同一操作重查不因舊 MID 已退出而失去紀錄。不得在 supervisor、I/O 執行緒或持有 Module record 鎖時
等待可能依賴自身的啟停、命令、檔案或網路工作。沿用[公平喚醒](../module_system/CONTROL_WAKEUP.md)，
滿載不得忙迴圈。只允許有界執行資源，慢客戶端可被隔離或斷開，不能拖住中央和其他客戶端。

**跨程序資料。** 既有 [Control Channel](../control_channel/include/vinc/control/protocol.hpp) 外框與心跳照舊。
管理請求使用獨立、帶版本的應用協定與內部 request ID。外部 JSON 不原樣交付中央。
逐欄編解碼命令結果與描述，檢查型別標籤、長度、數量、深度、整數溢位、截斷及尾端多餘資料。
框架內使用 [Result 與 Error](../common/README.md)，保留數值、原生診斷及原因鏈。回覆資料須自有，
不能跨程序傳指標、C++ 記憶體布局或借用已失效的 Python 物件。大型正文仍走 Message Bus。

**命令與描述。** 描述跟隨 MID 的建立和失效。以分段路徑表示多層命令，查詢讀取已登記資料，
不向運行中的 Module 同步索取 Help。外部無法從描述推得可執行權限。保留 C++／Python 的 argv 差異、
命令及補全單筆在途限制、錯誤分類和停止順序。一般整數結果不為空 data 建立動態容器。

**容量與期限。** 內部單幀 payload 上限 16 KiB，argv 含前綴最多 256 項。各段編碼須計入自己的標頭、
錯誤、操作 ID 與游標。分頁同時限制掃描量、回傳筆數及位元組。外部 JSON 展開量另計。
對外限制見[容量和期限](README.md#容量和期限)。中央只保存有限筆操作、請求和結果，不保存外部原始 JSON 或正文。
滿載時先拒絕新工作，輸出過大不假裝未執行。正常等待使用單調時間，沿用各服務既有停止與回收責任。

## 驗收矩陣

| 編號 | 測試 | 必須看見的結果 |
| --- | --- | --- |
| C01 | 預設關閉、CLI 單次開啟、Param 保存及重啟、名稱衝突 | 預設沒有對外端點，CLI 不暗存，持久值下次啟動生效，撞名可診斷。 |
| C02 | 同時執行兩 App、舊公告、Control 重啟及中央重啟 | 可在啟動後連入，Control 重啟保留 App ID 及在途紀錄，中央重啟換 ID，舊寫入被拒，另一 App 不受影響。 |
| C03 | 逐位元組拆包、多行合併、亂序回覆、錯誤 ID、畸形／超長輸入、無 ID 寫入 | 正確配對，非法請求零副作用，緩衝有界，其他連線可用。舊版本、偽造角色及過期內部 Session 被拒。 |
| C04 | 兩種 RunMode、C++／Python、Shell／Tcl／Control | 單一 Hook 恰好執行一次。無描述、部分描述與有無資料交叉測試。多層命令、目標同名首參、中文、空參數、引號及空白逐項一致。 |
| C05 | 整數、非零附資料、空物件、陣列、嵌套、極值、錯型、循環、超限及交錯 stdout | 區分命令失敗與框架錯誤。回覆不串線，精度與生命週期正確，傳輸失敗不重做已執行命令。 |
| C06 | 兩個客戶端同時送同 ID、異內容、掉線、過期和滿載 | 可觀測副作用在保留期內只發生一次。衝突、未知和忙碌可分辨，未完成工作不被淘汰。 |
| C07 | 啟動失敗、短命 Manual、同名競爭、重啟換 MID、強制停止、關機 | 受理與 Ready 分開，舊 MID 不能控制替代者，系統角色受保護，確認實際退出、中央回收與子程序清空。 |
| C08 | 命令送出前後逾時、遲回覆、補全並行、慢讀者及停止 | 未送出與結果未知可分，Busy 持續至遲回或退出。監督、心跳、其他客戶端及停止持續推進。 |
| C09 | 4,365 個 Lazy Topic，反覆列舉、查詳情與統計，面板開關兩輪 | 業務訂閱需求依序 0 → 14 → 0 → 14 → 0。查詢本身不增加訂閱、現役 Ring 或借讀，不讀正文。舊 Ring 依安全回收契約驗證。 |
| C09a | [稀疏查詢](TOPIC_SEARCH_VALIDATION.md)與其他管理請求並行 | 已知前綴直接定位，包含搜尋有界續查。空頁後的命中不可遺漏，改篩選的游標拒絕，列舉不改變 Lazy 需求。 |
| C10 | 純訂閱、多發布、專線雙向、遠端匯入、空頁續傳、重新配置 | 穩定目錄不重漏，完整方向及端點分頁正確，不把遠端 MID、世代切換或未量測當成本地同代數據。 |
| C11 | Param 全型別、Limited／Public、舊檔項、未登記、作者修正、保存故障與重啟 | 走中央相同佇列，正確顯示版本與提示，拒絕錯型不改值。提交、套用與保存能分辨。 |
| C12 | 啟動腳本成功、失敗、取消、後續 srun、輸出交錯 | App 狀態與啟動腳本分開，後續腳本不覆寫，管理工具不用解析人類輸出。 |
| C13 | 新舊產物交叉、乾淨 installed SDK、多 App 搬移、獨立 Python 管理工具 | 混版在進 Hook 前拒絕。新產物脫離來源樹可用，關閉 Module Python 的 App 也能被外部工具管理。 |
| C14 | 相同負載比較原版、關閉、啟用閒置與滿載查詢 | 記錄體積、建置時間、啟停、CPU、記憶體、Handle／FD、命令與 Bus p50／p99。無殘留工作或持續增長，發布路徑無新常態採樣。 |
| C15 | 業務健康與生命週期 | 命令卡住、操作表滿載仍能查詢。區分沒有回報、主動撤回與歷史狀態。換代不沿用原值，舊管理端仍可列舉。 |

## 完成交付的證據

- Windows、Linux（可用 WSL）與原生 macOS 以同一目標提交分別記錄 Debug／Release、測試集、環境、失敗與複測。
  缺少平台明列待驗並寫入 TODO，不以其他平台成績替代。壓力和成本對照保留方法、數據及異常分析。
- 至少一組合成 App 完成全流程，另一組使用不同命令和資料形狀驗證通用性。不依賴特定業務、真實遊戲或正式使用者資料。
- 附方法覆蓋表、錯誤範例與可重現步驟。依 [AGENTS.md](../../../AGENTS.md) 保存必要證據後，清理各主機的臨時建置、測試 App、SDK 和端點。
- 本輪不交付通用登入／授權、遠端管理、事件推播、MCP、自動重啟 API、自動指令解析或 UI 生成。
