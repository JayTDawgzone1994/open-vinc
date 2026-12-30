# SDK 安裝與 App 部署交付契約

操作指令見[安裝指南](INSTALL.md)。平台結果、原始故障和限制見[驗收紀錄](DEPLOYMENT_VALIDATION.md)。

開發者安裝一次 SDK，即可讓多個專案使用 `find_package(vinc CONFIG REQUIRED)`。
每個 App 各自建置、驗收與交付。**安裝交付的主程式和資源，必須與同一次成功建置、驗收的檔案一致。**
目標機不需開發 SDK。平台執行庫、選用的 CPython 和專案自行引入的相依仍須備妥。

## 1. 開發者操作

| 用途 | 操作 | 結果 |
| --- | --- | --- |
| 安裝開發 SDK | Windows 執行 `.\build.bat --install-vinc-sdk`，Linux／macOS 執行 `./build.sh --install-vinc-sdk` | 預設 Release，驗證後登記給 CMake |
| 在專案內組裝 App | 使用來源版 `add_subdirectory()` 或安裝版 `find_package()`，再呼叫 `vinc_add_app()` | 兩種入口共用同一套部署規則 |
| 建置可執行的 App | `cmake --build build/release --target MyApp` | 預設完整成品在 `build/release/output/MyApp/Release/` |
| 交付單一 App | `cmake --install build/release --component VincApp_MyApp --prefix package` | 完整成品在 `package/MyApp/` |

範例假設已配置 Release 建置目錄。一般建置腳本預設 Debug，使用預編譯 SDK 時須選相符組態。
沿用[多 App 組裝介面](../../../apps/vinc/MULTI_APP.md)，每個 App 明確指定 `INSTANCE_NAME`、
`VINC_BUILD_CONFIG`，可選用 `STARTUP_SCRIPT`。目標名稱決定成品名稱，實例名稱決定執行身分。
`VincSDK` 安裝開發套件，`VincApp_<App>` 只交付指定 App。兩者都是 CMake 安裝元件。

## 2. 開發 SDK

