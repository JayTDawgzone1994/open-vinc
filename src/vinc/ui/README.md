<a id="web-ui"></a>

# Web UI / 瀏覽器工作區

Topic Monitor and Module Graph use paged, demand-driven queries without an App-wide
Topic/count/JSON ceiling. See the [query contract](#paged-browsing) and
[integration and cost results](TOPIC_CAPACITY_VALIDATION.md#stage-4).
Topic Monitor／Graph 已改成分頁與按需查詢，不再以整個 App 的數量或 JSON 大小拒絕顯示。
[容量契約](TOPIC_CAPACITY.md)說明 UI 與 App 共享記憶體預算的分工。

The official Module registers `ui.port` through ordinary Context Param, with
Limited permission and a Module restart hint. Changes apply on the next HTTP
start (`ui disable` / `ui enable`), not immediately. Status distinguishes the
actual and configured port. See [service network parameters](../shell/NETWORK_PARAMS.md).
官方 Module 用一般 Context 註冊 `ui.port`，Limited 權限與 Module 重啟標記。
修改不立即換綁；下次 HTTP 啟動（disable／enable）套用。status 分開顯示實際與設定埠。

The official webUi Module provides a browser workspace, tab lifecycle, and plugin SDK. It is built/registered by default and **automatically started before startup Tcl**. Default listener is 127.0.0.1:31411. Browsers need no Node; central/Host/general Module SDK do not link HTTP/JSON implementations.

第一版提供官方 `webUi` Module、瀏覽器工作區、分頁生命週期及 UI plugin SDK。
預設建置並登記 ModuleType，**隨中央自動啟動，先於啟動 Tcl**；預設監聽 `127.0.0.1:31411`。
瀏覽器不需要 Node.js。中央、ModuleHost 與一般 Module SDK 不連入 HTTP／JSON 實作。

Official vinc.topics provides read-only topic lists, publication Hz, collision/loss diagnostics, and latest-message previews. Official vinc.graph adds a manually refreshed Module/Topic relationship view. Param/Log/Module management, 3D panels, and central administration RPC remain unwired. Topic Monitor uses ordinary read-only Context Bus services, without parameter-write or Module-control authority.

已有官方 `vinc.topics` Topic Monitor：唯讀 Topic 清單、發布 Hz、碰撞／漏資料及最新訊息預覽。
官方 `vinc.graph` 提供手動刷新的 Module／Topic 關係圖。
仍沒有 Param、Log、Module 管理或 3D 面板，也沒有中央修改／管理 RPC。
Topic Monitor 使用一般 Context 的唯讀 Bus 能力，不取得修改參數或啟停其他 Module 的權限。

<a id="建置與啟動"></a>

## System theme / 系統主題

The workspace follows the browser's `prefers-color-scheme`: neutral carbon grays
in dark mode, warm paper whites in light mode (also the fallback). Theme changes
apply to already mounted official panels through inherited CSS tokens, without
reloading panels, querying services or storing a separate preference. Native
controls use the same color scheme. `#246BDF` remains the brand color; lighter
blue text/focus in dark mode keeps controls readable. Green/yellow/red/gray retain
their diagnostic meanings. Graph health borders and blue selection outlines are
independent; Module/Topic shapes remain distinct.

工作區跟隨瀏覽器回報的系統主題：暗色採中性碳灰，淡色及未指定暗色時採微暖紙白。
切換透過 CSS 變數直接更新已開啟的官方面板及原生控制項，不重建面板、不增加資料查詢，
也不另存主題設定。品牌藍為 `#246BDF`，暗底文字／焦點另用較亮色階。
綠／黃／紅／灰仍只表示診斷狀態；關係圖狀態邊框與藍色選取外框並存，節點形狀區分
Module／Topic。主題來源為 `web/workspace/theme.css`；Plugin 使用方式見
[主題契約](PLUGIN.md#theme-tokens--主題變數)。

Validation (2026-11-05): Windows 11 x64, MSVC 19.51, Node 24.19.0, Debug UI
assets/server build and TypeScript checking passed. Chromium workspace tests
passed **8/8**, including explicit light/dark media emulation, live switches
through nested Shadow DOM, retained counter/node identity/position, no graph
refetch, sampled text contrast >= 4.5:1, keyboard focus, dialog and 390px layout.
Native `ui.server` passed **1/1** against the rebuilt assets and official hashes.
Screenshots of workspace/example/trust/topics/graph/mobile and logs are local in
`build/windows-msvc-debug/ui-theme-*.png` and `build/ui-theme-*.log`.
These are Windows Chromium/media-emulation checks, not native macOS/Linux,
Safari/Firefox, a full-project suite or fresh installed-SDK acceptance.

驗證（2026-11-05）：Windows Debug UI 建置、型別檢查通過；Chromium **8/8**，
原生 `ui.server` **1/1**。涵蓋暗／淡色模擬、即時切換、巢狀 Plugin 繼承、保留計數與
節點／位置、不重抓關係圖、抽樣文字對比、焦點、對話框與手機寬度；已檢視實際截圖。
本輪不是 macOS／Linux、Safari／Firefox、全專案或全新 installed SDK 驗收。

## Build and start / 建置與啟動

The source-build instructions below build the frontend. An [installed SDK](../sdk/INSTALL.md)
produced with UI enabled instead ships those built assets and the UI server archive.
`vinc_add_app()` recompiles a thin typed adapter per App against the common message
list, while sharing the server library. The Host resolves `runtime/ui/` and
optional `extensions/ui/` beside the executable. Explicit `--root` selects a
self-contained UI tree with its own `app/` and `plugins/` directories.
See the [App deployment contract](../sdk/DEPLOYMENT.md).

以下為原始碼版前端建置方式。啟用 UI 的安裝式 SDK 會交付已建置前端與 UI server 靜態庫；
`vinc_add_app()` 按 App 重編薄 C++ Module 接線，共用訊息全集及 server 函式庫。
Host 從執行檔所在目錄定位 `runtime/ui/` 與選用的 `extensions/ui/`。
明確指定 `--root` 時只使用該目錄內的 `app/` 與 `plugins/`，不混入其他套件。
詳見 [App 部署契約](../sdk/DEPLOYMENT.md)。

Installed-package evidence (2026-10-29): Windows Debug/Release and WSL Ubuntu 24.04
validate a moved application serving assets, custom-message previews and graph HTTP
requests. UI graph/topics/server suites pass in those configurations. This is not
browser interaction or a macOS packaging test; see [SDK validation](../sdk/INSTALL.md).

安裝套件驗證（2026-10-29）：Windows Debug／Release 與 WSL Ubuntu 24.04 已驗證搬移後的
資源提供、自訂訊息預覽、graph HTTP 請求，以及 UI graph／topics／server 測試。
這不是瀏覽器互動或 macOS 套件測試，詳見 SDK 驗證紀錄。

Frontend builds need Node/npm (locally verified 24.19.0). package-lock pins versions/integrity. CMake never runs npm install or downloads packages.

前端需 Node.js（本機驗證 24.19.0）與 npm。相依版本及 integrity 固定於
`web/package-lock.json`；CMake 不自行執行 npm install 或下載套件。

The optional [dependency setup scripts](../../../tools/README.md) prepare Node/npm
and run `npm ci` for you, without configuring or building a project.

可使用 [相依環境準備腳本](../../../tools/README.md) 安裝／檢查 Node／npm 並執行 `npm ci`；
腳本不配置或編譯專案。

```sh
git submodule update --init --recursive
npm ci --prefix src/vinc/ui/web
cmake -S src -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug
```

The full source build and official SDK always include UI capability, including
libraries and frontend assets. `VINC_BUILD_APPS=OFF` omits the bundled App, not UI
build dependencies. Individual installed component consumers do not start UI.

完整來源建置與官方 SDK 固定包含 UI 函式庫及前端資源；`VINC_BUILD_APPS=OFF` 不會省略
UI 建置相依。單獨連結元件不會啟動 UI。

Central starts the official UI before the startup script. A bind/load failure is
reported without terminating central. Query the default instance in Shell or Tcl:

中央在啟動腳本前自動啟動官方 UI；綁定／載入失敗會回報但不終止中央。
在 Vinc Shell 或 Tcl 查詢預設實例：

```tcl
ui status
```

Open http://127.0.0.1:31411/. UI is a protected **System Module**. Use the central
commands to toggle HTTP without stopping its process:

用瀏覽器開啟 `http://127.0.0.1:31411/`。UI 現在是受保護的 **System Module**；
透過中央命令切換 HTTP，程序仍保持運作：

```tcl
ui disable
ui enable
ui status
ui --help
```

Central retains the desired enabled state for this App lifetime, including across
UI process crashes. A command accepted during retry waiting affects the next
attempt; Starting returns Busy. Enable acknowledgement is not a promise of future
HTTP health. A bind/listener failure uses the shared System recovery policy.
Disable releases HTTP, graph requests and monitor resources; enable creates a new
browser capability. `help --verbose` shows the process and retry diagnostics.
Ordinary `debug stop`, `debug start webUi`, and `webUi ...` launches are rejected.
Only complete framework shutdown stops the System Module. Listener settings and
persistent enable policy are left for future framework Param integration; there is
no replacement user-facing port-setting command in this change.

中央在本次 App 存活期間保留啟用意圖，UI crash 重啟也沿用。待重試期間接受的切換套用於
下次啟動；正在 Starting 時回傳 Busy。接受 enable 不保證之後 HTTP 一直健康，綁定／監聽
失敗交由共同 System 重啟政策處理。disable 釋放 HTTP、graph 請求及監控資源；重新 enable
會換發 browser capability。`help --verbose` 可查程序與重試診斷。
不允許一般 `debug stop`、`debug start webUi` 或 `webUi ...` 建立／停止官方實例。
完整框架關閉才會停止此 System Module；監聽設定與持久化啟用政策留待框架 Param 接線，
本輪沒有新增替代的使用者 port 設定命令。

HTTP endpoints still have no user login or HTTPS guarantee. The browser capability
does not block native clients able to connect. See [System policy](../module_system/README.md#system-modules).

HTTP 仍沒有使用者登入或 HTTPS 保證，browser capability 不阻止能連入的原生客戶端。
重啟與權限契約見上述 System 政策。

System Module acceptance, including actual port conflicts and automatic recovery,
is recorded in the [stage 3 validation](../module_system/README.md#system-module-stage3).
System Module 的真實 port 衝突、自動恢復及平台驗證範圍，見上述第三階段紀錄。

<a id="部署"></a>

## Deployment / 部署

```text
<App directory>/
├── runtime/ui/
│   ├── app/                # Vite 生成的工作區與 third-party.txt
│   └── plugins/
│       ├── vinc.example/
│       ├── vinc.graph/
│       └── vinc.topics/
└── extensions/ui/your.plugin/
    ├── plugin.json
    ├── index.js
    └── style.css
```

App deployment replaces managed content under `runtime/`. Install local plugins
in `extensions/ui/`. This directory may be absent. Both directories share one
catalog and the same package count, byte limits and trust rules. Duplicate IDs
are rejected in full, including collisions with bundled plugins.
`runtime/ui/app/third-party.txt` contains the Open-VINC notices and frontend
licenses. Native binaries follow [SDK license delivery](../sdk/README.md#license-delivery).

更新 App 會重建 `runtime/` 內的受管內容。手動套件請放在 `extensions/ui/`，沒有擴充時可省略此目錄。
兩處套件共用數量、總容量與信任檢查。ID 重複時拒絕全部同名套件，包含與官方套件重名的情況。
`runtime/ui/app/third-party.txt` 包含 Open-VINC 條款／署名、共用第三方盤點及實際前端相依授權。
`app/licenses/open-vinc/` 亦提供三個共用聲明檔供下載。原生 Module binary 依
[SDK 授權交付](../sdk/README.md#license-delivery) 部署。

After plugin changes, restart only the UI Module and refresh the browser, not central/peers. No hot JS unloading, persisted tab state, or package downloader. Changed server catalogs prompt refresh instead of mixing old/new packages.

新增／修改 plugin 後，停止並重啟 UI Module，再重新整理瀏覽器即可。
不需要重啟中央或其他 Module；第一版不做熱卸載 JS、分頁狀態保存或 plugin 套件下載器。
伺服器重啟後清單改變，既有頁面會提示 refresh，不把新舊套件混裝到同一工作區。

<a id="元件與相依"></a>

## Components and dependencies / 元件與相依

```text
中央 ModuleManager ──啟停／heartbeat── ModuleHost
                                      └── vinc_module_ui (native Plugin)
                                           └── vinc_ui
                                                ├── common / OSAL 路徑與位址
                                                └── 私有 cpp-httplib / json / PicoSHA2
瀏覽器 ──HTTP GET── UI Module
  └── Vue 工作區 ──DOM＋PanelContext── UI plugin (ES module)
```

- vinc_ui owns an immutable startup asset snapshot/HTTP service. Server::start returns Result; owner serializes lifecycle/destruction, running may be queried concurrently. No direct Context/central registry/admin authority; injected query adapters return bounded JSON pages.
- Unmodified cpp-httplib owns native sockets via supported APIs: exclusive Windows binding, POSIX reuse-address, no default reuse-port.
- One listener, two fixed HTTP workers,16 queued jobs, no auto-scaling. Existing Host heartbeat/watchdog remain. Listener failure shows running=0/disconnection; currently stop/restart manually.
- UI owns ErrorDomain::Ui=13 identifiers/static catalog. HTTP sends status/generic messages, not native paths/exception text.
- HTTP workers never use Context or invoke user Module callbacks.

- `vinc_ui` 擁有一次啟動的不可變資源快照及 HTTP service；`Server::start()` 回傳 Result，
  owner 串行啟停／析構，`running()` 可並行查詢。不直接接 Context、中央 registry 或管理權限。查詢介面由 UI Module 注入，每次只回傳有界 JSON 頁面。
- cpp-httplib 自行處理其原生 sockets，透過正式設定 API 封裝，未修改上游；
  Windows 排他綁定、POSIX reuse-address，不使用套件預設的 reuse-port 行為。
- 1 個 listener 執行緒、固定 2 個 HTTP worker，最多 16 個等待工作。沒有自動擴充 worker。
  ModuleHost 既有 heartbeat／watchdog 的責任不變。HTTP listener 異常結束會由 `ui status`
  顯示 `running=0`、瀏覽器顯示斷線；目前需手動停止／重啟 UI Module。
- `ErrorDomain::Ui = 13`，固定錯誤與操作碼由 UI 維護；失敗文字經 common 的靜態 catalog。
  HTTP 回覆只使用 status／一般說明，不暴露伺服器原生路徑或 exception 文字。
- HTTP handler 不接觸 Context，不從 worker 呼叫使用者 Module callback。

<a id="資源失敗與信任契約"></a>

## Resources, failures, and trust / 資源、失敗與信任契約

- Startup snapshots app/plugins; HTTP serves exact routes from memory, without per-request files. Startup Result failure affects the Module, not central. Invalid plugins are diagnosed/skipped; all packages sharing duplicate IDs are rejected.
- Relative package paths allow ASCII alphanumeric/_-./ and spaces as specified, rejecting .., symlinks, special files. Root supports strict UTF-8. This is not a filesystem sandbox against authorized concurrent local mutation.
- SHA-256 covers every package file including manifest, sorted by relative path, feeding path+NUL+decimal(byte length)+NUL+bytes. Digest URLs serve that exact hashed snapshot.
- Official pretrust requires build-embedded ID+digest, not a self-declared official flag. Unknown code is not imported before first-use consent. Decisions bind browser origin/ID/digest; unavailable localStorage keeps only page-local consent. Changes reprompt; clearing site data revokes remembered consent.
- **Trust permits executing code in the workspace.** Shadow DOM isolates ordinary CSS, not permissions/execution. Plugins can access window/same-origin state; infinite loops can freeze the page and arbitrary resources cannot be forcibly reclaimed.
- Same-origin script/connect CSP, no framing, Host/Origin checks, and no CORS are not user login or central authorization. Plugin trust buttons confer no central authority.
- Tab visibility retains state. Closing aborts, runs registered cleanup, then dispose. Synchronous lifecycle errors stay panel-local; plugin async jobs handle their own cancellation/failure. Imports cannot cancel/unload and may finish after close, without creating that panel.
- Workspace polls read-only catalog with 5 s retry/3 s request timeout, retaining panels offline. Topic plugin separately polls diagnostics/previews.

- 啟動時將 app／plugins 讀成固定記憶體快照；HTTP 僅依精確 route 讀此快照，不逐次開檔。
  啟動失敗由 Module Result 回報，不終止中央。無效 plugin 列診斷並跳過；重複 ID 的套件全部拒絕。
- 路徑只接受 ASCII 字母數字、`_-. /` 組成的相對路徑；拒絕 `..`、symlink 與特殊檔案。
  部署 root 路徑支援嚴格 UTF-8。這不是對抗有權同時修改本機部署目錄者的 filesystem sandbox。
- SHA-256 包含套件所有檔案（包括 manifest），按相對路徑排序；逐筆輸入
  `path + NUL + decimal(byte length) + NUL + bytes`。URL 含 digest，服務的是同一份已計算快照。
- 官方套件的 ID＋digest 必須與建置時嵌入值相同才預信任；套件自行宣告 `official` 無效。
  外部 plugin 第一次執行前顯示信任視窗，拒絕時不 import；同意以 browser origin＋ID＋digest 保存。
  localStorage 無法使用時只記住當前頁面。變更內容重新詢問；清除瀏覽器網站資料可撤銷記憶。
- **信任 plugin 代表允許它在工作區執行程式。** Shadow DOM 只隔離一般 CSS；不是權限或執行隔離。
  它可以接觸 window／同 origin 內容；無限迴圈仍可能卡住整個頁面，workspace 不能強制回收其任意資源。
- CSP 限制 script／connect 同 origin，禁嵌框架；驗證 Host／Origin，拒絕跨站請求，無 CORS 開放。
  這些不等同登入，更不等同中央的管理授權。批准 plugin 的按鈕不是中央提權介面。
- 開關分頁保留各自狀態；關閉先 abort signal、執行已登記 cleanup，再呼叫 dispose。
  同步 lifecycle 失敗顯示於該面板；plugin 自行啟動的非同步工作仍須自行處理失敗與取消。
  動態 import 不能取消或真正卸載，已批准的 JS 可能在面板關閉後才完成 import；不再建立該面板。
- 工作區連線輪詢唯讀 catalog：斷線不銷毀既有面板，每 5 秒再試，單次 3 秒上限。Topic plugin 自己管理下方的診斷／預覽輪詢。

Settings live in vinc/config.hpp (browser settings in web/workspace/runtime.ts):

設定在 `vinc/config.hpp`（前端在 `web/workspace/runtime.ts`）：

| Setting | Default/behavior |
| --- | --- |
| ui_port | 31411 |
| ui_file_bytes / ui_snapshot_bytes | 8 MiB/file, 64 MiB startup bytes; indices/allocator/HTTP copies extra |
| ui_package_entries / ui_plugin_limit | 1024 entries/package,64 plugin directory entries |
| ui_manifest_bytes / ui_panels_per_plugin | 16 KiB /16 types |
| ui_identifier_bytes / ui_label_bytes | 80-byte IDs /128-byte manifest strings |
| ui_http_workers / ui_http_queue | 2 /16; HTTP closes excess connections |
| ui_http_timeout | 2 s read/write wait, not total request deadline |
| ui_start_timeout / ui_start_poll_interval | 5 s listener startup /5 ms observation |
| ui_stop_timeout | 10 s normal Module stop, then existing forced-exit policy |
| browser limits | 24 tabs,64 trust records,80-char title,240-char notice |

| 設定 | 預設／行為 |
| --- | --- |
| ui_port | 31411 |
| ui_file_bytes / ui_snapshot_bytes | 單檔 8 MiB／啟動讀入累計 64 MiB；不包含索引、allocator、HTTP 回覆副本 |
| ui_package_entries / ui_plugin_limit | 每套件 1024 個目錄項目／最多 64 個 plugin 目錄項目 |
| ui_manifest_bytes / ui_panels_per_plugin | 16 KiB／每套件最多 16 個 panel types |
| ui_identifier_bytes / ui_label_bytes | ID 80 bytes／manifest 字串欄位 128 bytes |
| ui_http_workers / ui_http_queue | 2／16；滿載由 HTTP library 關閉超額連線 |
| ui_http_timeout | 讀／寫等待 2 秒，不是整個 HTTP 請求的硬性總期限 |
| ui_start_timeout / ui_start_poll_interval | listener 就緒觀察 5 秒／5 ms |
| ui_stop_timeout | Module 正常停止預算 10 秒，逾時由中央／Host 既有政策終止該 Module |
| browser limits | 最多 24 分頁、64 筆批准記錄；標題 80 字元、通知 240 字元 |

HTTP accepts GET/HEAD only, without bodies/upload/admin mutation. Slow/queued requests may extend worker join.2 s waits do not guarantee graceful exit within 10 s; existing Module termination policy bounds unresponsive shutdown.

HTTP 只接受 GET／HEAD，不接受 body，不提供 upload／修改管理 endpoint。慢客戶端及已排隊請求
可能延長 worker join；2 秒是等待 timeout，不承諾優雅停止必然在 10 秒內完成，必要時依 Module 政策強制退出。

<a id="plugin-開發"></a>

## Plugin development / Plugin 開發

See [PLUGIN.md](PLUGIN.md), source web/plugins/example/, SDK web/sdk/index.ts. Plugins need not use Vue and receive no Vue app/router/store.

見 [PLUGIN.md](PLUGIN.md)，最小範例原始碼位於 `web/plugins/example/`。
SDK 為 `web/sdk/index.ts`，不要求 plugin 使用 Vue，也不暴露 Vue app/router/store。

<a id="驗證"></a>

## Recorded validation / 驗證

```sh
cmake --build build/debug --target vinc_ui_tests vinc_ui_topic_tests vinc_ui_test_server vinc_ui_module_tests shell
ctest --test-dir build/debug -R "^ui\." --output-on-failure
cd src/vinc/ui/web
npm run typecheck
npx playwright install chromium
# VINC_UI_BUILD 指向欲測試的絕對 build 目錄；Windows 本機預設為 windows-msvc-debug。
npm test
```

Recorded 2026-10-14: Windows x64/MSVC 19.51/Node 24.19.0, ui.server/module/shell passed Debug/Release. Four Chromium scenarios/typecheck and desktop/mobile screenshots passed; Debug Module/Bus/Bag Shell regressions passed. APPS/EXAMPLES/PYTHON/TESTING-off SDK composition had no UI/Node/HTTP dependency. Later macOS UI build, type checking and manual HTTP results are in the [macOS report](../../../README.md#macos-validation); that report does not include browser automation, and the four-suite Linux WSL run does not cover UI.

本機 2026-10-14：Windows x64、MSVC 19.51、Node 24.19.0。
Debug／Release 的 `ui.server`、`ui.module`、`ui.shell` 均通過。
Chromium 四組瀏覽器案例與 Vue／TypeScript 型別檢查通過，檢視桌面與手機寬度截圖。
Debug 既有 `module.shell`、`message_bus.shell`、`bag.shell` 亦通過。
另以 APPS／EXAMPLES／PYTHON／TESTING 關閉的純 SDK 配置確認沒有 UI／Node／HTTP 相依。
後續 macOS 已完成 UI 建置、型別檢查與 HTTP 人工驗證，見[macOS 報告](../../../README.md#macos-validation)；該報告未含瀏覽器自動化，Linux WSL 四套回歸亦未涵蓋 UI。

<a id="page-diagnostics-cost"></a>

### Page diagnostics / 整頁診斷時間（2026-12-14）

The [batch query](../message_bus/TOPIC_DIAGNOSTICS.md) supplies a full
16-row page in one request on the 128-Topic test workload. See the
[SDK, browser and cost results](TOPIC_CAPACITY_VALIDATION.md#batch-integration)
for the measurement boundary and unverified platforms.

同負載的整頁 P50 從 Windows 527.87 ms 降至 26.14 ms，WSL 從 338.65 ms
降至 10.85 ms。測量截至客戶端取得完整資料，不含畫面繪製，未保證延遲上限。

<a id="待處理事項"></a>

## Outstanding work / 待處理事項

- **Test port isolation.** `ui.shell` expects a running listener. During
  [Lazy Publisher validation](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6)
  another App already owned 31411. The same smoke script passed with a test-owned
  deployment and `ui.port = 0`. Keep testing the default separately.
  **測試隔離。** 建議讓 Shell 冒煙測試使用獨立部署與系統分配的埠，
  避免其他 App 占用預設埠時誤判。相關 SDK 案例見[待辦](../sdk/README.md#待處理事項)。

<a id="large-typed-catalogs"></a>

### Large typed catalogs / 大型 typed 型別清單（2026-11-18）

Recorder's isolated cost fixture generated 137 message classes. On MSVC 19.51
Release, the unchanged `module/topic_monitor.cpp` exceeded the normal object
section limit (C1128). Both A/B fixture builds explicitly use `/bigobj`; production
UI flags and behavior were not changed. Topic Monitor still instantiates typed
preview code, so generic Recorder does not eliminate UI compile scaling costs.
Evidence: local `build/image-stage4-cost-win-r3/typed-full.log`.
Review UI catalog/preview compilation separately; do not remove typed preview
validation just to reduce build costs.

Recorder 成本驗收的 137 型別外部 App 讓 UI 的 `topic_monitor.cpp` 出現 C1128。
兩組測試均明確加 `/bigobj` 後重跑；正式 UI 本輪未修改。這是 UI typed preview
的另一項編譯成本，需另案評估，不能宣稱 Recorder 改版已消除整個 App 的模板成本。

<a id="local-windows-port-validation"></a>

### Local Windows port validation (2026-11-04) / 本機端口驗收與後續結果

During Publisher-default validation, `ui.shell` could not bind loopback 8080.
An independent CPython socket bind also returned Windows error **10013**;
netstat showed no listener. The reservation/policy source is unconfirmed.
No process was stopped and no firewall/reservation setting was changed.
That historical failure was not replaced by an ephemeral-port test or a
dedicated Publisher SDK App result. Raw failed run: ignored
`build/publisher-param/windows-regression.log`.

Publisher 預設驗收期間，預設 8080 綁定失敗；Vinc 外的 Python Socket 亦回 10013，
netstat 未見監聽。尚未確認保留／政策來源，未停止其他程序或修改防火牆／保留設定。
當時沒有以臨時端口 UI 測試或專用 Publisher SDK App 通過替代。原始失敗保留於上述 log。

The later [service-network migration](../shell/NETWORK_PARAMS.md#validation--驗證)
sets the approved default to 31411. Windows Release `ui.shell`, `app.system_services`
and the clean installed consumer/application tests now pass, including real HTTP,
custom-message preview and graph access after relocation. This closes acceptance
of the current default; it does **not** diagnose or repair Windows' refusal of 8080.
No host networking policy was changed.

後續依核准契約改為預設 31411；Windows Release 的 ui.shell、app.system_services
及乾淨 installed consumer／application 均通過，包含搬移後真實 HTTP、自訂訊息
preview 與 graph。現行預設驗收已補齊，但不表示找出或修復 Windows 對 8080 的拒絕原因，
也沒有修改主機網路政策。

### Remaining product work / 其餘產品待辦

- **Confirmed next stage:** official management panels/central bridge must authorize official UI MID/Session, never name ui or self-declared official status. Ordinary Param permissions stay unchanged. Before write endpoints, design user login/central command authorization; read-only capability is not administrative authority.
- **Not implemented:** administrative streams, remaining feature plugins, relocatable installer, Electron; no placeholder RPC.
- **Validation limits:** native Linux/macOS, additional browsers, many/slow-client load. Listener failure has status/browser diagnostics but no automatic Module-fault supervision wiring.

- **已確認的下一階段**：官方管理面板與中央管理 bridge。須由中央核准官方 UI 的 MID／session，
  不能以 `ui` 名稱或 plugin 自稱官方取得權限；一般 Module 的 Param 權限維持現況。
  本輪只有防跨站 browser capability；未來加入修改 endpoint 前，仍須設計使用者登入及中央命令授權，不沿用唯讀 capability 冒充管理權限。
- **未實作**：修改管理資料串流、其餘官方 feature plugins、Electron 包裝；不提供 placeholder RPC。
- **驗證限制**：原生 Linux／macOS、多瀏覽器及大量慢連線負載測試待執行。
  目前 HTTP thread 故障由 status／瀏覽器顯示，尚無自動轉換為 Module 故障的監督接線。

<a id="topic-monitor-契約2026-10-25"></a>

## Topic Monitor contract (2026-10-25) / Topic Monitor 契約（2026-10-25）

With UI enabled, open Topics→Topic Monitor. Lists registered topics, known type/hash, active Publisher/Subscriber counts, publication Hz, collisions, and Reader loss. Subscriber-only topics can appear; topics disappear under Bus rules when no registrations remain.

預設 `ui` 就緒後，在左側 **Topics → Topic Monitor** 開啟。清單列出登記中的 Topic、
編譯時已知訊息型別／hash、活動 Publisher 與 Subscriber 數、發布 Hz、碰撞與讀者漏資料。
只有 Subscriber、尚無 Publisher 的 Topic 也可列出；沒有任何登記後依 Bus 規則移除。

For a [dedicated Topic](../message_bus/DEDICATED_TOPICS.md), both panels show
`sender → receiver · topic`. The wire key `!/sender/receiver/topic` identifies
that direction for search, diagnostics and graph edges. The key can occupy
516 bytes. Opening the details never acquires a Reader. Preview requests
for dedicated addresses return HTTP 400. Exact diagnostics expose
`reader_timeouts` as a decimal string per Publisher. It counts attempts
that timed out without publishing, separately from collisions and Reader loss.

[專線](../message_bus/DEDICATED_TOPICS.md)在兩個面板都顯示「發布者 → 接收者 · Topic」。
查詢和關係圖使用完整方向鍵 `!/發布者/接收者/Topic`，最多 516 bytes。
選取專線只查診斷，不占 Reader 名額。直接請求專線預覽會收到 HTTP 400。
每個 Publisher 的詳細資料以十進位字串 `reader_timeouts` 顯示因讀取保護而逾時未發布的次數。
它與碰撞次數、讀者確認漏收的筆數分開統計。

Opening an ordinary preview creates a Subscriber. get_last yields a validated local copy, formatted only after Reader lease release. It uses a Reader slot and can add contention: not a zero-cost passive probe. List sampling alone subscribes/copies no payload. No message history/injection/Param writes/Module controls.

開啟一般 Topic 的預覽時才建立 Subscriber，透過 `get_last()` 取得最新的已驗證本機副本，
在解除 Reader lease 後格式化。這不是被動零成本探針：會占一個 Reader 名額，也可能增加碰撞。
清單取樣不訂閱或複製 payload。沒有訊息歷史、注入訊息、修改 Param 或啟停 Module 功能。

<a id="採樣與燈號"></a>

### Sampling and indicators / 採樣與燈號

Manual main runs pumpOnce and admitted query jobs, then bounded idle sleep. Context and Subscribers remain on main. HTTP workers submit bounded jobs and wait; mailbox locks are released before Context/mapping/copy/formatting. No additional monitor worker is created.

Module 使用 Manual main：pumpOnce、處理已受理的查詢，再有界閒置等待。HTTP worker 只投遞工作並等待，Context／Subscriber 留在主執行緒，不持有信箱鎖進行讀取或格式化，也不新增監控 worker。

| config | Default/meaning |
| --- | --- |
| ui_topic_sample_interval | 1 s sampling, not delivery deadline |
| ui_topic_rate_window / ui_rate_samples | ~5 s /8 samples |
| ui_topic_recovery | 5 s without new issues; after wait ends start from first normal sample |
| ui_topic_red_wait | Current Writer wait>=1 s becomes red |
| ui_preview_interval / ui_monitor_poll_interval | 500 ms browser preview interval /20 ms main idle |
| ui_preview_idle_timeout / ui_preview_topics | 5 s idle Reader release /8 previews |
| ui_history_entries | 128 LRU histories; eviction restarts measurement, never rejects Topic browsing |
| ui_preview_message_bytes | 16 MiB complete image, checked before allocation; excess disables preview, not corruption |
| ui_preview_text_bytes / ui_preview_elements | 16 KiB text /32 array elements |
| ui_preview_nodes / ui_preview_depth / ui_preview_string_bytes | 256 nodes /16 levels /256 bytes per string |
| ui_session_token_bytes / ui_topic_name_bytes | 32 random bytes (16–64 allowed) /256 local Topic bytes plus up to 50 remote or 260 dedicated prefix bytes |

| 設定（vinc/config.hpp） | 預設／意義 |
| --- | --- |
| ui_topic_sample_interval | 1 秒採樣；不是硬性送達期限 |
| ui_topic_rate_window / ui_rate_samples | 約 5 秒滾動窗口／最多 8 筆樣本 |
| ui_topic_recovery | 連續 5 秒沒有新問題；等待結束時由第一筆正常樣本開始觀察恢復 |
| ui_topic_red_wait | Writer 目前持續等待至少 1 秒顯示紅燈 |
| ui_preview_interval / ui_monitor_poll_interval | 官方瀏覽器每輪預覽間隔 500ms／main 閒置 20ms |
| ui_preview_idle_timeout / ui_preview_topics | 5 秒沒再請求就關閉 Reader／最多 8 個預覽 Topic |
| ui_history_entries | 128 筆 LRU 統計歷史；淘汰後重測，不限制可查閱的 Topic |
| ui_preview_message_bytes | 完整映像最多 16 MiB，在接收配置前限制；超過只停用該預覽，不當成資料損壞 |
| ui_preview_text_bytes / ui_preview_elements | 整筆預覽最多 16 KiB 文字／每個陣列最多 32 元素 |
| ui_preview_nodes / ui_preview_depth / ui_preview_string_bytes | 最多 256 個走訪節點／16 層／每字串 256 bytes |
| ui_session_token_bytes / ui_topic_name_bytes | 預設 32 bytes OS 亂數（允許 16–64）／本機 Topic 最多 256 bytes，遠端前綴另計最多 50 bytes，專線診斷前綴另計最多 260 bytes |

Page and exact reads share one history. Each Publisher contributes at most one rate
sample per configured interval. Every read still updates contention and loss.
The frontend reads actual policy thresholds. Hz derives from successful Publisher sequence deltas/steady intervals and sums current sources, not refresh/callback frequency. Initial sources show unmeasured; new IDs reset baselines, not negative rates. Scheduling/control latency makes the 5 s window approximate, without per-message timing/global atomic snapshots.

前端由回覆的 policy 取得實際門檻。瀏覽器刷新頻率、callback 次數不作 Hz 基準：
以各 Publisher 成功發布序號的差與 steady_clock 間隔計算，再加總目前來源。
初次樣本顯示尚未量測。Publisher ID 或 RingBuffer 世代變更都會重建基準，
即使兩次取樣間已退訂再啟用、計數比原本大，也不跨世代計算 Hz。
同一 Publisher 在一個取樣間隔內重複查詢只沿用既有 Hz，碰撞、等待及漏收則每次更新。
取樣間有排程與控制請求延遲，約 5 秒窗口不是逐筆精確時間序列，也沒有全域原子快照。

A Publisher registration can outlive its ring. Topic API 4 exposes `active` per
Publisher and `active_publishers` per Topic. Graph API 6 includes `active` on publish
connections. It indicates whether a ring is allocated. It cannot confirm traffic.
Only active Publishers contribute to Hz. Use **All** to see idle registrations
without subscribers. Opening an ordinary preview can activate a Publisher.

全部 Publisher 已登記但無 RingBuffer 時顯示灰色 Idle，Hz 為未量測的 `—`。
同一 Topic 混合兩種來源時只加總活動來源，Pub 欄保留登記數。Graph 以 Idle
標記尚未配置的發布連線。一般查閱不會要求配置，預覽停止後依下方閒置期限回收。

- Green: no recent **observed** collision/loss/preview-read error, not general application health.
- Yellow: new collision/Reader loss/oversized skip, short wait, or recovery observation.
- Red: current Writer wait over threshold or explicit preview/read/registration error; show reason, never automatically kill a Module.
- Gray: query/browser unavailable; mark stale rather than retain a misleading old green.

- 綠：近期沒有**觀察到**新碰撞／漏資料或預覽讀取錯誤；不是應用功能健康保證。
- 黃：觀察到新碰撞、Reader 漏資料／超量略過，或仍有短暫等待；恢復期間保持黃燈。
- 紅：Writer 當前等待達門檻，或預覽讀取／註冊有明確錯誤；顯示原因，不自動終止 Module。
- 灰：瀏覽器連線／診斷查詢不可用。舊畫面標記 stale，不保留舊綠燈當成新狀態。

0 Hz can mean idle, not failure without an expected rate. If any active Publisher lacks a baseline, total is unmeasured, not zero. Historical collisions/max-wait do not permanently lock colors. A collision counts one reservation blocked by a protected copy or loan, including an immediate timeout. Lost sums confirmed skipped samples per Reader; one message missed by two Readers counts twice. Unpumped readers have not yet confirmed overwrites. Observed retired-source diagnostics remain during Topic lifetime, but counters are not transactional and exit races are best effort, not a lossless event log. Topic removal/central restart discards them.

0 Hz 可表示閒置，沒有期望頻率就不判故障。任一活動 Publisher 尚未有頻率基準時，Topic 合計先顯示尚未量測，不把未知當零。歷史碰撞／最長等待不永久鎖住燈色。
每次 Writer 預留時遇到讀取保護算一次碰撞，包含一般複製、專線借讀及立即逾時。
Lost 為各 Reader 確認跳過的筆數之和，同一筆被兩個 Reader 漏掉會計兩次。
沒有執行讀取／pump 的 Subscriber 還沒確認的覆蓋，不會預先出現在此計數。
關閉的 Reader／Publisher 已觀察診斷於 Topic 存續期間保留；計數跨欄位不是一致交易快照，
退出競爭邊界仍為盡力觀察，不是無損事件日誌。Topic 整體移除或中央重啟不保存這些診斷。

<a id="訊息預覽與-browser-capability"></a>

### Previews and browser capability / 訊息預覽與 browser capability

Existing visit_types/ribosome_visit_fields and designated Storage preview.hpp inspect compiled types, without dynamic loading/interpreters. Unknown schema keeps hash/stats and Unknown type preview. Arrays/nesting/strings are bounded with omissions and rendered via textContent. Strings are arbitrary bytes; non-ASCII/controls use explicit escapes, not guessed encodings. Pause retains text; hidden/closed tabs stop polling and idle TTL reclaims Readers. This is not total RSS budgeting: copies, metadata, JSON/HTTP/allocator add cost.

使用 Ribosome 已產生的 `visit_types`／`ribosome_visit_fields` 及 Storage 指定的
`detail/preview.hpp` 接線，沒有動態載入訊息或新增訊息直譯器。未知 schema 仍顯示統計／hash，
內容標示 Unknown type。大型陣列、巢狀資料與字串明確裁切；文字透過 DOM textContent 顯示。
字串本來是任意 bytes，非 ASCII／控制字元採明確 byte escape，不猜編碼。
暫停預覽保留目前文字；切到其他分頁／關閉分頁取消輪詢，Reader 於 idle timeout 後回收。
不承諾總 RSS 上限：接收副本、Storage metadata、JSON、HTTP 回覆與 allocator 另有成本。

GET /api/session requires X-Vinc-UI:1 and Host/Origin/Sec-Fetch-Site checks. OS randomness creates a service-lifetime token, held only in browser memory, never URL/cookie/storage. Topic/preview GETs require one Bearer Authorization. Restart invalidates it; clients may bootstrap again. No CORS/POST/cross-site preflight. The Topic API v4 serializes 64-bit IDs/hashes/counts/times as decimal strings. Graph capture time uses Unix milliseconds; graph IDs/hashes remain decimal strings.

`GET /api/session` 必須帶 `X-Vinc-UI: 1`，並通過 Host／Origin／Sec-Fetch-Site 檢查。
OS CSPRNG 產生本次 UI service 專用 token，存在 browser 記憶體，不放 URL、cookie 或持久儲存。
`GET /api/topics?api=4&visibility=in_use` 與 `/api/topics/preview?api=4&topic=...` 需單一 Authorization: Bearer token。
UI service 重啟即失效；前端可重新取得，HTTP 無 CORS／POST／跨站 preflight 開放。
Topic 資料 API 為 v4，64-bit ID、hash、計數與時間以十進位字串表示。

Capability blocks direct cross-site web reads, **not user login** or connected native clients. Trusted same-origin plugins already have page access and can fetch diagnostics; this is not a sandbox. Central uses the approved Context Session, never name ui or official claims, to supply ordinary Bus diagnostics.

此 capability 防跨站網頁直接讀取，**不是使用者登入**，也不抵抗有權連入的本機原生程式。
信任的同 origin UI plugin 本來就有完整頁面權限，亦能取得唯讀資料；不要把它當隔離 sandbox。
中央只依既有已核准 Context Session 提供一般 Bus 診斷，不因名稱 ui 或自稱官方而提升權限。

<a id="topic-monitor-實際驗證"></a>

### Historical Topic Monitor validation / Topic Monitor 歷史驗證

Recorded 2026-10-25, Windows x64/MSVC 19.51.36257/CMake 4.3.2/Ninja/Node 24.19.0:

2026-10-25，Windows x64／MSVC 19.51.36257、CMake 4.3.2、Ninja、Node.js 24.19.0：

| Configuration | Related CTests | Repository-relative log |
| --- | --- | --- |
| Debug | 12/12,48.90 s | build/ui-topic-debug-tests.log |
| Release | 12/12,45.05 s | build/ui-topic-release-tests.log |

| 組態 | 相關 CTest | 紀錄（相對 repository root） |
| --- | --- | --- |
| Debug | 12/12，48.90 秒 | build/ui-topic-debug-tests.log |
| Release | 12/12，45.05 秒 | build/ui-topic-release-tests.log |

Scope: UI topics/server/module/shell, six Bus suites, Module context/process. Not all-project coverage; no Linux/macOS/MSVC 19.44 rerun. Related final builds had no warnings/errors and upstream sources were untouched.

範圍為 ui.topics／server／module／shell、六項 message_bus.* 及 module.context／process。
不是全專案全部 CTest，也未在 Linux／macOS 或 MSVC 19.44 重新驗證。
最終相關建置紀錄未見編譯警告／錯誤；未更動 upstream library。

- Real ui.module Host tests read UserExampleFrame, Publisher MID/name/Hz. A test Reader pins a lease: Writer wait>1 s red, release yellow, then 5 s green. Measured overwrites survive unsubscribe; unknown schema keeps diagnostics only.
- ui.topics checks 64-bit codecs, truncation, rejected versions/trailing bytes/cursors,32-Publisher pages below 16 KiB, warmup/restarts, wait/read-error recovery, nested previews/budgets. Controlled steady time tests cache expiry/Reader demand, not actual permanently stuck OS threads.
- Ring tests reject v2, preserve loss on unprotect, reset only quiescent slots; existing process/concurrent integrity/recovery passed.
- HTTP rejects missing token/header, foreign Origin, duplicate/missing/NUL queries; restart invalidates old tokens. HTTP workers never use Context.
- Typecheck and Chromium **5/5** passed: trust/lifecycle, colors, HTML-safe text, pause/resume, stale/disconnect gray, mobile width. Browser state fixtures are bounded simulations; separate CTests cover real process data paths.
- Actual Vinc+webUi+C++ example was browsed for camera/frames Hz/identity/nesting, then gray after central exit, with all children cleaned. Screenshot/log remain local build artifacts.

- `ui.module` 啟動真實 ModuleHost：讀取 UserExampleFrame、發布者 MID／名稱、實際發布 Hz；
  以既有測試 Reader 固定 lease，確認 Writer 超過 1 秒時紅燈、釋放後黃燈及 5 秒後恢復綠燈。
  慢 Reader 的覆蓋量在 HTTP 可見，退訂後保留；未知 schema 仍有診斷但不解碼。
- `ui.topics` 驗證 64-bit 數值 codec、各長度截斷、未知版本／尾端資料／游標拒絕、
  最大 32 Publisher 頁面仍小於 16 KiB、頻率暖機與重啟、等待／讀取錯誤恢復、
  巢狀陣列預覽及輸出預算。以可控制的 steady_clock 時間檢查清單／預覽過期與需求回收，
  沒有宣稱真的讓 OS／UI 執行緒永久掛住。
- 既有 RingBuffer 測試補入 v2 布局拒絕、unprotect 不清漏失計數、quiescent reset 才清計數。
  退出、保護複製及資料完整性的既有真實程序／並行案例通過。
- HTTP 驗證無 token、缺 bootstrap header、外來 Origin、重複／缺少／含 NUL query、
  UI 重啟使舊 token 失效。回覆快取不透過 HTTP worker 操作 Context。
- `npm run typecheck` 通過；Chromium **5/5** 通過，包含既有 plugin 信任／生命週期、
  Topic 燈號、預覽文字不執行 HTML、暫停／恢復、stale 與斷線轉灰、手機不溢出。
  瀏覽器狀態切換案例使用有界 API fixture；真實跨程序資料面由上述 CTest 另外驗證。
- 另以真正的 Vinc＋webUi＋既有 C++ userExampleModule，從 in-app browser 查看
  camera/frames 的即時 Hz、發布者與巢狀訊息；中央正常退出後畫面轉灰，所有測試程序已回收。
  本機畫面存於工作環境的 topic-monitor-live.png；生成截圖／log 不提交到原始碼。

That validation did not run cross-platform/multi-browser/high-topic-count/slow-HTTP stress. It added no forced restarts or changed collision/failure policy; the verification record is not a claim about current Git publication state.

上述驗證尚未涵蓋跨平台、多瀏覽器、大量 Topic／慢 HTTP 客戶端壓力。該次工作沒有新增強制重啟或改變碰撞等待／故障政策；這是歷史驗證紀錄，不描述目前 Git 提交／推送狀態。

<a id="module-graph"></a>

## Module Graph (2026-10-27) / Module 關係圖

With the default UI ready, open **Module Graph → Module Graph**. The official `vinc.graph`
plugin draws `Module → Topic` for publication and `Topic → Module` for subscription.
It fetches when opened, when the visibility changes and on **Refresh**. It adds no polling,
heartbeat thread, subscriptions, payload reads, or Hz sampling. Module labels show
reported application health independently of the notification borders described below.
The existing Topic Monitor retains its own sampling policy.

預設 `ui` 就緒後開啟 **Module Graph → Module Graph**。發布為 `Module → Topic`，
訂閱為 `Topic → Module`。只在開啟、切換顯示模式或按 **Refresh** 時讀取。
不新增輪詢、heartbeat 執行緒、訂閱或訊息讀取，也不計算 Hz。Module 以文字顯示業務健康，
邊框呈現下述通知診斷。
既有 Topic Monitor 的取樣政策不變。

The canvas fills the tab below one toolbar. Drag a node with the left button.
Middle-drag anywhere on the graph to pan. Scroll to zoom. Click a node to
inspect it and press Esc or click the background to dismiss. Enter in Find
centres the next loaded match. **Fit** uses the complete model. The zoom
percentage button restores 100%. Large graphs open at reading scale.

右側工作區只有一列工具。左鍵拖節點，中鍵拖整張圖，滾輪縮放。選取後浮出詳情，
按 Esc 或點空白處關閉。搜尋後按 Enter 依序定位已載入的結果。小圖自動置中，
大圖先以可閱讀比例開啟。按 Fit 看全貌，按倍率回到 100%。

- MID identifies a Module; full topic name identifies a Topic. Ownership comes from
  authenticated Bus registrations, never a topic-name prefix. ModuleType is detail
  text. The graph includes active Modules without connections and Modules waiting for restart.
  The browser hides Stopped and Failed records, including any connections still sampled for their MIDs.
  For retained diagnostics use Shell `help --verbose` or Control `module.list`.
- Repeated registrations of one MID/topic/role share an edge with a count; both roles
  remain separate directed edges. Selection shows individual registration IDs/schema hashes.
- Drag, pan, zoom, search, selection/neighbour highlighting, Auto-layout and Fit view
  are browser-only. Refresh preserves surviving node positions and viewport; new nodes
  receive deterministic grid positions. Changing visibility starts a new layout.
  Layout uses Dagre for small graphs and grouped columns for large graphs.
  Closing the panel discards its layout. Module borders show sampled notification health as described below.
- Module pages and connection pages are sampled separately. The result is **not an
  atomic global snapshot**. A connection whose MID is absent becomes an unresolved node.
  Removed connections disappear after refresh; there is no historical dependency inference.
- Refresh builds a new graph page by page. Failure/cancellation retains the received
  partial graph with an explicit Incomplete indicator; it never marks partial results
  complete. Successful empty traversal clears the graph.

- Module 以 MID、Topic 以完整名稱識別；所有權取自已驗證的 Bus 登記，不猜名稱前綴。
  顯示沒有連線的活躍 Module 和等待重啟的 Module。瀏覽器隱藏 Stopped、Failed 及仍掛在這些 MID 的連線。
  最近結束的紀錄可用 Shell `help --verbose` 或 Control `module.list` 查閱。
- 同 MID／Topic／角色的重複登記合併成帶數量的邊，發布與訂閱方向分開。
  選取節點可查原始登記 ID、schema、MID、名稱、ModuleType 與文字狀態。
- 拖曳、縮放、平移、搜尋、鄰接標示、自動排版均只改瀏覽器畫面。刷新保留既有位置及視角，
  新節點使用網格位置。切換模式時重新排版，按 Layout 可重新整理位置。
  關閉面板後不保留排版。
- 分頁之間不是全域原子快照；找不到 MID 時標示 unresolved，不推測名稱。
  逐頁建立新圖；中途失敗／取消保留本輪已收資料並明確標示 Incomplete，不能把半份資料顯示為完成。成功空結果會清空。

### Data path and limits / 資料路徑與上限

Graph uses the same authenticated, bounded query path as Topics. Each HTTP request
collects one native page. The browser assembles pages incrementally, yields between
pages, and stops on non-advancing/repeated cursors, duplicates or invalid records.
The raw Module pages retain [lifecycle diagnostics](../module_system/MODULE_LIFECYCLE.md).
Validate the entire page before filtering it, then follow the cursor even if all
its MIDs have retired. Modules and connections are matched by MID across pages.
The Topic/connection path does not materialize its whole registry. No whole-graph
deadline or collected-count ceiling applies. Browser memory and
layout costs still grow with the graph; this does not promise unlimited capacity.

The browser keeps identities and positions independently of the rendered cards.
For large graphs it mounts nearby nodes, bundles off-screen links as dashed ends and
switches to a compact overview at high density. Zoom in to inspect individual
labels and registration details. Only presentation is reduced.

只渲染附近節點，延伸到畫面外的連線合併為短虛線。密集時顯示縮圖，放大可查看文字與登記詳情。
Graph 與 Topic 共用認證／有界信箱契約，每個 HTTP request 只收一頁；瀏覽器逐頁建圖、
頁間讓出執行時間。原始分頁保留[生命週期診斷](../module_system/MODULE_LIFECYCLE.md)。
瀏覽器先驗證資料再篩選。整頁只有歷史紀錄時仍跟隨游標取下一頁。游標不前進、重複或畸形資料會停止並顯示不完整。
沒有整張圖的總期限／筆數門檻；瀏覽器記憶體與排版成本仍隨圖形增長。

Vue Flow 1.48.2 and Dagre 2.0.4 are bundled only into `vinc.graph`, with pinned npm
integrities and transitive licenses in `app/third-party.txt`. No CDN, browser Node runtime,
framework-wide frontend state or native dependency is introduced. Official trust hashes
the **built package bytes**, not the Vue/TypeScript sources.

Vue Flow／Dagre 只打包進 `vinc.graph`，不引入 CDN、瀏覽器 Node 或中央原生相依。
版本與 integrity 固定，第三方授權完整交付；官方信任雜湊以實際部署產物計算。

### Historical Module Graph validation / 關係圖歷史驗證

Windows x64 / MSVC 19.51 (toolset 14.51.36231): full Debug and Release builds
passed. The 42 selected Common error, Control Channel, Message Bus, Module System,
SDK and UI CTests passed in each configuration. They include real ModuleHost
pagination across nine isolated Modules and 43 registrations, subscriber-only topics,
authenticated MIDs, stopped-record retention and connection cleanup; codec truncation,
version/cursor rejection and 16 KiB limits; query timeout/late replies, pending-slot
recovery, Busy admission and shutdown wakeup. The SDK external-consumer test builds
with the matching MSVC developer environment.

TypeScript checking and all six Chromium workspace tests passed. The graph test
uses bounded HTTP fixtures to check initial fit after stylesheet/node measurement,
dragging, viewport/position preservation, manual-only fetches, selection/search,
layout controls, stale-graph retention after HTTP or malformed-timestamp failure,
empty results, close cleanup and mobile width. These browser fixtures complement
the real-process CTests; they are not a load benchmark. Screenshots/logs stay under
the local build directory.

Windows x64／MSVC 19.51：Debug、Release 完整建置通過，各 **42/42** 項相關 CTest 通過。
包含真實 ModuleHost 的跨頁清單（9 個孤立 Module、43 筆連線）、只有訂閱者的 Topic、
MID 所有權、停止後紀錄／連線回收，以及截斷／版本／游標／封包上限、逾時晚到回覆、
pending 額度回收、Busy 與停止喚醒。外部 SDK consumer 使用相符的 MSVC 開發環境建置。

TypeScript 檢查與 Chromium **6/6** 通過；圖形測試涵蓋首次量測縮放、拖曳、刷新保留位置／
視角、無自動查詢、選取搜尋、排版控制、HTTP／畸形時間戳失敗保留舊圖、空結果、關閉及手機寬度。
瀏覽器使用有界 HTTP fixture，真實跨程序路徑由 CTest 驗證；不宣稱是壓力測試。
截圖與 log 保留於本機 build，不提交生成檔。

See the [4,365-Topic graph measurements](TOPIC_CAPACITY_VALIDATION.md#visibility)
for the current Windows browser results. Sustained adversarial refresh load
and manual visual acceptance on native Linux and macOS remain open.
[macOS Graph v5 automation](../sdk/MACOS_ENTRY34_VALIDATION.md#health) covers Chrome
with controlled responses and manual refresh on a relocated App. Graph pages intentionally have
no global consistency token; refresh during registration/restart may show a transient
unresolved node until a subsequent refresh.

新版 Windows 大圖量測見[顯示模式驗收](TOPIC_CAPACITY_VALIDATION.md#visibility)。
持續惡意刷新負載、Linux／macOS 瀏覽器目視操作仍待驗證。
後續 macOS Chrome 自動化已驗證 Graph v5 的手動刷新、健康顯示和換代，人工目視驗收仍待執行。
分頁刻意不提供全域一致性 token；登記／重啟中的暫態 unresolved 可能到下次刷新才消失。

### Module health / 業務健康

Graph API v6 includes `ready`, `health`, `reason`, `changedAgoMs` and `current` in each
Module row. The UI reads them through the existing Context query even when Control
is disabled. See the [Module Health contract](../module_system/MODULE_HEALTH.md)
for reporting, lifetime and field semantics. The panel samples age once per
page and renders the optional reason as plain text. Keep secrets out of reports.

| Module label / 節點文字 | Meaning at refresh / 刷新時的意義 |
| --- | --- |
| Unknown · No report available | This sample has no usable report. / 目前無可用回報，原因及時間均為 null。可能尚未回報，或本次未取得一致的資料。 |
| Unknown | The Module explicitly reported Unknown. / 主動回報 Unknown，仍有變更時間。 |
| Healthy, Degraded, Unhealthy | The Module's own assessment. / 作者判定正常、降級或主要功能無法提供。 |
| … · Not current | A retained report while outside Running. / 非 Running 時以灰字顯示上一份回報。 |

Graph v6 隨原有 Context 分頁帶回業務健康，無須啟用 Control。選取 Module 可分別查看
生命週期、Ready、回報原因及變更距取樣的毫秒數。時間以十進位字串傳輸，不在瀏覽器
倒數或自動過期，也不能用來推斷是否有新資料。原因只以純文字顯示，請勿放入機密。
重啟後依新 MID 查閱，不沿用同名舊紀錄。

### Notification health on Module Graph / 關係圖通知健康狀態

Graph API v6 retains the authenticated Module notification summaries introduced in v2. Refresh is manual.
Running with observed healthy notifications is green, degraded notifications yellow, waiting for restart red,
and other transitional, unobserved or unresolved states gray. Selection shows receiver, local sender and
Publisher-route counters, first failure Unix ns, last affected MID and the error chain. Historical errors
remain after recovery. These sampled reports do not confirm heartbeat or callback completion.
See [Pump wakeup](../module_system/PUMP_WAKEUP.md).

Graph v6 保留 v2 加入的 Module 通知診斷，仍由使用者手動刷新。運行中且已觀察到通知正常為綠色，
通知降級為黃色，等待重啟為紅色，其他過渡狀態、未觀察或無法解析為灰色。
選取後可看接收等待、本機送出與 Publisher 路由的計數及原因。歷史錯誤在恢復後保留。
這些取樣無法確認即時 heartbeat 或 callback 完成。

<a id="paged-browsing"></a>

## Paged browsing contract / 分頁查閱契約

Topic API **4** and Graph API **6** must be deployed with matching official plugins.
Old versions/missing `api` are rejected, not silently interpreted as new payloads.
Every endpoint below requires the existing session Bearer capability.

Topic lists and both Graph page kinds require exactly one `visibility` value.
The [Bus registration filter](../message_bus/README.md#topic-browsing) runs before
paging. In Use means both endpoints exist, regardless of rate or allocation.
Neither browsing nor changing modes creates a subscription. An explicit preview
uses a real reader. The panels remember their own display mode locally if browser
storage is available. Switching modes cancels the previous traversal and clears
its selection. Isolated active and restart-waiting Modules remain visible.

| UI | `visibility` | 中央登記條件 |
| --- | --- | --- |
| In Use（預設） | `in_use` | 同時有 Publisher 與 Subscriber，即使長時間未發布仍保留 |
| Subscribed | `subscribed` | 有 Subscriber，包含等待 Publisher 的 Topic |
| All | `all` | 全部登記，包含無訂閱的一般與 Lazy Publisher |

兩個面板分別記住偏好。切換模式會取消舊請求、清除選取並從第一頁重查。
Graph 保留沒有連線的運行中 Module 和等待重啟的 Module。清單查詢不啟用 Lazy，
使用者主動開啟的預覽、Recorder 等真實訂閱依一般登記計入。

Graph starts on first visibility if it mounted in a hidden tab. It cancels
incomplete work when hidden and leaves the result marked incomplete until
manual refresh. When replacing a cancelled traversal, only its replacement's
first page may retry HTTP 429 once after 50 ms inside the original 12 s browser
deadline. The native deadline remains 10 s.

若載入樣式期間切到別頁，Graph 會在第一次可見時開始查詢。途中隱藏會取消載入，
保留不完整提示，回來後可按 Refresh。取消後接手的第一頁若遇 429，在原本 12 秒
瀏覽器期限內等 50 ms 重試一次。原生每頁期限仍為 10 秒。

| GET endpoint | Work and result |
| --- | --- |
| `/api/topics?api=4&visibility=in_use&search=...&schema=...&cursor=...` | Case-sensitive name substring; schema ID, empty/0 means any. At most 16 diagnostic summaries, opaque `next`, `complete`, sampling `policy`. A page may be empty with `next` when the bounded scan has not reached a match. |
| `/api/topics/diagnostics?api=4&topic=...` | Exact lookup, `state=ready` with `topic`, or `missing`. No registry-wide collection. |
| `/api/topics/preview?api=4&topic=...` | Exact lookup independent of the current page. `missing`, `empty`, `unknown`, `too_large`, `error`, or `ready`; HTTP 400 for dedicated keys. |
| `/api/graph?api=6&visibility=in_use&kind=modules\|connections&cursor=...` | Up to 8 Module records or 32 endpoint registrations; `next`, `complete`, `capturedAt`, `atomicSnapshot=false`, `modules`, `connections`. |

Query values must be URL-encoded. Cursors are limited to 2,624 bytes before
URL encoding. Topic cursors bind visibility, search/schema and the Bus
lifetime. Graph cursors bind visibility, kind and the UI service lifetime (which cannot survive
central restart); disabling/re-enabling UI also invalidates them. They are positions,
not retained snapshots, authority tokens or stable pagination across mutations.
Resume with the returned cursor unchanged. Removing the previous key does not
invalidate ordered continuation; new keys before it may require a fresh traversal.

Each list request runs one `query_topic_diagnostics` on the UI Module main thread.
Each row includes name, schema, type, known_type and publisher_count.
Rows also include subscribers, status, reason, nullable hz, lost, oversized and
a publishers array with decimal-string id and collisions. The panel adds
collision counts using BigInt. A malformed or failed page marks the table
unavailable. Deploy matching assets. A metadata-only response cannot supply health.

Only selection needs full diagnostics, also while off-page. The preview has its
own cadence and pause control. Selection changes invalidate pending details and
previews. Detail errors stay in the detail panel. Search resets navigation and
rejects late replies. Selecting a type filters its schema.
During a page or search change, an open detail panel waits for fresh data.
Only a failed page reports monitoring unavailable. Hidden/disposed panels
cancel local work. Idle histories and Readers expire after 5 seconds. LRU history eviction restarts Hz measurement, never hides a Topic.
Initial/new Publisher identities and changed schemas show Measuring, not 0 Hz.

The official Topic plugin serializes its list, diagnostic and preview requests.
Cancelled or expired requests waiting for their turn are skipped. The browser's
3-second timeout includes that wait. An abort can leave an admitted native job
running. Only the next request after cancellation may retry a 429 once after
50 ms within the same timeout. Ordinary contention still returns 429.
Each mailbox accepts one job at a time.
A page's 10-second budget includes queue wait and native work. Timeout is 504,
invalid/version/query input is 400, other unavailable states are 503. Stop wakes
waiters before HTTP teardown. Browser cancellation stops applying results, but
already admitted native work finishes within its own deadline. Each JSON response
is bounded to 256 KiB; that is not an App-wide total. Names/preview image bounds
and native endpoint limits remain their own component contracts.

Topic API 4／Graph API 6 與官方 plugin 必須一起部署；舊版／缺少 api 明確拒絕。
搜尋在中央逐段掃描，可能回傳「本頁無匹配、仍有下一頁」，不先掃完整個 App。
游標綁定顯示模式、查詢及世代。UI 重新 enable 或中央重啟後需重新查閱。分頁不是一致性快照，
增刪期間前方新增的資料可能要重查才看到；刪除上一頁尾端仍可繼續。
清單每頁只向 Bus 查一次，回覆含 Hz、燈號、漏收與各 Publisher 的碰撞次數。
僅選取的 Topic 另查詳細資料，跨頁保留選取。暫停預覽不停止詳細診斷。
切頁或換搜尋條件時，詳細區顯示等待診斷。缺少摘要或清單失敗才標記不可用，
不將未取得的數據填零。詳細查詢失敗只影響詳細區。
預覽獨立查完整名稱。換頁／改搜尋／關閉後的舊回覆
不得覆蓋新畫面。快取淘汰只會重新量測，不會讓 Topic 因數量過多而消失。
Graph 僅開啟、切換模式及手動刷新時逐頁載入，錯誤保留明確標示不完整的本輪圖形。
HTTP 每頁的工作量、大小及期限仍有限；它們不限制整個 App 的 Topic／Graph 總數。

See the [visibility and rendering measurements](TOPIC_CAPACITY_VALIDATION.md#visibility)
and the earlier [paging tests](TOPIC_CAPACITY_VALIDATION.md#stage-3).
官方面板依序送出清單、診斷及預覽查詢。等待期間已取消或逾時的查詢不再送出。
若上一筆已送出的查詢遭取消，下一筆遇 429 可在原期限內等 50ms 重試一次。
不同瀏覽器仍可能互相競爭。一般忙碌或重試仍失敗會明確顯示錯誤。
完整整合與待驗項目見[第四階段報告](TOPIC_CAPACITY_VALIDATION.md#stage-4)。
