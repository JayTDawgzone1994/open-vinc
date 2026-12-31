<a id="vinc-sdk-與元件目錄"></a>

# VINC SDK and component layout / VINC SDK 與元件目錄

Use the [installation guide](INSTALL.md) for commands, the [deployment contract](DEPLOYMENT.md)
for ownership and recovery, and the [validation record](DEPLOYMENT_VALIDATION.md) for tested combinations.

操作方式見[安裝指南](INSTALL.md)，目錄所有權及復原見[交付契約](DEPLOYMENT.md)，
平台覆蓋與限制見[驗收紀錄](DEPLOYMENT_VALIDATION.md)。

**Incremental SDK builds / 增量建置**

[InstallSdk.cmake](cmake/InstallSdk.cmake) tracks `config.hpp` with
`CMAKE_CONFIGURE_DEPENDS`. Build the SDK producer before installing into a fresh
prefix. The build refreshes the configuration fingerprint when the header
changes. Installation alone does not build the libraries. A consumer still
rejects mismatched headers.

修改 `config.hpp` 後請先建置 SDK 再裝到新目錄。增量建置會更新套件雜湊，
單獨使用 `cmake --install` 不會重建程式庫。保留消費端的標頭一致性檢查。
見[最初問題](../module_system/CONTEXT_CAPACITY_VALIDATION.md#stage-4)與
[增量建置複驗](../module_system/MODULE_LIFECYCLE_VALIDATION.md#sdk)。

When packaging UI, rebuild the server and official plugins together.
[Topic API 4 and Graph API 6](../ui/README.md#paged-browsing) use paged queries.
The Bus budget is an App Param and requires no SDK build option.
See [installed SDK and batch checks](../ui/TOPIC_CAPACITY_VALIDATION.md#batch-integration).
部署時請一併更新 UI 服務及官方 Plugin，避免新舊查詢格式混用。
共享記憶體總額度由各 App 的 Param 管理，無需另設建置參數。

Current builds use [Bus v12](../message_bus/README.md), RingBuffer v6 and
[Plugin entry 35, bootstrap v18 and Module query v3](../module_system/README.md#plugin-compatibility).
Rebuild the Host, Plugins and Python extension against the same SDK.
C++ and Python Modules can report [application health](../module_system/MODULE_HEALTH.md)
through `context.health.report` (Python `self.context.health.report`) even with Control disabled.
All C++ Module overrides now use `vinc::Result<vinc::CommandReply>`, even when
the Control service is off. Existing int32 return statements are valid.
See [command replies and descriptions](../module_system/README.md#command-replies).
The [dedicated Topic contract](../message_bus/DEDICATED_TOPICS.md) adds
`context.subscribe_loaned<T>()` for local, one-to-one reads and
`PublisherOptions::reader_wait_timeout` for all Publishers.
Both source and installed Apps ship the [VINC to VINC](../VINC_TO_VINC.md)
System Module under `runtime/modules/native/vincNetwork/`. Its service defaults to off.
The [Control API 1.1](../control_api/README.md) ships in `runtime/modules/native/vincControl/`.
Its local management listener also defaults to off. The [standalone client](INSTALL.md#control-client)
can manage a C++ App without the Module Python binding.
The same installed headers and binding sources expose [Lazy publishing](../message_bus/LAZY_PUBLISHER.md)
and subscriber queries. No additional library or feature switch is needed.
Earlier acceptance records apply only to their recorded revisions.

目前使用 Bus v12、RingBuffer v6、[Plugin entry 35、bootstrap v18 和 Module 查詢 v3](../module_system/README.md#plugin-compatibility)。
C++ 與 Python Module 皆可透過 Context 回報[業務健康](../module_system/MODULE_HEALTH.md)，
未啟用 Control 時仍可從 Shell 及 Module Graph 查閱。
所有 C++ 模組的 `module_interface` 回傳型別都改為 `vinc::Result<vinc::CommandReply>`。
原本的 `return 0;` 等 int32 寫法仍可用。即使未啟用 Control 也須以同一份 SDK
重建 Host、Plugin 與 Python 擴充。專線可用 `context.subscribe_loaned<T>()`
一對一借讀。所有 Publisher 皆可用 `reader_wait_timeout` 設定等待讀者的期限。
來源版與安裝版 App 皆附 `runtime/modules/native/vincNetwork/`，預設不啟動跨 App 服務。
同樣預設關閉的 [Control API 1.1](../control_api/README.md) 部署至 `runtime/modules/native/vincControl/`。
即使 App 未選用 Python Module，也可用[獨立工具](INSTALL.md#control-client)連線。
下方較早驗收仍僅適用其記錄版本，不能替本次改動背書。

For a runnable external consumer, see the [C++ peer](tests/installed_python/peer.cpp)
and [Python peer](tests/installed_python/python/PythonPeer.py) in `sdk.installed_python`.

**Windows 驗收待追蹤**。2026-12-28 [Module Health 驗收](../module_system/MODULE_HEALTH_VALIDATION.md)的 Debug `sdk.installed_application` 首輪在 `PackageApp` 建置第 23/26 步後失敗，原設定複測通過。`installed_application.cmake` 的 `run_checked` 未列印子程序結果，現有紀錄不足以確認是否逾時。下次補記 result、耗時與部署子步驟，區分負載、檔案系統與建置錯誤。
They exchange a custom `SdkPacket` through two dedicated endpoints. Each sender
fills a write loan. Each receiver reads in the callback and retains an explicit
copy for shutdown. The fixture checks the relocated App and a rebuilt schema.

可參考上述外部專案的 C++ 與 Python 實例。兩端使用自訂 `SdkPacket`，依相反方向建立兩條專線，
直接填入寫入格，在回呼內借讀，另存副本供停止時檢查。`sdk.installed_python` 會在搬移 App 及
重新產生訊息後各檢查一次。

Plugin entry 23 additionally identifies Context's internal image dispatch layout.
See [image subscriptions](../bag/IMAGE_RECORDING_VALIDATION.md#stage-2-validation) and
[fresh SDK acceptance](../bag/IMAGE_RECORDING_VALIDATION.md#stage-4-validation).
Plugin entry 23 另包含 Context 通用映像派送結構；Windows／WSL Debug、Release
已通過本輪乾淨 SDK／雙 App 搬移驗收，Mac 後續也完成[原生驗收](MACOS_RECORDER_CONTROL_VALIDATION.md)。

Central receive-wakeup integration is also exercised by fresh Debug/Release SDK
producers and relocated consumers on Windows/WSL; see the [acceptance report](../module_system/CONTROL_WAKEUP_VALIDATION.md)
for actual counts and retries; native macOS results are in the report linked above. No new public SDK API was added.
中央接收喚醒已納入 Windows／WSL 乾淨 SDK 與搬移驗收；沒有新增公開 SDK API，
實際結果與重跑限制見 Windows／WSL 報告及上述 Mac 原生報告。

`<vinc/module/pump_options.hpp>` is included in the installed header tree and
the public first-include smoke check. `sdk.installed_python` now enables two
Topic workers in both its native Plugin and Python peer, uses bounded rendezvous
to require real cross-Topic overlap, and retains independent messages through
shutdown. It still checks custom schemas, RPC/Param and rejected incompatible
Python environments. Current integration/cost results and the native Mac follow-up are
owned by [parallel pump acceptance](../module_system/PARALLEL_PUMP_VALIDATION.md#stage-4-acceptance).

SDK 已交付 PumpOptions 標頭並納入獨立 include 驗證；搬移 Python App 驗收同時要求
C++／Python 雙 Topic callback 真正交會、持有獨立副本到停止及正常收尾。
本輪結果與 Mac 原生補驗見上述共用紀錄，不以舊 SDK 驗收代替。

`Context::waitForWork()` and Python `context.waitForWork(timeout=None)` are shipped
through the normal SDK, using the Host-owned receiver and existing fallback.
Contracts and this change's acceptance: [Manual wait](../module_system/PUMP_WAKEUP.md#manual-wait-api-2026-11-09--manual-等待介面).
SDK 提供 C++／Python Manual 等待入口，仍由 Host 持有接收資源；契約與本輪驗收見上述連結。

The Recorder adapter now consumes `message_names.hpp` and generic Bus images;
it does not instantiate one subscriber/encoder per generated class. The installed
Ribosome and shared `VincMessages.cmake` emit the same lightweight catalog. Bag's
exported dependency is the Bus **client**, not central control ownership. Rebuild
the Bag library, generator and adapter together. Fresh relocated SDK acceptance
is recorded in stage 4 of [image recording](../bag/IMAGE_RECORDING_VALIDATION.md#stage-4-validation).
Recorder 已改用通用映像與名稱表；來源／SDK 共用生成接線，Bag 相依只到 Bus client。
本次乾淨 SDK 搬移結果見第四階段，包含正文／順序／metadata 與退出驗證。

The installed Recorder adapter also uses this wait. `sdk.installed_recorder`
runs two relocated Apps together twice. It verifies custom message content,
recording completion, normal shutdown and separate journals across restarts.
See [Bag validation](../bag/README.md#recorder-wait-validation) and
[App recovery](../module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-3).
安裝式 Recorder 會在搬移後並行啟動兩個 App，連跑兩輪，驗證自訂訊息內容、
錄製完成、正常退出及各自的資源退役與換代。

Current migration acceptance is recorded in the [Publisher report](../message_bus/PUBLISHER_DEFAULTS.md#validation--驗證):
Windows native C++ consumer/dedicated App passed; WSL consumer/application/Python
and the dedicated App passed. The subsequent [Windows import-policy validation](../module_system/python/README.md#msvc-1951-static-import-review)
also passed the clean installed-Python flow with old MSVCP preloaded. Subsequent
[service-network acceptance](../shell/NETWORK_PARAMS.md#validation--驗證) passed
Windows and WSL installed consumer/application, including HTTP at the new default 31411.
Native Mac source and fresh SDK deployment acceptance is now recorded in the 2026-11-11 follow-up below.
本次 Windows C++ consumer／專用 App，以及 WSL consumer／application／Python／專用 App
已通過；後續 Windows 靜態匯入政策修正也通過舊 MSVCP 預載的乾淨 installed Python
驗收。後續服務網路接線已補驗 Windows／WSL installed consumer／application，包含
新預設 31411 的 HTTP；這些搬移的 Mac 後續驗收見下方 2026-11-11 主報告。

新版 Param／重啟標記的 [macOS 乾淨 SDK 驗收](MACOS_PARAM_VALIDATION.md) 已於
`9f0ec0b` 完成：全新 Debug／Release producer 及 installed consumer／application／python
各 3/3 通過。來源、舊版 SDK 和原始整合失敗保留各自紀錄，不混成一次完整驗收。

The [2026-11-03 Mac exit-repair report](../osal/MACOS_EXIT_VALIDATION.md) records
Debug/Release App, Python and SDK verification, including the separate clean
producer handoff and retained original integration failures. It does not establish
Windows/Linux acceptance of the exit repair. The subsequent
[Windows/WSL follow-up](../osal/WINDOWS_LINUX_EXIT_VALIDATION.md) now records
Debug/Release source regression and all three fresh installed-SDK suites passing
on each platform; it retains the separate mounted-source Tcl build failure.

最新 Mac 退出修復、Plugin 與範例測試補驗見上述報告的
[驗收總結](../osal/MACOS_EXIT_VALIDATION.md#current-acceptance-status)；
原始整合失敗與定點補驗分開記錄。後續 Windows／WSL Debug／Release 已完成同版來源與
三套乾淨 installed SDK 補驗，見上述補驗文件；新版 Mac Param SDK 則已由本頁上方的獨立報告結案。

Central application features use [Kconfig configuration](../../../tools/configure/README.md).
This interpreter requirement applies to application composition, not plain SDK
lookup/linking; Python Module bindings remain a separate capability.

中央應用功能使用上述 Kconfig 設定；直譯器需求限應用組裝，單純查找／連結 SDK 不需要。
Python Module 綁定是另一項獨立能力。

The [multi-App plan](../../../apps/vinc/MULTI_APP.md) now has a common source/installed
App constructor: `vinc_add_app(target INSTANCE_NAME ... VINC_BUILD_CONFIG ... )`.
Stage 2 isolates catalogs/scripts/UI adapters and shares compatible Modules/Python
bindings. Stage 3 adds independent deployment/install and official startup; see the
[composition contract](INSTALL.md#c-application-composition--c-應用組裝).

多 App 已接上來源／安裝式共用建構介面，各 App 必須明確提供設定檔。
第二階段隔離 catalog／腳本／UI 接線，共用相容的 Module 與 Python 綁定。
第三階段已接上獨立部署、安裝與官方 Module 自動啟動；組裝契約見上方連結。

App packages default to `<top-level-build>/output/<App>/<configuration>/` for
both source and installed SDK builds. Runtime data in previous output directories
is not migrated automatically; see the composition contract above.

來源版與 installed SDK 的 App 預設集中到 `<最上層 build>/output/<App>/<組態>/`；
舊輸出目錄的執行期資料不會自動搬移，完整契約見上方組裝指南。

Public convenience entry is `<vinc/vinc.hpp>`/vinc::sdk, aggregating existing APIs/dependencies without an extra runtime or implicit startup. Components retain API ownership; OSAL/Common can be used independently. The umbrella includes time.hpp/Deadline and contract.hpp fatal entries.

對外整合入口是 `<vinc/vinc.hpp>`，CMake target 為 `vinc::sdk`。
它整合現有框架 API 與連結相依；不建立額外 runtime，不因 include 就啟動任何服務。
正式 API 仍由各元件維護，OSAL 可與只依賴標準函式庫的 common 一併獨立使用。
整合入口包含 common 的 `<vinc/time.hpp>`，可直接使用 `vinc::Deadline`；亦包含 `<vinc/contract.hpp>` 的契約終止入口。

Strict UTF-8 path conversion is included through path.hpp; see [OSAL](../osal/README.md#utf-8-與原生路徑).

整合入口亦包含 `<vinc/osal/path.hpp>` 的嚴格 UTF-8 路徑轉換；
契約與限制見 [OSAL](../osal/README.md#utf-8-與原生路徑)。

<a id="使用方式"></a>

## Usage / 使用方式

Production Apps use the framework-provided entry, through source application
configuration or installed `vinc_add_app()`. Custom central/Host mains and direct
user-owned Manager bootstrap are unsupported; see the
[entry contract](../../../apps/vinc/SINGLE_EXECUTABLE.md).
The plain linking example below illustrates independent utility/component use,
not an alternative way to launch an Open-VINC central process or Module.

正式 App 使用框架入口，透過原始碼應用設定或安裝式 `vinc_add_app()` 組裝。
不支援自訂中央／Host main 或使用者自行建立 Manager 啟動框架，完整規則見上述入口契約。
下方單純連結的範例用於獨立工具／元件，不是啟動 Open-VINC 中央或 Module 的替代方式。

Module authors can begin with runnable [C++/Python examples](../../../examples/userExampleModule/README.md) and their Shell/API index.

一般 Module 作者可先看 [userExampleModule C++／Python 對照](../../../examples/userExampleModule/README.md)，
包含可執行的 Shell 操作與 API 閱讀索引。

Below is the C++ SDK. Optional system-Python bindings live in Module System and are selected by App Kconfig's CONFIG_VINC_APP_PYTHON, without linking Python into central/general C++ consumers. See [Python](../module_system/python/README.md) for Context services, containers, and ABI.

以下是 C++ SDK。可選的系統 Python 綁定位於 Module System，由 App Kconfig 的 `CONFIG_VINC_APP_PYTHON` 選擇；
不會讓一般 C++ 使用端或中央連入 Python。Context 的 Bus／Param／Log、訊息容器與 ABI 限制見
[Python SDK](../module_system/python/README.md)。

```cpp
#include <vinc/vinc.hpp>
```

```cmake
# 使用原始碼套件；請先初始化 library/ 下 Tcl 與 toml++ submodule。
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(VINC_BUILD_APPS OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/open-vinc/src open-vinc)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE vinc::sdk)
vinc_deploy_licenses(my_app)
```

<a id="license-delivery"></a>

## License delivery / 授權交付

`vinc_deploy_licenses(target)` is available after the source-package `add_subdirectory`.
It copies the repository's `LICENSE`, `NOTICE`, and [THIRD_PARTY_NOTICES.txt](../../../THIRD_PARTY_NOTICES.txt)
to `licenses/open-vinc/` beside the target's actual output. Keep that directory with the binary when packaging or relocating it.
The parent application's own `LICENSE` is untouched. Calls are idempotent per target; rebuilding an up-to-date target restores missing notices without relinking.
This is build-time copying, with no runtime library or Node/Python requirement.

原始碼套件 `add_subdirectory` 後可使用 `vinc_deploy_licenses(target)`。
它將根目錄的 `LICENSE`、`NOTICE` 及 [THIRD_PARTY_NOTICES.txt](../../../THIRD_PARTY_NOTICES.txt)
複製到 target 實際輸出位置旁的 `licenses/open-vinc/`；打包或搬移二進位檔時須一起攜帶。
不覆蓋應用程式自己的 `LICENSE`。同一 target 重複呼叫不會重複登記；
重新建置已是最新的 target 也會補回遺失的聲明，不必重新連結。
這是建置期複製，不增加 runtime library，也不要求 Node 或 Python。

An App ships one copy for its selected components in `runtime/licenses/open-vinc/`.
Separate Plugin build artifacts use the standalone helper automatically.
Custom executables/libraries that directly link SDK/component targets call the helper explicitly, as above.
For a source-only package, retain the three root files and the upstream license/notice files; the helper does not create an installed CMake package.
The shared inventory includes optional components and incorporated third-party code, so it is a superset rather than a claim that every binary links every listed dependency.
Dependency-pin updates must refresh the inventory; see [library maintenance](../../../library/README.md#license-inventory).

App 在 `runtime/licenses/open-vinc/` 交付整組授權。獨立建置的 Plugin 自動使用上述 helper。
自行直接連結 SDK／元件的 executable 或 library，需如上例明確呼叫 helper。
僅交付原始碼時，保留這三個根目錄檔案與上游授權／聲明；helper 不提供安裝式 CMake 套件。
共用清單包含可選元件及套件內納入的第三方程式碼，是完整盤點範圍，不表示每個 binary 都連入全部套件。
更新相依版本時須同步更新清單，見 [library 維護](../../../library/README.md#license-inventory)。

### License delivery validation (2026-10-26) / 授權交付驗證（2026-10-26）

Windows x64, MSVC 19.51.36257, CMake 4.3.2, Ninja 1.13.2, CPython 3.13.12, Node 24.19.0:
complete Debug/Release builds passed; the selected SDK/Python/UI CTest suites passed **13/13 in each configuration**.
Checks cover upstream license/attribution and pin matching, parallel shared-directory copying,
restoring deleted notices without relinking, preserving application-owned files, missing-input failure,
and real external SDK deployment/relocation. UI HTTP tests retrieve the license page and incorporated-code notices.
All **54** sampled deployed license files match their root inputs by SHA-256, including standalone Python/UI copies.
Frontend type checking passed. The small deployment fixture also passed with Ninja Multi-Config;
this is not a full-framework multi-config validation.

Windows x64、MSVC 19.51.36257、CMake 4.3.2、Ninja 1.13.2、CPython 3.13.12、Node 24.19.0：
Debug／Release 完整建置成功；選定的 SDK／Python／UI CTest **兩種組態各 13/13** 通過。
涵蓋上游條款／署名及版本比對、共用目錄並行複製、不重連結補回遺失聲明、保留應用自有檔案、
輸入缺漏失敗，以及實際外部 SDK 部署／搬移；UI HTTP 測試驗證授權頁面與內含作品署名。
包含獨立 Python／UI 副本的 **54** 份部署授權檔，SHA-256 均與根目錄來源一致。
前端型別檢查通過；小型部署 fixture 亦通過 Ninja Multi-Config，但不代表整個框架已驗證該 generator。

This round did not rerun the full framework test suite or Linux/macOS builds.
The old [isolated Ribosome fixture](../ribosome/README.md#待處理事項) now copies the legal inputs,
but its previously recorded stale assumptions remain unresolved and it was not run.
Local logs and artifact-hash results are under `build/license-delivery-20261026/`.

本輪未重跑完整框架測試，也未建置 Linux／macOS。
舊 [Ribosome 獨立 fixture](../ribosome/README.md#待處理事項) 僅補上授權來源檔複製，
先前記錄的過時假設仍未處理，未執行該腳本。本機紀錄與雜湊結果位於 `build/license-delivery-20261026/`。

<a id="公開-cmake-functions"></a>

## Public CMake functions / 公開 CMake functions

After add_subdirectory(path/to/open-vinc/src open-vinc), call from user CMakeLists:

`add_subdirectory(path/to/open-vinc/src open-vinc)` 後，即可在使用者自己的 CMakeLists 呼叫：

```cmake
add_message_dir("${CMAKE_CURRENT_SOURCE_DIR}/messages")
add_message_dir("${CMAKE_CURRENT_SOURCE_DIR}/camera/messages")

add_module(camera_module
    MODULE_TYPE_NAME Camera
    SOURCES camera.cpp camera_driver.cpp
)
target_include_directories(camera_module PRIVATE include)

add_python_module(detector_python
    MODULE_TYPE_NAME detector
    SOURCES detector.py helpers.py resources/rules.json
)
```

`add_python_module()` registers explicit source/resource files for per-App Kconfig
selection and deployment to `runtime/modules/python/<ModuleType>/`. Native Modules deploy
to `runtime/modules/native/<ModuleType>/`. Add manual Python Modules in
`extensions/python/<ModuleType>/`. See the
[Python deployment contract](../module_system/python/README.md#declaring-and-selecting-modules--宣告與選擇-module).

`add_python_module()` 明列來源及資源，各 App 由 Kconfig 選入後自動 build／install 部署。
原生與 Python Module 各有獨立類型目錄。手動加入的 Module 放在
`extensions/python/<ModuleType>/`。檔案路徑、入口、更新與清理規則見上述 Python 契約。

- add_module(target MODULE_TYPE_NAME name SOURCES...) creates a MODULE library with SDK/messages/C++23/visibility/CRT contracts. It is an ordinary target supporting further target-scoped options. Type matches REGISTER_MODULE; duplicates are rejected.
- No MODULE_BASE_NAME. The Plugin uses a no-argument constructor; source supplies a default BaseModule name or on_name(args). Central validates names, rejects duplicates, and preserves restart naming.
- Internal STOP_TIMEOUT_CONFIG refers to an existing config constant, not a new runtime policy API.
- add_message_dir collects direct .msg children, not recursive. Resolve relative to caller source; reject missing directories and deduplicate canonical ones. Built-ins remain, all types share namespace vinc.
- Normal CMake registrations are collected at configure completion, including parent calls after add_subdirectory. No manual finalize or late registration in user DEFER callbacks.
- Configure registers the schemas. Each build validates them together before compiling consumers. Ribosome preserves modification times on identical headers, retires removed types and rejects invalid input. The installed SDK ships its own generator. See [incremental build validation](../ribosome/INCREMENTAL_VALIDATION.md).
- Catalog collection waits for outer configure completion. New Apps depend only on their selections plus official Modules; the legacy source shell still selects all registrations. APPS=OFF omits that legacy shell, not explicitly declared Apps. Unselected Plugins are excluded from the default build, but may be built by target name. This is not hot loading.

- `add_module(target MODULE_TYPE_NAME name SOURCES ...)` 建立 MODULE 動態庫，自動連結
  `vinc::sdk`／`vinc::messages`，沿用 C++23、Plugin 可見性及 Windows CRT 契約。
  target 是一般 CMake target，可另外呼叫 target_link_libraries／target_include_directories。
  ModuleType 名稱須與 C++ `REGISTER_MODULE` 相同；同次組裝重複種類或 target 會拒絕。
- 不再提供 `MODULE_BASE_NAME`。Plugin 以無參數建構子建立；Module source 可使用
  `CameraModule() : BaseModule("cameraNode") {}` 提供預設提案，或覆寫 `on_name(args)`。
  中央仍驗證名稱、拒絕重名並保留重啟名稱一致性。詳見 Module System。
- Framework 內部亦可指定 `STOP_TIMEOUT_CONFIG`，值為既有 vinc::config 常數名稱；
  一般使用者不必指定。這不是新增的執行期 policy API。
- `add_message_dir(directory)` 登記該目錄直接包含的 `.msg`，不遞迴。相對路徑以呼叫端
  CMakeLists 所在目錄解讀。不存在的目錄拒絕；相同 canonical 目錄去重。
  內建 vinc_messages 目錄保留，可增加多個使用者目錄；所有訊息共用 vinc 命名空間。
- 配置結束時統一收集一般 CMake 呼叫，外部父專案在 add_subdirectory 返回後登記仍有效；
  不需手動 finalize。請在正常配置流程呼叫，不在使用者自己的 DEFER callback 中晚登記。
- 配置期間只登記 `.msg`。來源版建置時先編譯 Ribosome，安裝版直接使用 SDK 隨附的工具。
  每次建置都驗證所有訊息，內容相同的標頭保留修改時間，生成失敗就停止建置。
  新增／刪除 `.msg` 由 CMake 追蹤，重名（含大小寫）拒絕；跨目錄引用由 Ribosome 解析。
- catalog 延至外部父專案配置結束後收集；新 App 僅相依選中的自訂 Module 與官方 Module，
  舊來源 shell 仍選入全部登記。VINC_BUILD_APPS=OFF 只略過舊 shell，不影響明確宣告的 App。
  未選 Plugin 不列入預設建置，但可指定 target 建置；不是即時載入 Plugin。

These registration functions are available from source and installed packages without manually including private CMake files. Installed application assembly uses [vinc_add_app](INSTALL.md). The old vinc_add_process_module alias is removed. Headers remain vinc_messages/Name.hpp; typed consumers and optional Python bindings share the merged compile-time type list without runtime registry.

上述登記 functions 由原始碼與安裝式套件提供；不要求使用者另外 include 私有 CMake 檔。
安裝式應用由 [vinc_add_app](INSTALL.md) 組裝，亦可經 Kconfig 啟用應用專屬 Python 綁定。
舊 `vinc_add_process_module()` 名稱不保留。生成標頭沿用 `<vinc_messages/Name.hpp>`；
Bag 與啟用時的 Python SDK 取得同一份合併型別清單，沒有新增 runtime schema registry。

<a id="本輪驗證2026-10-12"></a>

### Recorded CMake API validation (2026-10-12) / 本輪驗證（2026-10-12）

Windows x64/MSVC 19.51.36257/CMake 4.3.2/Ninja 1.13.2/system Python 3.13:

Windows x64、MSVC 19.51.36257、CMake 4.3.2、Ninja 1.13.2，啟用系統 Python 3.13：

- Full Debug/Release builds; Debug full **75/75**.
- Release initially **74/75**: a Socket test mistook asynchronous Log prompts for help completion. The test now identifies the response, with unchanged runtime. Five Release reruns/one Debug rerun passed; other 74 were not repeated after that test-only edit.
- Both external consumers cover late Module/message registration, cross-directory dependencies, edits/add/delete, invalid schema/recovery, duplicate types/case collisions, real central launch and updated constants.
- The isolated generator script has stale assumptions and was not run; see [Ribosome TODO](../ribosome/README.md#待處理事項). No Linux/macOS verification in that round.

- Debug／Release 完整建置成功；Debug 完整 CTest 75/75 通過。
- Release 完整 CTest 初次 74/75 通過；Socket Shell 測試將非同步 Log 通知的提示符
  誤認為 help 回覆結尾。測試改為先辨認命令回覆，不修改 Shell runtime。
  修正後 Release 連續 5 次、Debug 補跑 1 次均通過；其餘 74 項未因測試修正重跑。
- 兩種組態的 sdk.external_consumer 均通過：父專案後註冊 Module 與訊息、跨目錄相依、
  訊息修改／新增／刪除、無效 schema 失敗與復原、重複 ModuleType／大小寫訊息碰撞，
  以及中央實際啟動外部 Module 並讀到更新後的訊息常數。
- 生成器舊獨立來源副本腳本仍有過時假設，未列入本輪測試；見
  [Ribosome 待處理事項](../ribosome/README.md#待處理事項)。Linux／macOS 本輪未驗證。

Logs: build/cmake-api-*-tests.log. That change originally used entry 6/bootstrap v11; see Module System for current markers. All connected consumers rebuild together; see [Module source/CMake contracts](../module_system/README.md#source-擁有實例命名與公開-cmake-接線2026-10-12).

本機紀錄位於 build/cmake-api-*-tests.log；當時使用 entry 6／bootstrap v11，目前標記、相容性與
重建要求見 [Module System](../module_system/README.md#source-擁有實例命名與公開-cmake-接線2026-10-12)。

SDK supplies neither main nor message generation by itself; include/link starts no services. Central-owned main with embedded startup is available through vinc_add_app, documented in [application setup](../../../apps/vinc/README.md#打包應用程式的啟動腳本). Central initializes Tcl/Socket automatically, unlike child Modules. APPS=OFF above is SDK-only; declare your App with vinc_add_app. Shell exposes only errors/SocketShellOptions, not internal Shell/SocketShell/ScriptService/TclRuntime/init APIs. CLI selects listener settings; see [Shell](../shell/README.md). Build-time vinc_deploy_tcl follows the actual target directory or an explicit destination; see [Tcl](../../../library/tcl/README.md). User/built-in messages share vinc::messages and explicit generated includes; Ribosome development API is not SDK. Source add_subdirectory remains supported. The opt-in installed C++ SDK now provides find_package(vinc CONFIG REQUIRED); vinc_add_app assembles installed C++ applications. See [installed SDK](INSTALL.md).

`vinc::sdk` 本身不提供 main、不生成使用者訊息；include 與連結不會啟動服務。
需要直接開啟即可執行固定部署腳本的應用，可使用 `vinc_add_app(App INSTANCE_NAME ... VINC_BUILD_CONFIG ... STARTUP_SCRIPT ...)`，
由中央提供 main 並嵌入腳本；建置順序、名稱與部署契約見
[中央應用設定](../../../apps/vinc/README.md#打包應用程式的啟動腳本)。
中央 `Vinc` 啟動時自動初始化 Tcl 並開啟 Socket Shell，兩者都是預設功能，
使用者不負責呼叫初始化或服務啟停函式；Module 子程序也不建立中央 Shell。
上例關閉 `VINC_BUILD_APPS` 是只建置 SDK 消費端；需要中央執行檔時呼叫 `vinc_add_app()`。
SDK 對 Shell 只提供錯誤分類與 `SocketShellOptions` 設定資料；
`Shell`、`SocketShell`、`ScriptService`、`TclRuntime` 和初始化函式均屬框架內部接線。
使用者透過中央 CLI 調整 IP、port 與 timeout，詳見 [Shell README](../shell/README.md)。
框架建置使用 `vinc_deploy_tcl(target)`，預設部署到 target 實際輸出目錄，亦可明確指定目的地；
部署 helper 的契約與平台限制見 [Tcl 整合](../../../library/tcl/README.md)。
登記的自訂訊息與專案內建訊息統一使用 `vinc::messages`（既有 `vinc_messages` target 仍可用），
並另外 include `<vinc_messages/name.hpp>`。SDK 不包含 Ribosome 開發介面。
原始碼 `add_subdirectory` 仍支援；已增加可選的 `find_package(vinc CONFIG REQUIRED)` 安裝式 C++ SDK。
應用組裝、自訂訊息與官方 C++ Module 的範圍及限制見 [安裝式 SDK](INSTALL.md)。

The aggregate brings many headers/dependencies; select individual component headers/targets for smaller dependency sets.

整合入口會帶入較多標頭與連結相依。需要較小相依集合時，直接選用元件的標頭與 target。

<a id="元件與-target"></a>

## Components and targets / 元件與 target

| Component | Target | Responsibility |
| --- | --- | --- |
| common | vinc::common | Result/Error foundations/config |
| error catalog | vinc::errors | One static text-query implementation |
| osal | vinc::osal | General OS capabilities |
| concurrency | vinc::concurrency | Shared synchronization tools |
| control_channel | vinc::control | Sessions/protocol/heartbeat |
| control_api | vinc::control_api | System Module for local JSON-RPC management and App endpoint cleanup |
| output_hub | vinc::output_hub | Capture/fanout/rendering |
| message_storage | vinc::message_storage | BaseMessage/MessageArray/generated storage |
| message_bus | vinc::message_bus | Client, BusManager, RingBuffer |
| param | vinc::param | Context facade/types/codecs; internal targets in Param |
| log | vinc::log | Context logging/fmt, no central file owner |
| rpc | vinc::rpc | Typed request/response facade; internal targets in RPC |
| module_system | vinc::module | BaseModule/Plugin client dependencies |
| module_system | vinc::module_manager | Central Manager |
| module_system | vinc::module_runtime | Host Runtime, dispatched by the framework App |
| shell | vinc::shell | Internal services; public settings/errors only |
| vinc_messages | vinc::messages | Definitions/generation usage requirements |
| sdk | vinc::sdk | Aggregate, excluding generated messages |

| 元件 | target | 責任 |
| --- | --- | --- |
| common | `vinc::common` | 統一 Result／Error 基礎、暫時 config |
| 錯誤查詢整合 | `vinc::errors` | 組合各元件 C++ 靜態錯誤表，提供唯一文字查詢入口 |
| osal | `vinc::osal` | 通用 OS 能力 |
| components/concurrency | `vinc::concurrency` | 框架並行工具 |
| control_channel | `vinc::control` | 控制通道、協定與 heartbeat |
| control_api | `vinc::control_api` | 本機管理服務與 App 端點回收 |
| output_hub | `vinc::output_hub` | 程序輸出擷取、分送與呈現 |
| components/message_storage | `vinc::message_storage` | BaseMessage、MessageArray 與生成訊息支援 |
| message_bus | `vinc::message_bus` | Publisher／Subscriber、BusManager 與 RingBuffer |
| param | `vinc::param` | Context 參數 facade、型別與 codec；Host／中央內部 target 見 Param README |
| log | `vinc::log` | Context Log facade／fmt；中央保存私有相依不外洩 |
| rpc | `vinc::rpc` | Context typed request／response facade；Host／Manager 私有接線另列於 RPC |
| module_system | `vinc::module` | BaseModule、Plugin client 相依 |
| module_system | `vinc::module_manager` | 中央 ModuleManager |
| module_system | `vinc::module_runtime` | 框架 App 分流呼叫的 Host Runtime |
| shell | `vinc::shell` | 框架內部的 Shell、Socket Shell、Tcl 執行；設定及錯誤型別公開 |
| vinc_messages | `vinc::messages` | .msg 定義與生成標頭使用需求 |
| sdk | `vinc::sdk` | 以上現有框架 API 的便利入口，不含生成訊息 |

<a id="目錄與相依原則"></a>

## Layout and dependency principles / 目錄與相依原則

```text
component/
├── CMakeLists.txt
├── README.md
├── include/vinc/<component>/
│   ├── public_api.hpp
│   └── detail/                 # 內部接線／布局／native 宣告
├── src/                        # .cpp；可按 runtime、host 或平台分目錄
└── tests/                      # 測試專用 helper 亦留在此處
```

- Headers stay in component include, implementations in src, test helpers outside SDK.
- Visible detail is not a public promise; only designated contracts are integration dependencies.
- Targets propagate usage requirements; never include another component src directly.
- Template-required detail may be header-visible without altering runtime/template semantics for aesthetics.
- apps/vinc composes main/catalog; process/Bus examples stay examples.
- Root [messages](../../../vinc_messages/README.md) owns .msg; each build writes its own generated headers, never source.
- Manager/hooks use Common Result, no old integer table. Manager creation is explicit; Shell borrows it, with no implicit singleton.
- Context/pump is implemented through BaseModule and context.hpp; lifecycle belongs to Module documentation.
- RuntimeServices is internal, not in vinc.hpp; common_error only adds public classification. Host/Plugin lifetime belongs to their contracts; add_module builds a Plugin, not an executable.

Stage 1 of the [FD/spawn repair plan](../osal/FD_SPAWN_PLAN.md) adds separate
Host/Plugin coordination wiring and introduced Plugin entry **11**.
[Param RegisterOptions/restart hints](../param/README.md#restart-hints) subsequently used entry **13**;
see [Module System](../module_system/README.md#plugin-compatibility) for the current entry.
`vinc::module` explicitly
depends on OSAL; its component install rules carry the new header/archive and the
existing Plugin helper carries the new entry. Static linking and ABI/CRT requirements
remain; RuntimeServices is fatal-only. The [stage 4 acceptance record](../osal/FD_SPAWN_VALIDATION.md#stage-4-acceptance)
owns the earlier source/moved-SDK results. Mac exit-repair evidence is in the
[current summary](../osal/MACOS_EXIT_VALIDATION.md#current-acceptance-status); newer Param entry-13 SDK acceptance remains separate.
該第一階段以 entry 11 接上共用協調器；Param RegisterOptions／重啟標記當時升為 entry 13，
現行入口版號依 [Module System 契約](../module_system/README.md#plugin-compatibility)，
中央與 SDK 消費端需一起重建，一般 Module 作者無須管理鎖。
來源與乾淨安裝式 SDK 的本輪驗收結果、環境及 Mac 待驗範圍統一見第四階段紀錄。

- 正式程式的標頭留在元件的 include，實作留在 src。測試 helper 不成為 SDK 的一部分。
- detail 可被編譯器看見，不代表外部 API 承諾；元件之間只依賴 README 指定的接線契約。
- CMake target 傳遞標頭／連結需求，不加入其他元件的 src include 路徑。
- 模板所需的內部定義可隨標頭提供；不為了目錄外觀改變模板或 runtime 行為。
- `apps/vinc` 組裝中央 main 與 Module catalog；`examples/module`、`examples/message_bus` 是應用範例。
- 根目錄的 [`vinc_messages`](../../../vinc_messages/README.md) 套件擁有 `messages/*.msg`；生成結果位於本次建置的 `generated/include/vinc_messages`。
  不同建置目錄各自生成，原始碼目錄不再保存生成的訊息標頭。
- ModuleManager 與 BaseModule hooks 已使用 common Result；整數狀態錯誤表已移除。
  Manager 使用明確 `create()`，Shell 以 reference 注入，沒有隱含 singleton。
- Context／pump 已接入 BaseModule；公開入口包含 `<vinc/module/context.hpp>`。模式與生命週期見 Module System README。
- Common RuntimeServices bridge 為框架內部接線，不加入 `vinc.hpp`；正式入口僅新增
  `common_error.hpp` 錯誤分類。Plugin／Host 綁定生命週期見 Common 與 Module System 文件。
  `add_module` 建立動態庫；正式 ModuleHost loader 與生命週期見 Module System。

<a id="元件接線契約"></a>

## Designated integration seams / 元件接線契約

- Runtime creates/receives/closes Bus clients through detail/runtime.hpp.
- Module Plugin initialization uses OSAL `detail/resource_coordinator.hpp` solely
  to borrow Host resource coordination; the [FD plan](../osal/FD_SPAWN_PLAN.md) owns lifetime restrictions.
- Manager submits requests/confirms exit/waits for reclamation through detail/bus_manager.hpp.
- Bus binds fixed storage through message/detail/framework_access.hpp.
  Context and the Python binding use `message_bus/detail/dispatch.hpp` to
  deliver a read loan and access its revocable field index.
- RingBuffer and native/state headers belong to owning implementations/tests, not general cross-component APIs.
- Central uses Shell detail initialization/creation, command reservation/catalog, Socket startup, and run loop. General SDK users do not own those services. SocketShell detail is for Shell/tests only.

- Module Runtime 透過 `vinc/message_bus/detail/runtime.hpp` 建立、接收與關閉 Message Bus Client。
- ModuleManager 透過 `vinc/message_bus/detail/bus_manager.hpp` 提交控制要求、通知已確認退出與等待回收。
- Message Bus 透過 `vinc/message/detail/framework_access.hpp` 綁定固定共享區與操作訊息映像。
  Context 和 Python 綁定透過 `vinc/message_bus/detail/dispatch.hpp` 交付借讀與存取可撤銷的欄位索引。
- RingBuffer／OSAL native/state 標頭供其所屬元件實作與測試使用，不作為其他元件的一般入口。
- 中央程式透過 `vinc/shell/detail/tcl_runtime.hpp` 與 `detail/shell.hpp`，依序完成
  Tcl 初始化、Manager／Shell 建立、命令保留與 catalog 登記、Socket 啟動及操作迴圈。
  這是中央框架的內部責任；一般 SDK 使用者不建立或管理這些服務。
  `detail/socket_shell.hpp` 僅供 Shell 實作與框架測試使用。生命週期見 Shell README。

<a id="驗證方式與限制"></a>

## Validation and limits / 驗證方式與限制

<a id="python-parent-case"></a>

**Python resource paths / Python 資源路徑。** Use one spelling per file and directory
in `SOURCES`. See the [App path contract](DEPLOYMENT.md#app-paths) and the checks on
[macOS](DEPLOYMENT_VALIDATION.md#unicode-macos) and
[Windows and Linux](DEPLOYMENT_VALIDATION.md#unicode-windows-linux).
每層目錄與檔名都要統一拼法。[原始案例](MACOS_ENTRY34_VALIDATION.md#case)已在三平台複驗。
U+1C89 與 U+1C8A 在受測 APFS 上指向同一項，在受測 NTFS 和 ext4 上則各自獨立。

**Original failure, Windows x64 Release (2026-12-27).** Running the
`sdk.installed_application` script with MSVC 19.51 and Ninja on a busy host
exceeded the 180 s build deadline before starting the App. The resumed
`PackageApp_deployment` step alone took 247.159 s. The former `DeployApplication.cmake`
started a copy process per file, including 841 Tcl library files. The new
[deployment measurements](DEPLOYMENT_VALIDATION.md) separate single-process
publication from compilation. The [next full fixture runs](../control_api/VALIDATION.md)
passed with the original per-command timeout (Debug 390.26 s and Release 424.54 s
for the complete test). Deployment time remains sensitive to concurrent work.

**原始失敗，Windows x64 Release（2026-12-27）。** 使用 MSVC 19.51 與 Ninja，在同時有
其他建置的主機執行 `sdk.installed_application` 腳本，建置超過 180 秒，尚未啟動 App。
續建時單是 `PackageApp_deployment` 就用掉 247.159 秒。部署腳本逐檔啟動複製程序，
光是 Tcl 函式庫就有 841 份檔案。[新版實測](DEPLOYMENT_VALIDATION.md)分開記錄編譯與
單一程序部署成本。[當時完整複驗](../control_api/VALIDATION.md)保留原本單一指令期限，
整項測試 Debug 390.26 秒、Release 424.54 秒通過。並行負載仍會影響量測結果。

- sdk_header_smoke compiles each public header first; public_boundary rejects leaked Shell/init declarations.
- sdk.consumer uses only vinc.hpp/SDK to launch/call/stop a real Module.
- sdk.external_consumer independently configures/builds/runs without manual component includes; checks messages/Modules, central auto Tcl/Socket, output paths/relocation/missing-resource rebuilds.
- The isolated Ribosome generation script has historical coverage but currently needs the fixes listed in [Ribosome TODO](../ribosome/README.md#待處理事項); it is not assumed valid just because older runs passed.

- `sdk_header_smoke`：每個整合入口列出的公開標頭各自作為第一個 include 編譯。
  `public_boundary.cpp` 另檢查便利入口不洩漏 Shell 控制類別及 Tcl 初始化宣告。
- `sdk.consumer`：只使用 vinc.hpp／SDK target，啟動實際 Module、呼叫命令並關閉。
- `sdk.external_consumer`：CTest 驅動 `tests/sdk_consumer` 的獨立配置、建置與執行，
  不手動加入 component include 路徑。驗證生成訊息、Module 啟停／命令，並實際啟動中央，
  確认 Tcl 腳本與 Socket Shell 自動啟動；包含自訂輸出目錄、搬移、缺少資源與重建補回。
- `tests/ribosome_generation.cmake`：曾用隔離副本驗證生成與復原，目前仍有 [Ribosome 待辦](../ribosome/README.md#待處理事項) 列出的過時假設，不能以歷史成功代表現在可直接執行。

Historical layout validation 2026-10-03, Windows x64/MSVC:

2026-10-03 元件目錄整理驗證（Windows x64／MSVC）：

- Full Debug/Release builds/final **26/26** each.
- Independent public-header and real SDK Module lifecycle/commands passed.
- Clean external CMake consumer/Module-entry target built and ran.
- Isolated generation cleanup/recovery/nested/full build passed then.
- 82 existing .cpp files had no implementation differences beyond includes; formal headers left src.
- Initial Debug mutex test timed out; isolated/final full runs passed with cause unconfirmed, retained in [Concurrency](../components/concurrency/README.md).

- Debug／Release 完整建置成功，最後一輪 CTest 各 **26／26** 通過。
- 公開標頭獨立編譯及 `sdk.consumer` 的實際 Module 啟停、命令呼叫通過。
- 獨立 CMake 消費端由乾淨目錄建置成功，主程式執行成功，Module entry target 建置成功。
- Ribosome 隔離副本的生成、失敗清理、復原、巢狀標頭與完整建置全部通過。
- 比對 82 個既有 `.cpp`，除 include 指令外沒有實作內容變更；正式 `.hpp` 已移出元件 src。
- 首輪 Debug 的跨程序鎖測試曾逾時，單獨重跑及最後兩組完整測試均通過。
  原因尚未確認，紀錄見 [Concurrency README](../components/concurrency/README.md)。

Current native platform results and their SDK coverage are recorded in the [platform reports](../../../README.md#validation-and-limits). Tcl requires single-config generators; configuration-separated paths do not establish overall multi-config support.

目前原生平台結果及 SDK 覆蓋範圍見[平台報告](../../../README.md#validation-and-limits)；
Tcl 整合目前仍要求單組態 generator，不能由生成路徑具組態區隔推論整體已支援多組態建置。

<a id="2026-10-04-測試可讀性收尾"></a>

### Test readability closeout (2026-10-04) / 2026-10-04 測試可讀性收尾

Consumer 3 s command/5 s shutdown values became named test constants, retaining order/exit codes. Windows MSVC 19.51.36257 full Debug/Release builds, SDK consumer and seven OSAL suites passed **8/8** each. No external-consumer rebuild/Linux/macOS run that round.

`tests/consumer.cpp` 的命令等待 3 秒與關閉等待 5 秒已改為 `command_timeout`／
`shutdown_timeout` 測試常數，數值、檢查順序及退出碼維持原樣。
Windows x64／MSVC 19.51.36257 的 Debug／Release 完整建置成功，`sdk.consumer`
兩種組態均通過；同輪七個 OSAL 套件亦全數通過，共各 **8/8**。
此輪未重新建置獨立消費端專案，也未執行 Linux／macOS 驗證。

<a id="error-domain-遷移"></a>

## Error-domain migration / Error domain 遷移

SDK/OSAL propagate vinc::errors; standalone Common text users link Common and errors explicitly, without reverse dependency. Umbrella includes OSAL errors; OutputHub includes its own enums. error_catalog.hpp can be included separately but is not part of the umbrella. Scope/standalone composition belongs to Common.

SDK 與 OSAL 會傳遞 `vinc::errors` 連結需求；直接使用 common 的獨立程式若需
`error_to_string()`，須同時連結 common 與查詢整合 target。common 不反向依賴查詢表。
正式入口包含新的 `<vinc/osal/error.hpp>`；OutputHub 主標頭會帶入自己的錯誤 enum。
錯誤表的共用建置契約 `<vinc/error_catalog.hpp>` 可單獨引用，不由便利 SDK 標頭帶入。
各元件的遷移範圍與獨立建置接線見 common README。

<a id="sdk-重審修正2026-10-06"></a>

## SDK review fixes (2026-10-06) / SDK 重審修正（2026-10-06）

- Shell control headers moved to detail; only settings/errors plus module contract-report types remain public. Automatic startup/order unchanged, no service-enable switches.
- Tcl deploy follows actual executable output or explicit destination; a build-only lock serializes shared destinations, without runtime locks/threads.
- Restored a Shell README previously overwritten by Storage material and reconciled error/path/isolation contracts.
- External SDK tests now cover default central services/deployment.

- Shell／SocketShell 控制標頭移到 detail；整合入口只保留設定與錯誤型別，補入
  `module/contract_report.hpp`。中央既有自動初始化與啟停順序維持，沒有新增服務開關。
- Tcl 部署預設使用 executable target 的實際目錄，保留明確目的地；建置期間的檔案鎖
  防止不同 target 同時複製到同一位置，不增加 runtime 執行緒或鎖。
- 恢復被 Message Storage 內容覆蓋的 Shell README，依現行錯誤、路徑及故障隔離契約核對。
- 獨立 SDK 消費端已納入 CTest，包含中央預設服務及 Tcl 部署回歸。

Windows x64/MSVC/Ninja evidence:

Windows x64／MSVC／Ninja 驗證：

- Full Debug/Release builds/public headers/public-boundary checks passed.
- External consumers passed (75.05 s/88.41 s), including source messages/commands/shutdown/automatic services, late spaced output paths/shared destinations/explicit deployment/relocation/missing-resource recovery.
- Seven Shell suites plus SDK/Module Shell/Bus Shell passed **10/10** (18.25 s/22.01 s), **11/11** with external consumer.
- No other full suites, upstream Tcl, Linux/macOS, or PuTTY GUI testing in that round.

- Debug／Release 完整建置與公開標頭獨立編譯成功，包含禁止暴露內部 Shell 啟動宣告的檢查。
- `sdk.external_consumer` 兩組均通過：Debug 75.05 秒、Release 88.41 秒。
  各自從獨立目錄配置與建置，實際測試生成訊息、Module 命令／關閉、中央 Tcl／Socket 自動啟動、
  父專案後設且含空白的輸出路徑、共用目的地、明確部署目錄、搬移及缺少資源後重建補回。
- 七個 `shell.*`、`sdk.consumer`、`module.shell`、`message_bus.shell`：
  Debug **10/10**（18.25 秒）、Release **10/10**（22.01 秒）通過；加上外部消費端，各 **11/11**。
- 本輪未執行其他元件的完整 CTest、Tcl 上游測試、Linux／macOS 或 PuTTY GUI 驗證。

<a id="待處理事項"></a>

## Outstanding issues / 待處理事項

- **vinc-pytools packaging / 工具封裝。** Windows 上使用 setuptools 82.0.1 查詢
  `0.3.2` 版號時成功，但收到 [`project.license` 表格格式](../../../tools/vinc-pytools/pyproject.toml)
  的棄用警告。改用 SPDX 字串前，須核對現行 setuptools 70.1 下限與 SDK 副本的離線安裝。

- **macOS installation / macOS 安裝。** [Data 卷掛載辨識與暫存鎖檔](DEPLOYMENT_VALIDATION.md#macos-followup)
  仍待追查。需分別核對原生掛載資訊與中斷後的交易歸屬。

- **Intermittent SDK fixture guards (2026-11-17):** During central receive-wakeup
  acceptance, the first Windows Debug consumer exceeded its 20-second guard and
  the relocated App exceeded its 35-second guard after UI status. Clean fixture
  retries passed with unchanged deadlines; Release and WSL also passed. Concurrent
  load is context, not an established cause. Preserve stage timings/stacks if this
  recurs before changing deadlines. Evidence and limits are maintained in the
  [acceptance report](../module_system/CONTROL_WAKEUP_VALIDATION.md).

  **SDK 測試偶發逾時待觀察：**Debug consumer 與搬移 App 首輪碰到原有限時，乾淨重跑
  通過；尚未定位原因，不能宣稱已修復。下次重現先補階段時間／堆疊，不直接放寬期限。

- **MSVC compile response files.** [#65](https://github.com/JayTDawgzone1994/open-vinc/issues/65)
  covers LINK. Forcing all Ninja response files also moved Unicode include
  paths into a `cl.exe` response and caused C1083 on Windows CP950. Track
  compiler encoding separately. See [build evidence](DEPLOYMENT_VALIDATION.md#msvc-link-utf8).

  **編譯回應檔。** 強制所有命令使用回應檔時，中文標頭路徑可在編譯階段觸發 C1083。
  後續需隔離驗證 `cl.exe` 的解碼行為，不能直接套用 LINK 的處理方式。

- **Python source paths on Windows.** CMake 3.21.0 stopped while configuring
  the Unicode source fixture in `sdk.python_module_registration`. CMake 4.3.2
  passed. Check the normalization and containment calls in `add_python_module`
  separately from the SDK install prefix. Preserve traversal and link rejection.

  **Python 來源路徑。** 原生 Windows CMake 3.21.0 在含中文的 Python 來源註冊時中止。
  [獨立對照](DEPLOYMENT_VALIDATION.md#msvc-link-utf8)也在 3.21.7 重現相關指令的中止。
  後續須保留來源目錄邊界、連結及別名檢查，另驗證正規化方式。此情境可先用已驗過的 4.3.2。

- **UI port isolation (2026-12-14).** The Windows Debug run also found
  `sdk.system_apps` and `sdk.multi_app` sharing 31411 with
  `sdk.installed_application`. If another App owns the listener, service readiness,
  Graph queries and custom preview can all fail. Keep the explicit default-value
  check. For HTTP flows, use a test-owned port, verify the listener before
  requests and retain the deliberate two-App collision in a separate test.
  See [Lazy Publisher stage 6](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6).
  In [Subscriber integration](../message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-5),
  SystemA itself failed to bind before the deliberate collision in Windows Debug.
  A standalone rerun passed with the same default port.

  **測試埠隔離。** 同一個預設埠曾影響三項 SDK 整合測試。應拆開預設值斷言、
  HTTP 流程與刻意撞埠情境，避免向無關程序發出請求。Subscriber 整合首輪的
  Windows Debug 在第一個 App 即綁定失敗，未取得當時監聽者身分。原埠單獨重跑通過。
  [macOS 交錯執行](MACOS_ENTRY34_VALIDATION.md#observations)也曾在五種情境看到綁定失敗，
  分開重跑 15/15 通過，跨組態隔離仍待處理。
  [Windows 另一次首敗](DEPLOYMENT_VALIDATION.md#msvc-link-utf8)顯示
  `sdk.installed_python` 的 `verify_app()` 也會計入 UI 關機訊息中的 PID。
  後續應分別比對 `CENTRAL_PID`、`NATIVE_PID`、`PYTHON_PID`，維持三者必須相異的要求。

- **Installed application UI test isolation (2026-11-06).**
  `tests/installed_application/startup.tcl` originally queried port 31411. During RPC
  stage-4 Windows Release acceptance, the plain App reported UI BindFailed and
  HTTP 401 while Bus/Recorder and orderly shutdown succeeded. A listener with PID
  24176 was observed, but it exited before process identity could be obtained;
  its ownership is unknown. Do not attribute this to RPC or claim a confirmed
  external process. Preserve the failure and retry evidence in the
  [RPC acceptance record](../rpc/README.md#integration-acceptance).
  [App recovery acceptance](../module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-4)
  also recorded a Windows Debug bind failure and HTTP 400. The listener was unidentified.

  The [relocation test](DEPLOYMENT_VALIDATION.md#msvc-link-utf8) now selects a
  loopback port per launch when given the test interpreter. It checks the actual
  UI status, default 31411 and custom preview. Another process can still claim
  the port between selection and bind.

  **安裝式 App UI 測試隔離。** 早期 Release 出現 BindFailed／401，當時無法確認監聽者。
  搬移測試有提供測試直譯器時，現在逐次選埠，核對 UI 狀態、預設值 31411 和自訂預覽。
  選埠到綁定之間仍有競爭空窗。其他共用預設埠的測試仍需分開處理。

- See the [Windows toolchain evaluation](WINDOWS_TOOLCHAIN.md) for the isolated
  historical 19.42/19.44 results and Runtime-floor diagnosis. Python now uses the
  [static SDK closure](INSTALL.md#static-python-sdk-validation) on MSVC; native C++
  retains its dynamic CRT contract. Native MSVC
  now requires 19.44 or newer; see the [Common policy](../common/README.md#build-toolchain-policy).
  Exact installed-SDK compiler/ABI matching remains the
  current contract; cross-toolchain or cross-patch relaxation is not approved
  by successful same-toolchain builds.
  Windows 舊工具鏈與 Runtime 門檻歷史診斷見上述評估；Python 已改用上述靜態庫，
  原生 C++ 動態 CRT 契約不變。原生 MSVC 最低為 19.44，可使用較新版；
  預編譯 SDK 的編譯器／ABI 比對仍維持原契約，不把同工具鏈成功擴張成混用版本保證。
- Multi-App acceptance is recorded in the [plan](../../../apps/vinc/MULTI_APP_VALIDATION.md#stage-4-acceptance).
  The later Python Runtime policy has its own
  [integration acceptance](INSTALL.md#runtime-final-acceptance), including
  installed multi-App/System Module checks and an explicit native macOS handoff.
  後續 Python Runtime 政策的整合驗收另見上述紀錄，包含安裝式多 App／System Module
  與當時列出的 macOS 待驗證範圍；後續 Mac 實測見下方連結。
  Linux installed composition, Windows Debug/Release complete multi-App retries,
  and both platforms' Runtime regressions passed. The Windows port-8080 conflict
  was resolved through an authorized preview pause and restoration. Subsequent
  [native Mac acceptance](../osal/MACOS_EXIT_VALIDATION.md#current-acceptance-status)
  includes source/moved multi-App and clean installed-SDK evidence. Interactive
  editor coverage remains pending; do not expand these results beyond their recorded scope.
  多 App 驗收見計畫：Linux 安裝式組裝、Windows Debug／Release 完整多 App 重驗及兩平台
  Runtime 回歸通過；已經授權暫停並恢復網站，解除 8080 衝突。Mac 來源／搬移多 App
  與乾淨 SDK 後續已有上述原生證據；編輯器互動驗證仍待補，不改寫既有歷史結果。
- Reproduced Windows Tcl build-root spaces break unquoted upstream rules/mkdir even with relative-path attempts. No upstream patches; a build-location strategy needs separate design. Spaced deployment/output paths are distinct and tested. See [Tcl issues](../../../library/tcl/README.md#待處理事項).
- Source add_subdirectory remains supported. [Installed SDK](INSTALL.md) provides C++ app composition and optional consumer-built Python bindings; multi-config support remains pending. Platform evidence is scoped separately.
- The 2026-11-02 WSL `/mnt/d` run exceeded `installed_consumer.cmake`'s default
  90-second command limit while copying Tcl resources. A manual rerun with the
  explicit 600-second test limit passed; the default CTest timeout is unchanged.
  Prefer native filesystem validation or explicitly record raised limits; see
  [SDK validation](INSTALL.md#static-python-sdk-validation). This is a validation
  environment limit, not evidence of a framework lifecycle defect.
  本輪 WSL `/mnt/d` 複製 Tcl 資源超過測試預設 90 秒，明確提高至 600 秒後完整通過。
  預設 CTest 期限未變；後續宜使用原生檔案系統，或記錄調高的測試期限。
  這是驗證環境限制，並非框架生命週期錯誤的證據。

- **已重現：Windows Tcl 建置根目錄含空白時，NMAKE 失敗。** 上游 `rules.vc` 的
  inference rules 使用無引號來源／輸出路徑；改用相對路徑後，仍在上游絕對路徑 mkdir
  步驟失敗。本輪保留既有建置方式，不修改上游；後續須另討論建置位置策略。
  執行檔輸出與部署目錄含空白是不同情境，已加入本輪回歸。
  證據及平台限制見 [Tcl 待處理事項](../../../library/tcl/README.md#待處理事項)。
- 原始碼套件以 add_subdirectory 整合；[安裝式 SDK](INSTALL.md) 已提供 C++ 應用及 Python 綁定組裝，單組態以外的建置
  仍待完成。Windows／WSL 與後續 macOS 安裝式 SDK 驗證見上述文件，範圍依各輪紀錄。

<a id="plugin-連結集合2026-10-06"></a>

## Plugin link closure (2026-10-06) / Plugin 連結集合（2026-10-06）

The helper sets VINC_MODULE_PLUGIN. SDK retains convenience headers but excludes central Manager/Shell/OutputHub/BusManager/Control Service implementations for Plugins. Ordinary executables retain the full closure. Visibility does not permit Plugin-owned central services. Owning targets supply headers without cross-component src includes.

Module helper 設定 `VINC_MODULE_PLUGIN` target property。`vinc::sdk` 對此 consumer 提供相同
便利標頭，但排除中央 Manager、Shell、OutputHub、BusManager 與 Control Service 的實作。
一般 executable consumer 保留原本完整連結集合；Plugin 只能使用 Module 端 API，不能因
標頭可見就自行建立中央服務。public header 位置由所屬 target 提供，不引用其他元件 src。

MODULE libraries produce Windows DLLs without standalone main. Match Host toolchain/stdlib/config/layout/CRT, without prebuilt cross-version ABI promises. App owns the sole production entry and launches itself for native Modules; no module_entry/module_host target remains. Legacy source-shell catalogs retain absolute Plugin paths; source/installed vinc_add_app catalogs use relative deployed paths; see the [entry contract](../../../apps/vinc/SINGLE_EXECUTABLE.md).

正式 helper 使用 CMake MODULE library；Windows 產出 DLL，不提供獨立 main。
Plugin 與 Host 需相同工具鏈、標準庫、組態、布局及 CRT；不承諾預編譯 Plugin 跨版本 ABI。
正式唯一入口由 App 維護，啟動原生 Module 時再次執行自己；不再提供 module_entry／module_host target。
舊來源 shell 的 catalog 仍使用 Plugin 絕對路徑；來源／安裝式 `vinc_add_app` 改用相對部署路徑，見[入口契約](../../../apps/vinc/SINGLE_EXECUTABLE.md)。

Current single-entry validation is recorded in that plan, separately from the
historical Plugin migration below. Installed Python integration checks the native
peer's App image and three distinct central/native/Python PIDs in addition to its
existing Bus/RPC/Param and wrong-ABI isolation checks.

本次單一入口的驗證記錄於上述計畫，與下方歷史 Plugin 遷移分開。安裝式 Python 整合
除既有 Bus／RPC／Param 與錯誤 ABI 隔離，亦檢查原生 peer 的 App 路徑及中央／原生／
Python 三個不同 PID。

Historical Plugin migration: Windows Debug/Release full builds/suites **55/55**, including Plugin-delivered SDK/external consumers/headers. Link closures excluded central/Session implementations. No Linux/macOS verification.

Plugin 遷移整合：Windows Debug／Release 完整建置與全套 CTest 各 55/55 通過，
包含以 Plugin 交付的 sdk.consumer／sdk.external_consumer 與公開標頭 smoke。
實際 SDK Plugin link closure 不含中央服務與 Control Session 實作；Linux／macOS 未驗證。

<a id="本機外部-sdk-增量建置疑慮2026-10-06"></a>

### External SDK incremental-build investigation (2026-10-06) / 本機外部 SDK 增量建置疑慮（2026-10-06）

A consumer retained an old start_module main.cpp.obj, causing LNK2019. Its rules.ninja showIncludes prefix was garbled while main build used localized Chinese. Encoding mismatch prevented Ninja header dependencies. Clean removed that stale object and both full suites passed 56/56, but was not a tracking fix. Minimal fresh/direct/`VSLANG=1033`/nested-cmake reproductions still reported no work and 0 dependencies after header edits; only 1028 language resources existed, so VSLANG did not produce English. A diagnostic-only corrected generated prefix plus one rebuild restored dependencies/incremental behavior. Even freshly cleaned fixtures still had 0 deps before correction: clean alone was insufficient.

Module 除錯支援驗證中，外部 consumer 曾沿用舊 `start_module` 簽章的 main.cpp.obj，
造成 LNK2019。該 object 早於本輪標頭修改；fixture 的 CMake rules.ninja 中
`msvc_deps_prefix` 為亂碼，而主要建置目錄為「注意: 包含檔案:」。
**已確認：MSVC 本地化 showIncludes 的實際輸出與 CMake 生成的前綴編碼不符，
導致 Ninja 沒有記錄標頭相依。**
本輪清理該測試 fixture 的建置產物後，Debug／Release 外部 consumer 完整重建與測試均通過；
兩種組態全套各 56/56。這不等於修復增量相依追蹤。
同日以獨立最小專案重現：全新配置後只修改標頭，Ninja 回報 no work to do，
執行檔仍回傳舊值，`ninja -t deps` 顯示 0 個相依。直接配置、設定 VSLANG=1033，
以及模擬 fixture 的巢狀 cmake -P 配置均重現。本機 MSVC 只安裝 1028 語系資源，
VSLANG=1033 下實際輸出仍為繁體中文；不能假設設定該變數就能取得英文輸出。
隔離測試只修正生成 rules.ninja 的前綴，並重編 object 以重建相依記錄後，
Ninja 正確記錄標頭，後續只修改標頭也會重編。此為診斷對照，尚未修改正式建置設定。
既有外部 Debug consumer 在 clean 後重建的 main.cpp.obj 亦仍為 0 個標頭相依，
因此 clean 只消除當次舊產物，連全新配置也不能保證排除此問題。

The planned encoding-consistency fix/header-only regression was completed below without compatibility overloads or hand-edited generated files. Original logs: build/debug-support-debug-tests.log; local probe results/contrasts under build/sdk-incremental-probe.

當時規劃修正配置與編譯的輸出語系／編碼一致性，並增加只改公開標頭的 consumer 增量測試；
修復結果見下一節，未使用相容 overload 或手改生成檔。
原始失敗紀錄見 build/debug-support-debug-tests.log；最小重現與對照紀錄見
build/sdk-incremental-probe/results.json、correct-prefix-results.json（本機診斷產物，未納入版本控制）。

<a id="msvcninja-增量建置修復2026-10-06"></a>

### MSVC/Ninja incremental-build fix (2026-10-06) / MSVC／Ninja 增量建置修復（2026-10-06）

Common VincMsvcDependencies.cmake re-probes localized showIncludes as UTF-8 at configure completion, validates a Unicode header, then sets the top-level Ninja prefix. Covers main/Common/OSAL/external source consumers without English language packs or editing rules.ninja. Unverified encoding fails configure with CMakeFiles/VincShowIncludes/output.log, rather than silently omitting dependencies. Use UTF-8 Windows MSVC/Ninja environments; other compilers/generators unchanged.

上述已確認問題已修正。Common 的 `cmake/VincMsvcDependencies.cmake` 在每次配置結束前
重新偵測 MSVC `/showIncludes` 前綴，以 UTF-8 解碼並用已知的 Unicode 標頭名稱驗證，
再於頂層目錄設定 Ninja 使用的前綴。這同時涵蓋主專案、Common／OSAL 獨立建置與
`add_subdirectory` 的外部 SDK 消費端；不依賴英文語系包、不修改生成的 rules.ninja。
偵測無法確認編碼時明確中止配置並提供 `CMakeFiles/VincShowIncludes/output.log`，
避免再次生成會默默漏編的設定；Windows MSVC／Ninja 請使用 UTF-8 開發者環境。
此接線只套用 Windows MSVC／Ninja，其他編譯器與 generator 不變。

The root build wrapper now supplies an isolated UTF-8 console for Windows build
and install steps, including callers using CP950. Direct CMake callers still own
their console setup. See [native console validation](../../../tools/README.md#native-console-encoding-follow-up-2026-10-31--原生-console-編碼補驗).

根目錄建置腳本已為 Windows 建置／安裝步驟提供獨立 UTF-8 console，支援從 CP950 呼叫；
直接使用 CMake 時仍須自行準備終端環境。本輪補驗及前輪覆蓋缺口見上述紀錄。

**Affected existing builds need reconfigure then one clean rebuild.** Prefix correction cannot reconstruct missing object dependencies. After that, incremental builds work; both local external fixtures were rebuilt.

**既有受影響目錄需先重新配置，再做一次 clean rebuild。** 前綴修正不會補回既有 object
已遺失的標頭相依；完成一次重建後即可正常增量建置。本機兩份外部 SDK fixture 已完成此步驟。

The real external-consumer regression runs a value 1 program, edits only a build-local header, rebuilds incrementally, and requires value 2. Repository public headers stay untouched; successful exit/no-work alone does not pass.

`sdk.external_consumer` 新增真正的增量回歸：先執行 SDK consumer 的測試程式確認值為 1，
只改建置目錄內的標頭，增量建置後必須得到 2。過程不修改儲存庫公開標頭；
只得到成功的建置退出碼或 no work to do 不算通過。

Recorded Windows x64/MSVC 19.51.36257/CMake 4.3.2/Ninja 1.13.2, Traditional Chinese locale:

Windows x64／MSVC 19.51.36257、CMake 4.3.2、Ninja 1.13.2，繁體中文語系驗證：

- Both external SDK/incremental/Module/central deployment suites passed **1/1**; main.cpp.obj dependencies increased 0→47 including Manager header.
- Both main SDK header builds/consumer **1/1** passed.
- Common causes/capacity/catalog positive-negative suites **3/3**; with SDK, related **5/5** each.
- Fresh direct/`VSLANG=1033`/nested configurations rebuild header-only edits correctly; configure corrects an intentionally wrong prefix.
- No full-framework rerun, Linux/macOS, other Windows languages/toolchains in that round.

- Debug／Release 外部 SDK 建置、增量回歸、Module 啟停與中央部署皆通過（各 1/1）。
  main.cpp.obj 由 0 個標頭相依恢復為 47 個，包含 module_manager.hpp。
- Debug／Release 主專案 SDK 公開標頭獨立編譯成功，sdk.consumer 各 1/1 通過。
- Common 的原因鏈、獨立容量配置及 catalog 正反例測試，Debug／Release 各 3/3 通過；
  加上上述兩項 SDK 測試，本輪相關 CTest 兩組各 5/5。
- 全新最小建置目錄的直接配置、VSLANG=1033、巢狀 cmake -P 三種情境均能在
  只改標頭後重編並取得新值；刻意留下錯誤前綴也會由配置收尾修正。
- 本輪未重跑完整框架 CTest，未驗證 Linux／macOS、其他 Windows 語系或工具鏈版本。

Local logs: build/msvc-deps-*-external.log, *-sdk-build.log, *-common.log, and build/sdk-incremental-probe/fixed/results.json.

本機紀錄：build/msvc-deps-*-external.log、build/msvc-deps-*-sdk-build.log、
build/msvc-deps-*-common.log，
以及 build/sdk-incremental-probe/fixed/results.json。

<a id="中央名稱與-host-私有鎖"></a>

## Central identity and private Host locks / 中央名稱與 Host 私有鎖

INSTANCE_NAME selects central identity; conflicting names fail Manager::create. Private ContextLockAccess gets Host leases and is absent from umbrella/public methods. Host owns Guards/lifetime, not a second Plugin lock service. Current versions follow [Module System](../module_system/README.md); matched rebuilds are required; old Param/Log-stage entry 5/v10 is historical. See [Instance](../module_system/INSTANCE.md).

App 建構器指定 `INSTANCE_NAME`；同名占用會由 Manager::create 回報錯誤。
框架私有 `ContextLockAccess` 經 Host 取得 lease，未加入 SDK 總標頭或公開 Context 方法。
Concurrency Guard 的操作／析構留在 Host；Plugin 不因此擁有另一份框架鎖管理服務。
目前版本依 [Module System](../module_system/README.md)，需完整重新建置；先前 Param／Log 階段的 entry 5／v10 為歷史值。
名稱、依賴及清理契約見 [Module System INSTANCE.md](../module_system/INSTANCE.md)。

<a id="param-接線2026-10-08"></a>

## Param integration (2026-10-08) / Param 接線（2026-10-08）

Umbrella includes Param facade/types/errors, used through inherited context.param. Plugins link only facade/codecs; Host owns one ModuleParams bridge, central ParamManager/TOML. [Param](../param/README.md) owns persistence/permissions/pump contracts. Existing config/listener settings are not automatically migrated.

整合入口提供 `<vinc/param/params.hpp>`、`types.hpp` 與 `error.hpp`。Module 從繼承的
`context.param` 使用，不自行建立服務。Plugin 只連結 facade／codec；Host 擁有唯一
ModuleParams 控制接線，中央擁有 ParamManager 與 TOML。
資料位置、保存／權限／pump 契約見 [Param README](../param/README.md)。
既有 config／Socket Shell 設定未自動遷移至 Param。

Installed C++/Python Param acceptance and the native macOS checklist are maintained
in the [Param stage 4 record](../param/README.md#param-redesign-stage-four).
安裝式 C++／Python Param 驗收與 Mac 原生待驗清單統一維護於上述第四階段紀錄。

<a id="log-api2026-10-08"></a>

## Log API（2026-10-08） / Log 介面（2026-10-08）

File output settings are now selected by the framework entry through
[three Log Params](../log/FILE_PARAMS.md). The installed App uses the same
load-before-open and restart contracts as a source-built App. Rebuild consumers
for the added `FileOptions::enabled` member; Log's wire protocol is unchanged.

框架入口以三項 Log Param 決定寫檔；安裝式 App 與來源版共用先載入、再開檔及重啟契約。
FileOptions 新增 enabled，使用端須重建；Log 傳輸協定未更動。驗收統一記於上述文件。

Umbrella includes Log/context.log and fmt, not spdlog headers/definitions. Plugins gain no Log Host/Manager/Control ownership. The original Log stage used entry 5/v10; current versions follow [Module System](../module_system/README.md). See [Log](../log/README.md).

vinc/vinc.hpp 包含 Log；Module 透過繼承的 context.log 使用。SDK target 帶入 fmt，
不洩漏 spdlog headers／definitions；Plugin 不取得 Log Host／Manager 或 control service。
Log 初次接線時為 entry 5／v10，目前版本依 [Module System](../module_system/README.md)，須匹配重建。見 [Log](../log/README.md)。

<a id="雙時間與-utc2026-10-13"></a>

## Dual time and UTC (2026-10-13) / 雙時間與 UTC（2026-10-13）

Umbrella time.hpp exposes unix_nanoseconds/format_utc; see [Common](../common/README.md#unsigned-unix-time-and-utc-formatting-2026-10-13). BaseMessage dual-time changes require rebuilding central/Host/Plugin/SDK/Python together. Current versions follow [Module System](../module_system/README.md); payload/hash unchanged.

`<vinc/vinc.hpp>` 已包含 `<vinc/time.hpp>`，可使用 `vinc::unix_nanoseconds()` 與
`vinc::format_utc(uint64_t)`；API 契約見 [Common](../common/README.md#unsigned-unix-time-and-utc-formatting-2026-10-13)。
BaseMessage 的 Unix／單調發布時間變更需中央、Host、Plugin／SDK 使用端與 Python 擴充一起重建。
目前版本依 [Module System](../module_system/README.md)；payload 映像与訊息 schema hash 不變。

<a id="rpc-sdk2026-10-14"></a>

## RPC SDK（2026-10-14） / RPC 介面（2026-10-14）

SDK/umbrella provide RpcClient, RpcMessages, RPC types/errors and Context templates. Users register/call via inherited Context, not self-created central services. rpc is Plugin facade/image transport; rpc_host/rpc_manager are internal. The original entry 8/bootstrap v13 integration has been superseded by [the current Host ABI](../module_system/README.md#plugin-compatibility). rebuild all connected C++. See [RPC](../rpc/README.md) and [example](../../../examples/rpc/README.md).

vinc::sdk 與 vinc/vinc.hpp 提供 RPC 的型別、錯誤及 Context 模板 API。
一般使用端以繼承的 Context register_rpc／rpc_client／call_rpc 使用，不能自行建立中央服務。
vinc::rpc 是 Plugin facade／映像讀寫 target；vinc::rpc_host 與 vinc::rpc_manager 僅供框架接線。
原始 entry 8／bootstrap v13 接線已由[現行版本](../module_system/README.md#plugin-compatibility)取代，需重建所有相連 C++ 元件。
完整契約見 [RPC](../rpc/README.md)，範例見 [examples/rpc](../../../examples/rpc/README.md)。

Fresh SDK results for the synchronous/reusable API and custom-message C++/Python consumers
are recorded in [RPC integration acceptance](../rpc/README.md#integration-acceptance).
新版同步／可重複 Client 的乾淨 SDK、自訂訊息、跨語言與搬移驗收統一維護於上述紀錄。

### Notification integration rebuild / 通知整合重建

The notification stage introduced Host/Plugin entry 10/bootstrap v16; current versions follow [Module System](../module_system/README.md). Changes require rebuilding connected SDK consumers, Plugins and Python native adapters with the central/Host. Public pumpOnce syntax/semantics stay unchanged; pumpLoop uses the Host-owned notification receiver plus the existing fallback. ModuleInfo now carries notification diagnostics. See [Pump wakeup](../module_system/PUMP_WAKEUP.md) for ownership, protocol versions, recovery and validation.

通知接入當時為 entry 10／bootstrap v16，目前版本依 Module System；所有相連產物須一起重建。pumpOnce 不變，pumpLoop 使用 Host 的通知與備援等待；ModuleInfo 加入通知診斷。完整契約見上述連結。

<a id="system-module-validation"></a>

### System Module integration validation / System Module 接線驗證

`tests/system_apps.py` is the C++-only installed-SDK acceptance path. It builds
two Apps with `find_package(vinc)`, installs and moves both packages, then checks
same-name exclusion, independent Shell/Recorder processes, an actual HTTP port
conflict, automatic recovery after the configured start-limit window, and
recording/shutdown isolation. Python runs the test harness only; neither App
enables the Python Module capability. CTest exposes it as `sdk.system_apps` for
Ninja SDK builds with testing, UI and a Python interpreter available.

`tests/system_apps.py` 是純 C++ 安裝式 SDK 驗收：透過 `find_package(vinc)` 建置兩個
App，安裝並搬移後測試同名排他、獨立 Shell／Recorder、真實 HTTP port 衝突、限流
時間窗後自動恢復，以及錄製與關閉隔離。Python 只執行測試腳本，兩個 App 均不啟用
Python Module。啟用測試與 UI 且有 Python interpreter 的 Ninja SDK 建置會登記
`sdk.system_apps`。

Windows Release acceptance passed for two installed-and-moved C++ Apps; see the
[stage 3 evidence and platform limits](../module_system/README.md#system-module-stage3).
The compatible-Python follow-up and the historical dynamic-CRT limitation are recorded below.

Windows Release 的兩個安裝並搬移 C++ App 已通過驗收；證據與平台限制見上述第三階段
紀錄。下文分別記錄相容 Python 的補驗，以及先前動態 CRT 建置的 Runtime 限制。

2026-11-01, Windows x64 / MSVC 19.51.36257 Release: an installed SDK built the
C++ `First` App, installed it with `VincApp_First`, moved the package, and passed
`apps/vinc/tests/system_services.py`. Official UI/Recorder registration, command
visibility/protection, crash recovery and whole-framework shutdown passed.
Full behavior and source Debug/Release evidence belong to the
[Module System README](../module_system/README.md#system-modules).

2026-11-01，Windows x64／MSVC 19.51.36257 Release：安裝式 SDK 建立 C++ First App，
以 `VincApp_First` 安裝並搬移後通過 System 服務測試；官方登記、命令顯示／保護、crash
恢復與框架關閉均通過。完整契約及來源版 Debug／Release 證據見上述文件。

**Earlier blocked validation (environment):** `tests/multi_app.py` built First,
Second and Third, then stopped at Second's Python Module startup. The local
CPython 3.13 executable loaded its bundled VCRUNTIME140 14.42.34438.0; that dynamic
SDK required at least 14.51.36244.0. `python/vinc/_windows_runtime.py` correctly
raised ImportError before loading native code. This run did not reach the later
multi-App concurrency and failure-injection checks. Compatible-environment
acceptance subsequently passed as recorded below. This restriction applies to that
dynamic-CRT package, not the current static binding. Linux/macOS were not verified
in that run.
Evidence: `build/system-stage2-sdk-multi.log` and
`build/system-stage2-installed-services.log` (local build artifacts).

**先前被擋住的驗證（環境限制）：**多 App 測試建好三個 App 後，在 Second 的 Python Module
因上述 Runtime 版本不符而中止；guard 正確先回 ImportError，尚未執行後續多 App 並行與
故障注入案例。相容 Python Runtime 的後續補驗見下文；此限制屬於當時的動態 CRT 套件，
不代表目前靜態綁定仍有相同限制。當時未放寬 guard 或替換使用者 DLL。
該次未驗證 Linux／macOS，原始紀錄位於上述本機建置目錄。

**Follow-up (2026-11-01):** Windows MSVC 19.44.35229 Release with isolated
CPython 3.13.12 / compatible 14.51 Runtime passed `sdk.multi_app` (418.28 s),
including the later coexistence and failure cases, and `sdk.system_apps`
(204.14 s). The user's original Python still failed that dynamic Runtime guard;
this resolved the missing compatible-environment acceptance, not that deployment
restriction. See the [toolchain report](WINDOWS_TOOLCHAIN.md) for exact scope.

**後續補驗（2026-11-01）：**19.44 Release 配合隔離的相容 Python／Runtime，完整
`sdk.multi_app` 與 `sdk.system_apps` 通過，補到後續並行與故障案例。原始 Python 安裝當時仍
被動態 CRT 防護拒絕；解決的是相容環境的驗證缺口，不是放寬部署限制。完整範圍見上述報告。

## macOS entry-19 乾淨 SDK／部署補驗（2026-11-11）

Debug／Release 均使用全新 SDK-only producer，製作時不編譯 Python binding／App，
再完成外部 C++／Python／App、Recorder／Publisher、多 App、搬移部署、公開標頭與輸出目錄驗收。
[第三階段主報告](MACOS_SDK_DEPLOYMENT_VALIDATION.md)統一維護方法、實際結果、證據與限制；
來源 Python／GIL 由[第二階段](../module_system/MACOS_SOURCE_FUNCTIONAL_VALIDATION.md)維護。
上方歷史輪次的 Mac 待驗敘述由這些後續證據取代，不回溯擴大舊版的驗收範圍。
本輪不做 benchmark，固定 HTTP 埠的測試隔離提案仍未實作。

2026-12-16 的原生回歸與搬移 App 證據只涵蓋 [Plugin entry 30／Bus v10](MACOS_ENTRY30_VALIDATION.md)。
2026-12-21 的 [Plugin entry 31／Bus v11 原生回歸](MACOS_ENTRY31_VALIDATION.md)
包含 Host、Plugin、搬移 SDK、Python 選擇與[跨 App 探索](../network/VALIDATION.md#macos-discovery)。