沿用[各平台預設位置與參數](INSTALL.md#sdk-install-command)。`--sdk-root` 指向實際專用目錄，
一處只裝一份 SDK。不同組態或工具鏈用平行目錄，禁止巢狀安裝。SDK 與來源、建置、App
目錄分開。專案的設定、生成碼、Python 擴充及建置快取留在專案端，允許多個專案共用唯讀 SDK。

| 位置 | 交付內容 |
| --- | --- |
| `bin/`、`include/`、`lib/` | Ribosome、所需標頭、預編譯庫及平台變體 |
| `lib/cmake/vinc/` | 套件設定、匯出 targets、ABI 檢查、組裝函式和 `profile.txt` |
| `share/vinc/` | App 入口、官方 Module 接線、Kconfig、訊息與模板、Python 綁定材料、Tcl、UI、授權、部署工具與獨立 Control client |
| `.vinc-sdk-install.json` | 一鍵安裝器的所有權和完整性紀錄 |

`vinc_DATA_DIR` 指向 SDK 的 `share/vinc/`。單純查找並連結 `vinc::sdk` 不啟動 App 組裝、
不要求 Module Python。保留[工具鏈和 ABI 檢查](INSTALL.md#matching-build-checks--相容性檢查)。
版本與 profile 描述相容條件。另以相對路徑、內容和必要權限辨識實際產物，搬移不改變識別。
版號相同不代表檔案相同，清單符合也不能單獨授予刪除權。

### 安裝、更新與查找

1. 首裝只用空白或尚未建立的專用目錄。更新先確認為本工具安裝且內容完整的 SDK，
   再詢問 `[y/N]`。拒絕、空輸入或取消時不建置、不更換、不改登記。遇到未知內容、
   本機增刪或修改就保留現場並指出路徑。取得目的地鎖後須重新核對。
2. 在同一檔案系統的獨立目錄完整安裝。依製作 SDK 時產生的必要檔案與資源清單核對內容，
   包含模板、腳本和授權。只對已收到的檔案做雜湊無法偵測漏裝。
3. 暫存和正式位置各用全新的外部專案驗證一次。限定 Vinc 的查找來源，核對
   `vinc_CONFIG` 和 `vinc::sdk` 的 `VINC_PACKAGE_DIRECTORY`，再編譯、連結並執行探針。
   缺件或找到其他 SDK 即失敗。保留正常系統相依的查找。
4. 暫存驗證通過才整套替換。正式驗證通過才提交成功紀錄、回收舊副本。
   首裝中途停止也須能判定尚未完成。直接用 `cmake --install … --component VincSDK`
   匯出時僅接受乾淨位置，不覆蓋受管 SDK，不取得一鍵安裝器的所有權或登記權。
5. 安裝完成後才更新使用者登記 `open-vinc-build-installer`。不同安裝位置共用這筆登記，
   寫入須互斥。`--no-register` 保留原登記，同路徑換版仍會影響指向該處的專案。
   登記失敗回傳非零，保留已驗證的 SDK，列出可用的 `-Dvinc_DIR=<prefix>/lib/cmake/vinc`。
   不改系統 PATH、其他登記或使用端快取，不自動清除使用者的建置目錄。

## 3. App 目錄與所有權

建置輸出和安裝成品使用相同布局。下圖以 Windows 為例，Linux 和 macOS 的入口為 `MyApp`。

```text
MyApp/
├── MyApp.exe
├── runtime/
│   ├── modules/native/<ModuleType>/
│   ├── modules/python/<ModuleType>/<ModuleType>.py
│   ├── python/vinc/
│   ├── lib/tcl9.1/
│   ├── ui/app/
│   ├── ui/plugins/
│   └── licenses/open-vinc/
├── extensions/                         選用，手動安裝
│   ├── python/<ModuleType>/<ModuleType>.py
│   └── ui/<plugin-id>/plugin.json
├── vinc_data/<INSTANCE_NAME>/          框架按需建立
│   ├── params.toml
│   └── logs/
└── .vinc-…                             部署工具保留的內部紀錄
```

**更新只管理已確認歸屬的主程式、整個 `runtime/` 及明列的部署紀錄。** 所有權綁定
App 名稱、`INSTANCE_NAME` 與布局格式。首裝不得接管既有的未知主程式或資源樹。
搬移時帶上完整成品與部署紀錄。沒有紀錄時，不能只憑目錄名稱判定可清理。

| 範圍 | 更新時怎麼處理 |
| --- | --- |
| `runtime/` | 可完整重建。補缺檔、覆寫修改、清除未選用或自行加入的普通檔案與目錄，不逐檔詢問。以更新後的清單為準。 |
| `extensions/` | 保留目的地原有擴充。建置機上的手動擴充不隨安裝帶出，也不從 `runtime/` 自動移入。 |
| `vinc_data/` | 部署器不寫入、不清理、不打包。Param 和 Log 仍依各自契約運作。 |
| 其餘相鄰內容 | 不接管其他工具、授權檔、使用者資源或其他 App。不得整個刪除 App 根目錄。 |

**專案自行決定存檔位置。** Context 不新增資料路徑 API，框架不建立每個 Module 的存檔目錄，
不尋找、備份或搬移業務資料。透過 `SOURCES` 明列的 JSON 可作為隨程式部署的資源，
執行中寫入的存檔由專案自行管理。寫進 `runtime/` 的內容更新時可消失。
若自行刪除整棵 build 以乾淨重建，其中的手動擴充和資料也會一起消失。

<a id="app-paths"></a>

### App 受管路徑與 Unicode

每層目錄與檔名都要使用唯一拼法。例如 `Assets/a.txt` 和 `assets/b.txt` 的檔名不同，
父目錄仍會衝突。請把宣告和實際目錄統一成同一拼法。部署保留原名，僅在比較時由
建置用 Python 依序套用 NFD、`casefold()`、NFD。三平台共用這個流程，Unicode 版本隨
直譯器，檔案系統還可能把其他拼法視為同一項。即使檔案內容相同也拒絕名稱衝突。

- **配置**時，每次 `add_python_module()` 用一批 UTF-8 路徑檢查整份 `SOURCES`，
  比對來源目錄實際列出的名稱，不載入使用者 Module。
- **配置收尾**時，每個 App 以配置用 Python 唯讀檢查 `deployment.plan` 路徑與
  `vinc_set_app_output_directory()` 最後指定的輸出位置。兩者都有問題時，同次列出
  `Build plan` 和 `App output`。遇到含 `$<CONFIG>` 的路徑元件，只檢查其上層。
  預檢不建立成品目錄、不取得部署鎖、不寫紀錄或啟動復原。若 CMake 將實體路徑
  改寫為經過連結的路徑，請升級 CMake 或改用沒有別名的建置及輸出位置。
- **建置與安裝**各自核對來源和目的地是否重疊、舊清單、新清單及現有受管樹。
  兩者都重新檢查展開後的路徑，安裝另檢查套用 `--prefix` 和 `DESTDIR` 的實際位置。
  尚不存在的同層名稱先在目的地的交易暫存目錄試建空檔。各目錄的規則可能不同，
  因此正式放置時仍逐項檢查，不能覆寫另一個名稱已占用的落點。
- **復原**時先核對名稱、備份與預定還原位置。若無法判定唯一落點，保留
  `.vinc-app-pending`、暫存區與現場。先備份完整目錄並釐清拼法，勿手動刪除紀錄來強行啟動。
  如需改用另一個別名，請在乾淨位置重新建置或安裝。

### 啟動與資源查找

- 保持[單一執行檔](../../../apps/vinc/SINGLE_EXECUTABLE.md)與[多 App](../../../apps/vinc/MULTI_APP.md)契約。
  從 OSAL 取得實際執行檔位置。App 根及 Tcl 的 `::vinc::app_dir` 都是執行檔所在目錄，
  不由 Tcl 資源目錄深度或工作目錄反推。各程序不為存檔改變工作目錄。
  內嵌腳本、`-S`、`srun` 和 `recorder record DIR` 的相對路徑規則不變。
- 原生 catalog 指向 `runtime/modules/native/`。UI、Recorder、Network、Control 皆隨 App 交付，
  啟用規則不變。啟用 Python 才交付 binding 與選入的 Python Module。先登記原生與受管型別，
  再掃描手動 Python 擴充。名稱或大小寫衝突時拒絕衝突的手動項並報告。停用時不掃描、不刪手動項。
  保留 [Python 選擇、ABI 與 `-B`](../module_system/python/README.md)，Python 的 cwd 仍為腳本父目錄。
- UI 預設讀取 `runtime/ui/`，也接納 `extensions/ui/`。兩處合計套用[容量與信任規則](../ui/README.md)，
  重複 ID 全部拒絕，官方預信任仍須 ID 和內容摘要相符。明確指定 `--root` 時沿用獨立指定位置。
  缺少選用擴充目錄是正常情況。

## 4. 建置、封存與安裝

1. **先連結，再發布。** `vinc_add_app(MyApp …)` 的 `MyApp` 是完整 App 建置目標。
   內部執行檔先在工作區完成連結，選入的 Module、binding 與資源齊備後才可發布。
   每次建置目標都能檢查及修復資源，即使不需重新連結。失敗不得產生新的成功清單。
2. **一次處理整個 App。** CMake 負責選擇內容和相依，來源版與安裝版各自定位材料。
   每個 App 每次發布只啟動一個配置用 Python 程序，以標準函式庫處理整份清單。
   只暫存新增或改變的檔案，未變的成品不重寫。部署工具不隨 App 執行。
3. **記錄可重驗的成品。** 每個 App、組態分開記錄身分、部署計畫識別、主程式及
   `runtime/` 全部檔案的相對路徑、大小、SHA-256 和必要權限。可搬移清單不依賴原機絕對路徑。
   發版須確認指定建置成功，驗收前後與安裝後的受管內容識別一致。
4. **安裝只讀成功成品。** 按成功清單複製並驗證，不再展開來源樹，也不直接複製整個工作目錄。
   建置後只改來源 `.py` 時仍交付已建置版本。若重新配置後計畫已變、清單失效、受管成品缺失或遭改寫，
   拒絕安裝並提示重建。安裝不執行使用者 Module 或啟動腳本。

**CMake 入口。** `--target MyApp` 發布整個 App。成品路徑用 `vinc_get_app_path(MyApp exe)`，
目錄用 `vinc_get_app_directory(MyApp dir)`。原先使用 `$<TARGET_FILE:MyApp>` 的專案須調整。
修改編譯或連結選項時用 `vinc_get_app_target(MyApp entry)`，自訂成品位置用
`vinc_set_app_output_directory(MyApp …)`。見[組裝範例](../../../apps/vinc/MULTI_APP.md#app-build-targets)。
一般 Module 不需更改 Context 呼叫。

**清單與驗證。** 建置樹中的 `deployment.plan` 記錄輸入，`deployment.receipt` 綁定成功清單。
成品帶有 `.vinc-app-owner` 與 `.vinc-owned-files`，不需帶出建置樹。每次切換後、提交前，
部署器重新列舉實際受管目錄，逐項核對原名、檔案集合、內容、權限及兩份紀錄。
核對通過才解除啟動限制，建置成功才更新收據。安裝會驗證兩份紀錄、
主程式和整個受管檔案集合。中央與 Host 啟動只做輕量檢查，拒絕未提交、身分不符或缺少清單的部署。
這些檢查用來防止誤操作，不提供數位簽章或防惡意竄改保證。

## 5. 更新失敗與復原

更新前先停止使用該 SDK 的建置或目標 App。鎖只協調參與部署的程序，不提供熱更新。
下列規則同時適用 SDK 與 App，各自遵守前述所有權範圍。

- **寫入前**核對實際落點（含 `DESTDIR`），拒絕來源與目的地重疊。按固定順序取得所需鎖，
  限制等待時間。鎖內重驗範圍和所有權，先復原未完成操作，再受理新計畫。逐層檢查新舊清單的大小寫衝突、
  路徑逃逸、檔案與目錄互占、保留名稱。不得沿連結、junction 或掛載點越界。
  復原紀錄也不能把操作範圍擴張至受保護位置。
- **切換時**在同一檔案系統暫存，先寫入可復原紀錄，再改動正式內容。App 有變更時
  先撤下舊入口，保留還原所需內容。新資源核對無誤後才放回主程式。成功紀錄提交前，
  入口若已可見也須拒絕啟動。正常啟動不需逐檔重算雜湊。
- **提交前失敗**時還原上次完整版本，首裝只撤銷本次建立的內容。強制中止後下次操作
  先辨認並完成復原，即使部署計畫已變。若無法證明安全，保留現場、列出路徑與處理方式，
  不刪除唯一可用副本，不啟動混合版本。
- **提交後失敗**只續做清理，明確區分「已安裝、回收未完成」與「未安裝」。
  成功收尾後不累積歷代副本。程序中止可以驗證，跨多次換名不保證斷電原子性。

依[相容性原則](../../../AGENTS.md#backward-compatibility)，舊布局或不相容的所有權格式
一律在寫入前拒絕，提示使用乾淨位置並重建相關元件。不搜尋舊路徑、不自動搬移或清除舊目錄。
本次變更涉及 CMake 目標、部署布局與清單格式，不調整 Bus 協定、Plugin ABI、Param 或 Bag 格式。
