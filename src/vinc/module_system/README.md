<a id="module-system"></a>

# Module System / 模組系統

**Central control wakeup integrated (2026-11-17):** ModuleManager now binds its
single supervisor to ReceiveWake. Bounded fair passes continue runnable backlogs;
RPC downstream saturation waits for the absolute supervision fallback. See the
[central control wakeup contract](CONTROL_WAKEUP.md) and [stage-four acceptance](CONTROL_WAKEUP_VALIDATION.md) for Windows/WSL integration and matched costs. See [macOS follow-up](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md) for native CTest, clean SDK and cost results.
**中央已接線：** 收件、管理及停止共用可靠等待；每 Module 每輪最多 16 幀，RPC deferred
依 20 ms 補查，滿載不自行忙迴圈。Windows／WSL 驗收及後續 Mac 原生結果各見上述報告。

**Acceptance correction / 驗收更正：** The original WSL Debug run included empty
test executables and is not valid full-suite evidence. Rebuilding the affected
artifacts and rerunning passed 70/70; artifact corruption remains unexplained.
原始紀錄保留，補驗結果與產物完整性待辦見
[PR #35 correction / 重審更正](CONTROL_WAKEUP_VALIDATION.md#pr35-review-correction)。

App packages group native Plugins under `runtime/modules/native/<ModuleType>/`
and selected Python Modules under `runtime/modules/python/<ModuleType>/`.
Python-enabled Apps also discover local Modules in `extensions/python/` after
registering the bundled types. See the
[Python deployment contract](python/README.md#declaring-and-selecting-modules--宣告與選擇-module).

App 在 `runtime/modules/native` 與 `runtime/modules/python` 為選入的 ModuleType 各建一個目錄。
啟用 Python 時，中央先登記受管型別，再掃描 `extensions/python/` 內的手動擴充。
完整入口與部署契約見上述文件。

Host notification ownership, Bus routes, notification-driven pumpLoop, bounded recovery and
Module notification diagnostics are implemented. `pumpOnce()` remains caller-driven. Failure to
prepare the required OS notification rejects only the affected Module. Production uses batched scans.
Only dedicated test Plugins request notification coalescing. Both modes retain the 10 ms fallback. See the [pump wakeup contract](PUMP_WAKEUP.md) for policies and validation.
<a id="plugin-compatibility"></a>

**Plugin entry 35** covers the new [Topic visibility fields](../message_bus/README.md#topic-browsing) in TopicQuery and ConnectionCursor. Rebuild the Host and all Plugins together. Bootstrap v18 and Module query v3 retain [Module Health](MODULE_HEALTH.md) and notification diagnostics.

Entry 33 and bootstrap v17 introduced [command replies and descriptions](#command-replies). Entry 32 and Bus v12 added [dedicated read loans and bounded reader waits](../message_bus/DEDICATED_TOPICS.md).
Entry 31 and Bus v11 introduced the [remote Topic](../VINC_TO_VINC.md)
client changes. Entry 30 and Bus v10 added the
[shared notification flag](PUMP_READINESS.md#coalescing).
Whenever Host and Plugin code both access a C++ object, changing its layout requires a new
entry version, even for private state or when the entry table size stays the same.
Rebuild and deploy the App (including Host), native Plugins and native bindings from the same SDK.
The Host rejects a mismatched entry with `IncompatiblePlugin` before calling the Plugin's
initialization or factory functions. Other Modules continue running.
Entry 19 adds Context-owned cross-image drain synchronization to the entry-18
C++ Topic workers; see [parallel pump evidence and remaining work](PARALLEL_PUMP.md).
Entry 17 exposes deadline-aware Manual waiting through Context; see [Manual wait](PUMP_WAKEUP.md#manual-wait-api-2026-11-09--manual-等待介面).
Entry 16 adds revocable async-client ownership to the entry-15 synchronous RPC wiring; see the
[RPC contract](../rpc/README.md#synchronous-calls). Entry 14 covered optional Publisher capacities. Module System owns the
[Publisher-default consumer](../message_bus/PUBLISHER_DEFAULTS.md); Bus does not depend on Param.

已接通通知資源、Bus 路由、pumpLoop 喚醒、故障恢復與診斷；pumpOnce 行為不變。
必要的 OS 通知準備失敗只拒絕該 Module 啟動。正式版維持分批掃描，僅指定測試 Plugin 申請合併旗標。
運行中的通知故障保留 10 ms 補查。[驗收與限制](PUMP_READINESS_VALIDATION.md#coalescing)。
**Plugin entry 35** 對應 TopicQuery 與 ConnectionCursor 的顯示模式欄位。Host 與 Plugin 需一起重建。Bootstrap v18、Module 查詢 v3 及[業務健康回報](MODULE_HEALTH.md)維持原契約。

Entry 33 與 bootstrap v17 新增[命令回覆與描述](#command-replies)。Entry 32 與 Bus v12 加入[專線借讀及 Publisher 等待期限](../message_bus/DEDICATED_TOPICS.md)。
Entry 31 與 Bus v11 對應跨 App 訂閱的 Client 變更。
Entry 30 與 Bus v10 增加[共享通知旗標](PUMP_READINESS.md#coalescing)。
Host 和 Plugin 共同存取的 C++ 物件只要改變布局，
即使是私有資料或入口表大小不變，也必須更新入口版號。請用同版 SDK 一起重建、部署 App（含 Host）、
原生 Plugin 與原生擴充。入口版號不符時，Host 會在呼叫初始化及建立函式前回報 `IncompatiblePlugin`，
其他 Module 繼續運作。
Entry 19 在 entry 18 的 Topic worker 布局加入 Context 持有的跨 image 收尾同步，見上述契約。
Entry 17 加入 Context 的帶期限 Manual 等待入口，完整契約見上述 Manual 等待連結。
Entry 16 加入可撤銷的非同步 Client 所有權，延續 Entry 15 同步 RPC／pump 防護；Entry 14 的可省略 Publisher 容量維持；Module System 持有上述參數消費端，Bus 不依賴 Param。
先前 Entry 13 加入 RegisterOptions／重啟標記的拒絕邊界；目前仍保留該限制，參見 [Param 契約](../param/README.md#restart-hints)。

**Stages 1–2 implemented:** the [OSAL FD/spawn repair plan](../osal/FD_SPAWN_PLAN.md)
records Host/Plugin coordination ownership, entry 11 initialization, rejection without
unsafe unload, POSIX FD acquisition/spawn wiring, and Windows/WSL evidence.
RuntimeServices remains fatal-only. Subsequent [native macOS acceptance and investigation](../osal/MACOS_FD_VALIDATION.md)
record passing App/Plugin/SDK suites and the original exit-observation gap. The subsequent [exit repair](../osal/PROCESS_EXIT_PROGRESS.md) and [Mac integration results](../osal/MACOS_EXIT_VALIDATION.md) retain original full-suite results of Debug 151/153 and Release 152/153. App/Python cases passed. The subsequent Plugin test repair and its separate acceptance results are documented below.

Source App/Host/Plugin and moved-SDK integration results are maintained in the
[stage 4 acceptance record](../osal/FD_SPAWN_VALIDATION.md#stage-4-acceptance), including
the App test fixture correction and the separate macOS acceptance checklist.

**前兩階段已實作：** Host／Plugin 共用協調接線、entry 11、失敗退出及 POSIX FD／spawn
修復已接通；完整契約與跨平台結果見上述計畫。Mac 退出修復及受控測試已完成，
後續原生退出／整合證據見上方報告；原始全套失敗保留，Plugin 分類修復與跨平台補驗如下。
第四階段另記來源 App／Host／Plugin、搬移 SDK 與測試接線修正結果；不以其他平台
通過代替 Mac 原生驗收。

<a id="macos-plugin-classification-follow-up"></a>

### macOS Plugin classification follow-up / Plugin 分類修復與補驗（2026-11-03）

The [follow-up investigation](MACOS_PLUGIN_CLASSIFICATION.md) reproduced
StartupTimeout instead of Plugin rejection errors with unchanged fixtures at
fresh paths. The original classification and deliberately stalled-loader cases shared a 600 ms
startup policy. A finite-load experiment confirms that deadline expiry can precede
fault reporting with both current and original parent-side OSAL. The maintained
tests now separate budgets, observe central saved-failure order and verify cleanup
on assertion/error paths; production behavior is unchanged. The original full-suite
failure omitted its fixture/actual error, so its unique retrospective cause remains unproven.

**測試修復及三平台 Debug／Release 驗證完成：** Windows／Linux 的同版來源定點、
回歸及乾淨 installed SDK 結果見 [跨平台補驗](../osal/WINDOWS_LINUX_EXIT_VALIDATION.md)。
一般分類改用獨立 5 秒 setup 預算，loader stall 保留 600ms，
並補足錯誤身分與失敗診斷。新增 `module.failure_order` 先觀察中央已保存的主要故障，
才放行後續報告；驗證故障先保存／逾時先保存兩種次序及 cleanup 分開保存。
Scope 保證 assertion unwind 也先確認停止與回收再刪檔；無法確認時保留檔案，
並有真實 Host 與受控錯誤探針。正式 Runtime／ModuleManager／OSAL 行為沒有改動。
修復後的實際驗收與三平台覆蓋限制見上述報告文末；原始全套失敗與早期重跑仍保留於
[退出驗收報告](../osal/MACOS_EXIT_VALIDATION.md#plugin-failure-classification--plugin-故障分類)，
不由後續通過改寫。

Each Module instance runs in an independent OS process. The central process manages its lifecycle through OSAL Process; both sides use the same vinc::control component over an OSAL local stream Socket. Authors inherit BaseModule without implementing sockets, packets, or heartbeat.

每個模組實例在獨立 OS 程序執行。中央以 OSAL Process 管理生命週期，
中央與子程序使用同一個 `vinc::control` 元件透過 OSAL 本機串流 Socket 溝通。
模組作者繼承 `BaseModule`，無須處理 Socket、封包或 heartbeat。

Central [OutputHub](../output_hub/README.md) captures stdout/stderr from startup, retaining the name and launch generation. Local Shell shows output received after subscription. Streams remain drained without receivers, but no history is retained. wait_shutdown() includes bounded output draining after process exit; it does not prove every destination displayed the data.

stdout／stderr 由中央 [OutputHub](../output_hub/README.md) 自啟動起擷取，保留名稱與
啟動 generation。本地 Shell 會顯示訂閱之後的輸出；沒有接收者仍持續讀取，不保留歷史。
`wait_shutdown()` 包含已退出程序的有期限輸出收尾，不保證所有目的地已顯示資料。

<a id="建置邊界"></a>

## Build boundaries / 建置邊界

The [application entry contract](../../../apps/vinc/SINGLE_EXECUTABLE.md) confirms
framework ownership of the sole production App main and all Manager/Host wiring.
Module authors inherit BaseModule and use Context; its virtual main is not an OS
entry point. App dispatches central/Host roles and supplies its own path to Manager.
There is no production standalone Host target or entry-object target. Isolated
test fixtures remain under tests and are not installed.
Here and in historical validation records, ModuleHost denotes that runtime role;
it does not imply a separate deployed `ModuleHost` executable in current builds.
上述入口契約已確認：正式 App 唯一 main 及 Manager／Host 接線均由框架提供。
Module 作者繼承 BaseModule 並使用 Context，其虛擬 main 不是 OS 程序入口。
App 已分流中央／Host 並交付自身路徑給 Manager；正式獨立 Host 與 entry-object target
均已移除。隔離測試 fixture 留在 tests，不安裝，也不形成使用者入口 API。
本文及歷史驗證中的 ModuleHost 表示該 runtime 角色，不代表目前另有同名部署執行檔。

For prebuilt C++ SDK consumption, [installed application composition](../sdk/INSTALL.md)
provides `add_module()` and `vinc_add_app()` with one executable per App. Multi-App
stage 3 uses per-App relative deployed Plugin paths.
The Plugin ABI and process ownership below are unchanged; this does not add hot loading.

預編譯 C++ SDK 可由上述安裝指南使用 `add_module()`／`vinc_add_app()`，每個 App 有一個執行檔。
多 App 第三階段改用相對 App 執行檔的 Plugin 部署路徑。
以下 Plugin ABI 及程序所有權維持不變，不增加熱載入。

<a id="modulehostplugin-接線2026-10-06"></a>

### ModuleHost / Plugin integration (2026-10-06) / ModuleHost／Plugin 接線（2026-10-06）

C++ Modules are dynamic libraries loaded by ModuleHost in separate processes. Central stores paths and never loads Plugins into itself. Each instance has its own Host, which exits on stop; no in-process reload is provided. Native discovery, hot addition, and central-version compatibility checks remain unimplemented. System Python executes Python Modules through the same Runtime/supervision; [Python Module](python/README.md) owns discovery, message, exception, and borrowing contracts. Lifecycle, Shell hooks, pump, typed Bus, Param, Log, and RPC are integrated without another control-service owner.

C++ Module 交付為動態庫，由 `ModuleHost` 在獨立程序中載入。中央只保存庫路徑，
不在中央程序載入 Plugin；一個 Module 實例對應一個 Host 程序。停止後結束 Host，
不在同程序內重載。原生 Plugin 的自動掃描、即時新增、中央版本相容性檢查仍未實作。
Python Module 則由系統 Python 執行，共用相同的 Runtime／中央監督；啟動掃描與語言邊界見
[Python Module](python/README.md)。已接入生命週期、Shell hooks、pump、typed Message Bus、Param、Log 與 RPC；
訊息／例外／借用的 Python 語意由該文件維護，沒有額外的控制服務 owner。

add_module() creates a MODULE library. REGISTER_MODULE exports one vinc_module_plugin query entry returning version/size, ModuleType, initialize/create/destroy/clear functions. The macro neither registers through static constructors nor constructs application objects. Paired create/destroy execute in the Plugin image; Host uses the Plugin deleter rather than deleting a Module directly.

`add_module()` 建立 MODULE library，Module 實例由獨立 Host 程序執行。
`REGISTER_MODULE` 匯出唯一的 `vinc_module_plugin` 查詢入口，傳回版本／大小、ModuleType、
initialize、create、destroy、clear 函式。宏本身沒有靜態註冊或建立使用者物件的副作用。
create／destroy 配對均在 Plugin image 執行；Host 使用 Plugin deleter，不直接 delete Module。

The initial C++ ABI requires matching toolchain, standard library, Debug/Release, CRT, and layout settings. A C export fixes only the lookup symbol: STL, Result, and BaseModule hooks remain C++ boundaries. Windows helpers/framework use dynamic CRT (/MDd for Debug, /MD otherwise); cross-image STL/shared_ptr allocations rely on this shared build contract. Entry version/size checks are not full ABI detection. Replacing an allocator in one image while freeing its allocations in another is unsupported.

第一版是相同工具鏈、標準庫、Debug／Release、CRT 與布局設定的 C++ ABI。
C export 只固定查詢符號名稱；STL、Result、BaseModule hooks 仍是 C++ 邊界，不能混搭組態。
Windows 框架與 helper 使用動態 CRT（Debug `/MDd`、其他組態 `/MD`）；跨庫配置的其他
STL／shared_ptr 物件也依賴此共同建置契約。入口版本／大小驗證不代表完整 ABI 探測。
不支援使用者在單一 image 私自替換 allocator 後跨 image 釋放配置的做法。

This dynamic-CRT contract applies to native C++ Host/Plugin boundaries. Windows
source-built Python uses an isolated static-CRT extension with Python ownership
APIs, not that C++ Plugin ABI; see the [Python Runtime policy](python/README.md#windows-msvc-runtime-載入前檢查).

上述動態 CRT 契約適用原生 C++ Host／Plugin 邊界。Windows 來源版 Python 使用獨立的
靜態 CRT 擴充及 Python 所有權 API，不混用該 C++ Plugin ABI；見上述 Python 契約。

Responsibilities and targets:

責任與 target：

- vinc::module: BaseModule and the Plugin-facing Bus client, without a process entry or control service.
- vinc::module_runtime: Host bootstrap, Plugin loader, watchdog, control services, and Bus wiring.
- App owns main/wmain and dispatches to vinc::module_runtime for native Host launches.
- vinc_test_host/vinc_test_manager: test-only Host and its Manager fixture requirements; never installed.
- vinc::module_manager: central supervision; central and Host statically link Control Channel services.

- `vinc::module`：BaseModule 與 Plugin 可用的 Message Bus client，無程序入口或控制服務。
- `vinc::module_runtime`：Host bootstrap、Plugin loader、watchdog、控制服務與 Bus 接線。
- App 維護 main／wmain，原生 Host 啟動分流至 `vinc::module_runtime`。
- `vinc_test_host`／`vinc_test_manager`：測試專用 Host 及 Manager fixture 接線，不安裝。
- `vinc::module_manager`：中央監督；Control Channel 服務仍靜態連入中央與 Host。

Host explicitly owns the Bus Client/Transport. Plugin uses that same Client; Host injects send/close into ControlTransport and watchdog remains the sole receiver. Plugin statically links only Bus client, message storage, and necessary utilities, without control services or central BusManager. vinc::control_protocol supplies a codec without workers or Socket ownership. RuntimeServices remains fatal-only, with no Bus, Param, or Context placeholder.

Bus 的 Client／Transport 由 Host 明確建立；Plugin 使用同一個 Client。
Host 將送出／關閉操作注入 Bus 的 `ControlTransport`，watchdog 仍是唯一接收者。
Plugin 僅靜態連入 Bus client、訊息儲存及必要工具；不連入控制服務或中央 BusManager。
`vinc::control_protocol` 提供無 worker／Socket 所有權的 codec。
RuntimeServices 仍僅處理 fatal，沒有加入 Bus、Param 或 Context placeholder。

src/vinc/module_system/ jointly owns BaseModule, subprocess Runtime, and central ModuleManager. Headers retain `<vinc/module/...>`; targets expose headers according to their responsibilities.

本元件位於 `src/vinc/module_system/`，共同維護 `BaseModule`、子程序 Runtime 與中央
`ModuleManager`。標頭仍使用 `<vinc/module/...>`，各 target 依下述職責分開提供。

cmake/VincModule.cmake provides the application Plugin helper; App owns the production process entry. Protocol/Plugin integration headers live in include/vinc/module/detail. See [SDK and layout](../sdk/README.md).

`cmake/VincModule.cmake` 提供應用 Plugin helper，正式程序入口由 App 建置。
內部協定與 Plugin 接線放在 `include/vinc/module/detail`。
詳見 [SDK 與目錄說明](../sdk/README.md)。

<a id="程式閱讀順序"></a>

## Source reading order / 程式閱讀順序

**English**

1. [BaseModule](include/vinc/module/base_module.hpp): application hooks and availability of MID/name/Bus services.
2. [ModuleManager](include/vinc/module/host/module_manager.hpp): central registration, lifecycle, commands, and inspection.
3. [module_protocol.hpp](include/vinc/module/detail/module_protocol.hpp): operation numbers, bootstrap positions, and response layouts.
4. [module_runtime.cpp](src/runtime/module_runtime.cpp): run_module_runtime connects common startup; [native_source.cpp](src/runtime/native_source.cpp) pairs run_module_process with Plugin creation/destruction. parse_bootstrap/connect_to_central validate/connect; register_module_name registers; Context::pumpOnce/HostContext::commands dispatch hooks; watch_central independently receives controls and supervises stop deadlines.
5. [module_manager.cpp](src/host/module_manager.cpp): launch resets generation, prepares listener/arguments, and spawns; tick advances lifecycle; receive_control_frames processes bounded batches; register_name approves under registry lock.
6. [module_tests.cpp](tests/module_tests.cpp): naming, process isolation, hooks, restart, and stop. Read test_parent_loss separately: it simulates central loss using a raw Socket.

**繁體中文**

1. [`BaseModule`](include/vinc/module/base_module.hpp)：應用 hook、MID／名稱與 Message Bus 的可用時機。
2. [`ModuleManager`](include/vinc/module/host/module_manager.hpp)：中央登記、啟停、命令與查詢介面。
3. [`module_protocol.hpp`](include/vinc/module/detail/module_protocol.hpp)：中央與子程序共用的操作碼、啟動參數位置與回覆布局。
4. [`module_runtime.cpp`](src/runtime/module_runtime.cpp)：`run_module_runtime` 串起共用啟動流程；
   [`native_source.cpp`](src/runtime/native_source.cpp) 提供 `run_module_process` 與 Plugin 建立／銷毀配對；
   `parse_bootstrap`／`connect_to_central` 驗證並建立連線，`register_module_name` 完成名稱註冊，
   `Context::pumpOnce`／`HostContext::commands` 派送使用者 hook，`watch_central` 獨立接收控制訊息與監督停止期限。
5. [`module_manager.cpp`](src/host/module_manager.cpp)：`launch` 依序重設 generation、準備 listener、
   組裝參數與建立子程序；`tick` 推進生命週期，`receive_control_frames` 處理有限批次訊息，
   `register_name` 在取得 registry lock 後核准名稱。
6. [`module_tests.cpp`](tests/module_tests.cpp)：依序檢查命名、程序隔離、hook、重啟與停止；
   `test_parent_loss` 以原始 Socket 模擬中央失聯，和正常 Manager 情境分開閱讀。

RuntimeInbox exchanges state between subprocess main and watchdog; it is not a shared-memory layout. Its mutex protects name responses, stop state, and pending requests, never application hooks. Manager launch/tick helpers require the caller to hold the record lock; splitting helpers does not transfer that responsibility. Partially acquired startup resources remain in Record for supervision cleanup.

`RuntimeInbox` 只在子程序內供主執行緒與 watchdog 交換狀態，不是跨程序記憶體布局。
其 mutex 保護名稱回覆、停止旗標與待派送請求；使用者 hook 執行時不持有這把鎖。
Manager 的 launch／tick helper 由呼叫端持有 record lock，拆分 helper 不轉移鎖的責任。
啟動中取得的部分資源留在 Record，由既有監督收尾流程釋放。

Each supervision pass handles at most control_messages_per_pass = 16 control frames per Module, preventing one busy Module from monopolizing supervision. Subprocess pending_request_limit = 32 bounds dispatch requests. These named constants remain in their owning source files, with unchanged values; they have not moved to vinc/config.hpp.

每個 Module 每輪最多處理 `control_messages_per_pass = 16` 筆控制訊息，避免一個忙碌模組
占滿監督執行緒；子程序的待派送請求上限為 `pending_request_limit = 32`。
設定性的數值在所屬檔案以具名常數表達，本輪未遷移至 `vinc/config.hpp`，未改變既有值。

<a id="command-replies"></a>

## Command replies and descriptions / 命令回覆與描述

Both run modes implement one **module_interface**. Return an int32 for status only,
or add fields to the same reply. The Manager receives an owned copy through the
original request. Output written to a terminal, file or logger does not become reply data.
The [public types](include/vinc/module/command_reply.hpp) are available via the SDK.

兩種 RunMode 共用一個命令入口。只需狀態碼時直接回傳整數。需要資料時可附上物件，
中央依本次請求取得獨立副本。終端輸出、檔案及日誌不會混入回覆。

~~~cpp
vinc::Result<void> on_start(const std::vector<std::string>&) override {
    return context.commands.describe({"sensor", "status"}, "Read sensor status");
}

vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
    if (args.size() == 3 && args[1] == "sensor" && args[2] == "status") {
        return vinc::CommandReply::success({{"ready", true}, {"samples", 42}});
    }

    return vinc::CommandReply{1, {{"reason", "unknown_command"}}};
}
~~~

Shell and Control prepend the approved instance name for native hooks. Direct callers
of `ModuleManager::command` supply their own complete argument list. A missing data
object differs from an empty object. An invalid reply after execution yields
`ReplyOutcomeUnknown`. Check the actual state before attempting another command.

Shell 與 Control 在 C++ 參數第一項放入已核准的實例名稱。直接呼叫 `ModuleManager::command`
時，參數由呼叫者完整提供。省略資料和空物件不同。命令執行後無法編碼完整回覆時，
中央回報 `ReplyOutcomeUnknown`，應先查狀態再決定是否重試。

Descriptions are optional and independent of execution. Register each unique token
path before Ready, normally during `on_start`. Each argument needs `name`, `type`
and a boolean `required`. Optional fields are `description`, `unit`, `minimum`,
`maximum`, `choices` and `default`. The Module still parses its arguments. Call
`context.commands.set_complete()` only if the whole nonempty catalog is described.
The Host seals the catalog before Ready. `describe_commands(mid)` reads it without
calling user code, and teardown retires the snapshot.

可在 `on_start` 只登記重要命令，未列出的命令仍可執行。命令路徑與同一命令下的參數名稱
不可重複。參數描述至少提供名稱、型別及是否必填，解析與合法性仍由作者決定。
只有完整列出所有命令才呼叫 `context.commands.set_complete()`。Host 在 Ready 前封存，
中央依 MID 查詢，結束時清除。查詢不執行 hook。見[使用範例](../../../examples/userExampleModule/)
及 [Control API](../control_api/README.md#descriptions)。

The private Execute success body starts with three big-endian u32 fields (version 1,
signed return code bits, object present 0/1). The optional typed object uses at most
8 KiB, depth 8 and 512 nodes including the root. Ready carries a typed object with
`name`, `complete` and `commands`, bounded to 12 KiB excluding name bytes, depth 8 and
1,024 nodes. Both endpoints use the same [versioned codec](src/command_codec.cpp).

Execute 成功回覆含三個大端序 u32，依序為版本 1、應用狀態碼位元、附加物件旗標。
物件含根節點最多 512 個節點、深度 8、編碼 8 KiB。Ready 攜帶名稱、完整性旗標及
命令目錄，扣除名稱字串內容後最多 12 KiB、深度 8、1,024 個節點。

<a id="建立模組"></a>

## Creating a Module / 建立模組

```cpp
#include <vinc/module/base_module.hpp>
class Camera : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
public:
    Camera() : BaseModule("cameraNode") {
    }
    vinc::Result<void> on_start(const std::vector<std::string>& args) override {
        return {};
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        return 0;
    }

    vinc::Result<void> on_stop() override {
        return {};
    }
};
REGISTER_MODULE(Camera, "cameraModule")
```

```cmake
add_module(camera
    MODULE_TYPE_NAME cameraModule
    SOURCES camera.cpp
)
```

During [multi-App stage 1](../../../apps/vinc/MULTI_APP.md), `add_module()` registers
availability and creates an `EXCLUDE_FROM_ALL` target; it no longer appends a global
C++ catalog string. App dependencies select what builds, and catalog rendering
receives an explicit target list. Existing single-App composers still select all
registered Modules until stage 2. Normal subsequent target customization remains
supported. This does not skip user CMake dependency discovery for unselected Modules.

多 App 第一階段將登記與 catalog 生成分開；Module target 不再自行進入預設建置，
由 App 相依決定建置集合。既有單 App 暫時仍選入全部登記 Module，第二階段才接公開選擇。
保留 `target_link_libraries()` 等後續操作，不承諾跳過未選 Module 的 CMake 相依檢查。

The framework App now dispatches central/Host roles itself; production has no standalone ModuleHost target; tests explicitly link their fixture requirements. MODULE_TYPE_NAME must match REGISTER_MODULE; each Plugin declares one ModuleType, while multiple Hosts can instantiate the same library independently. CMake generates the central catalog; Shell does not whole-archive Module implementations. Source catalog paths are absolute build-tree Plugin paths. Framework wiring uses register_module_type(ModuleType) for the library path and ModuleManager::create(limits, host_executable) for an explicit absolute Host path. Both factory arguments are required; empty/relative Host paths return InvalidArgument/Create before central admission. No generated-path fallback remains in Manager. Official App and the opt-in benchmark supply their own OS-reported paths; tests explicitly supply their fixture Host. This is internal composition, not a supported user-owned main API.

框架 App 已自行分流中央／Host；正式建置不再有獨立 ModuleHost target，測試明確連結自己的 fixture 相依。
`MODULE_TYPE_NAME` 必須與 `REGISTER_MODULE` 一致，
每個 Plugin 只宣告一種 ModuleType；同一庫可由多個 Host 程序建立獨立實例。
CMake 產生中央的模組目錄，Shell 不再把模組實作 whole-archive 連進自身。
生成目錄內是本次建置的 Plugin 絕對路徑；框架部署接線以 `register_module_type(ModuleType)`
提供 library 路徑，並以 `ModuleManager::create(limits, host_executable)` 指定 Host 絕對路徑。
factory 的兩個參數均必填；空白／相對 Host 路徑在中央 admission 前回報 InvalidArgument／Create。
Manager 不再回退到建置生成的路徑；正式 App 與選用 benchmark 提供 OS 查得的自身路徑，測試
明確提供自己的 fixture Host。這是框架內部組裝，不代表支援使用者自行組裝 main。

exampleModule demonstrates process lifecycle and command hooks; its default instance name is exampleNode.

`exampleModule` 示範獨立程序的生命週期與命令 hook，`exampleNode` 是其預設實例名。

<a id="應用介面與所有權"></a>

## Application interfaces and ownership / 應用介面與所有權

- Plugin factory calls the parameterless Module constructor, which supplies a name proposal or defers it to on_name. Framework holds it through unique_ptr with the Plugin destroy function; the name is not registered yet.
- Framework assigns MID, calls on_name(args), obtains central approval, then calls on_start(args). Ready follows only a successful Result.
- on_name may consume naming arguments; remaining arguments reach on_start. get_mid() exposes MID.
- Construction, on_name/on_start/main/on_stop, and destruction execute on subprocess main. Commands/completion use the pump caller; subscription callbacks use it by default or the explicitly enabled Topic workers. Shared application state needs synchronization. Heartbeat/startup deadlines already protect naming.
- Failed naming does not call on_start/on_stop; normal unwinding still destroys the object. Do not start work requiring on_stop during naming.
- Communication thread handles Socket I/O/heartbeat; another framework supervision thread receives control events and checks stop deadlines.
- Normal stop calls on_stop and destroys the object; application-created threads must finish during this sequence.
- Central disconnection calls std::_Exit(72), without guaranteed callbacks/destructors/buffered logs. Expired normal-stop cleanup exits with 73; central may also terminate through OSAL.
- Initialization exceptions fail the process. Command callback exceptions return HookException; normal negative command results remain successful values.

- Plugin 工廠呼叫 Module 的無參數建構子；Module source 提供名稱提案或在 on_name 決定。
  框架以帶有 Plugin destroy 函式的 `unique_ptr` 持有它；此時名稱尚未登記。
- 建構後框架設定 MID，呼叫 `on_name(args)` 取得名稱提案；中央核准後才呼叫 `on_start(args)`，Result 成功才送 Ready。
- `on_name` 可修改參數列表以消化命名選項，剩餘參數傳給 `on_start`。MID 可透過 `get_mid()` 讀取。
- 建構、`on_name`、`on_start`、`main`、`on_stop` 與解構在子程序主執行緒執行。命令／補全在 pump 呼叫端；訂閱 callback 預設在同處，明確啟用後改由 Topic worker 執行。應用須同步共享資料；命名期間已有 heartbeat 與啟動期限保護。
- 命名失敗不執行 `on_start`／`on_stop`，正常例外展開仍會解構物件；不可在命名階段啟動需要 `on_stop` 清理的工作。
- Socket I/O 與 heartbeat 在通訊執行緒執行；另一個框架監督執行緒接收控制事件並監看停止期限。
- 正常停止會呼叫 `on_stop` 並解構物件。使用者自行建立的執行緒必須在這段流程中結束。
- 中央失聯時執行 `std::_Exit(72)`，不保證 callback、解構或緩衝日誌完成。
  正常停止超過清理期限時也會強制退出（73）；中央同時可透過 OSAL 強制終止。
- 初始化例外使程序失敗；命令 callback 例外回報 `HookException`，正常的負數命令結果仍是 value。

The subprocess framework factory creates BaseModule; central manages it through process/control channels. Constructors are suitable for local setup only: services become available at on_start, and work needing on_stop cleanup must not begin before that lifecycle. Static autocomplete for an unstarted ModuleType currently returns an empty list; running Module virtual autocomplete is connected through Socket.

BaseModule 由子程序內的框架工廠建立，中央透過程序與控制通道管理它。建構子只適合本地初始化；Context 服務從 on_start 起可用，需要 on_stop 清理的工作不可更早開始。尚未啟動 ModuleType 的靜態 autocomplete 目前回傳空清單；執行中 Module 的 virtual autocomplete 已透過 Socket 接通。

<a id="mid-數值範圍2026-10-08"></a>

## MID range (2026-10-08) / MID 數值範圍（2026-10-08）

mid.hpp retains MID = uint64_t. invalid_mid/max_mid/valid_mid() allow Module IDs 1 through 2^63−2; 0 is invalid and 2^63−1 is reserved for the central shared-lock owner. Common owner_id.hpp supplies boundaries to Module System/Concurrency. The central process allocator increases monotonically from 1, reports MidExhausted without wrap/reuse, and shares detail/mid_allocator.hpp with boundary tests. Central/Host shared-lock delivery, death recovery, and stop cancellation are connected; see [Param](../param/README.md) and [INSTANCE.md](INSTANCE.md) for INSTANCE_NAME, cleanup, and private Context integration. module.mid tests concurrent final allocations, reserved values, and an unchanged exhausted counter.

`mid.hpp` 保留 `MID = uint64_t`，以 `invalid_mid`／`max_mid`／`valid_mid()` 定義
合法 Module 身分為 1～2^63−2；0 無效，2^63−1 保留給中央的共享鎖所有者。
數值邊界由 common `owner_id.hpp` 供 Module System 與 Concurrency 共用。
中央的程序級發配器從 1 單調增加，最後合法值發出後回報 `MidExhausted`，不回繞、
不重用已退出 Module 的 MID；`detail/mid_allocator.hpp` 是 Manager 與邊界測試共用的實作。
中央／Host 已接上共享鎖交付、死亡接管與停止取消；Param 接線見 [Param README](../param/README.md)。
本次 INSTANCE_NAME、資源清理與私有 Context 接線契約見 [INSTANCE.md](INSTANCE.md)。
相關新測試為 `module.mid`，涵蓋並行最後編號、保留值與耗盡時 counter 不變。

<a id="context-與執行模式"></a>

## Context and execution modes / Context 與執行模式

A Module must explicitly inherit `BaseModule<RunMode::FrameworkLoop>` or `BaseModule<RunMode::Manual>`; there is no default. FrameworkLoop final main() runs context.pumpLoop(). Manual supplies pure virtual `Result<void>` main(). This is not OS main: ModuleHost still bootstraps the DLL, then hands the main thread to this virtual entry.

Module 必須明確繼承 `BaseModule<RunMode::FrameworkLoop>` 或 `BaseModule<RunMode::Manual>`，
不提供預設模式。FrameworkLoop 的 `main()` 為 final，直接執行 `context.pumpLoop()`；
Manual 的 `Result<void> main()` 為 pure virtual，由使用者提供。這不是 OS 的 main，
DLL 仍由 ModuleHost bootstrap 載入，框架將主執行緒交給該虛擬入口。

include/vinc/module/context.hpp defines Context. The inherited protected context is the normal Module SDK service entry: applications cannot construct, copy, or replace it. After central approves MID/name, Host binds the authenticated Session Client and local Runtime. No C++ Context pointer crosses IPC. `advertise<T>()`/`subscribe<T>()` become available at on_start; stopping rejects new registrations. Existing Pub/Sub handles operate without passing Context again. The old message_bus() accessor is removed. This API identity boundary is not a sandbox against native Plugins calling OS APIs.

`Context` 放在本元件 `include/vinc/module/context.hpp`，BaseModule 繼承的 protected
`context` 是唯一正常 Module SDK 服務入口。不能自行建立、複製或替換；中央核准 MID／名稱後，
Host 綁定既有認證 Session 的 Client 與本地 Runtime。C++ Context 物件／pointer 不經 IPC 傳輸。
`context.advertise<T>()`／`subscribe<T>()` 從 on_start 起可用，停止後拒絕新註冊；
已取得的 Pub／Sub handle 可直接操作，不用每次另傳 Context。原 `message_bus()` 入口已移除。
這是 API 身分邊界，不是防止惡意 native Plugin 呼叫 OS 的安全沙箱。

C++ `context.subscribers_info(topic)` reads the central registrations of one Topic.
For a local hint use `publisher.has_subscribers()` or `publisher.subscriber_count()`.
See [subscriber demand](../message_bus/README.md#subscriber-demand).

C++ Module 可從 Publisher 本地讀取最後同步的訂閱端點數。
需要各端點的 MID、名稱與訂閱 ID 時再用 Context 查詢，詳見上述契約。

<a id="pump-與-callback-契約"></a>

### pump and callback contracts / pump 與 callback 契約

Serial `pumpOnce()` and the default `pumpLoop()` [check every subscription](PUMP_READINESS.md)
and skip capture for confirmed idle subscriptions. With a stable subscription list, the parallel
coordinator scans all subscriptions in batches. [Notification coalescing](PUMP_READINESS.md#coalescing)
is limited to dedicated test Plugins. See the [latency and cost comparison](PUMP_READINESS_VALIDATION.md#coalescing).
Workers serialize callbacks for each Topic.
See [serial](PUMP_READINESS_VALIDATION.md#serial-dispatch), [parallel](PUMP_READINESS_VALIDATION.md#parallel-dispatch)
and [installed SDK validation](PUMP_READINESS_VALIDATION.md#delivery). In the entry 28 Windows baseline with two workers,
the first ten active subscriptions showed [higher p99 latency](PUMP_READINESS_VALIDATION.md#windows-front)
in three paired runs. [Controlled tests](PUMP_READINESS_VALIDATION.md#front-cause) traced most of the delay
to completing the scan before revisiting a Topic that became ready after its check.

序列 `pumpOnce()` 和預設 `pumpLoop()` 每輪[檢查所有訂閱](PUMP_READINESS.md)，
略過已確認閒置的擷取工作。平行模式分批檢查全部訂閱。[合併通知](PUMP_READINESS.md#coalescing)暫限測試。同名 Topic 跨批仍互斥。
[實測](PUMP_READINESS_VALIDATION.md#coalescing)顯示合併通知可省下發布成本，部分突發的單筆延遲卻會升高。正式版仍逐次通知。
見[序列驗收](PUMP_READINESS_VALIDATION.md#serial-dispatch)、[平行驗收](PUMP_READINESS_VALIDATION.md#parallel-dispatch)與[搬移部署實測](PUMP_READINESS_VALIDATION.md#delivery)。
舊版 entry 28 的 Windows 雙 Worker 在前十筆訂閱活躍時，三組對照均出現 [p99 上升](PUMP_READINESS_VALIDATION.md#windows-front)。
[受控驗證](PUMP_READINESS_VALIDATION.md#front-cause)確認主因為剛檢查過的 Topic 變得可讀後，要等剩餘掃描完成才再檢查。

**Parallel pump C++/Python wiring implemented:** [Parallel pump contract](PARALLEL_PUMP.md)
records opt-in Topic workers and stage-specific validation. Param, Shell and RPC
stay on the control pump caller and may overlap Topic callbacks. Python options
share the scheduler and honor the GIL. See [SDK measurements](PUMP_READINESS_VALIDATION.md#delivery). Single-thread descriptions
below apply to the default; callback drain now precedes `on_stop()` in both modes.

**多執行緒 pump 的 C++／Python 已接線：**[契約與驗收](PARALLEL_PUMP.md)記錄分階段證據。
Param／Shell／RPC 仍由同一個控制 pump 執行，允許與 Topic callback 並行。
兩種模式均先結束 callback 再進入 on_stop；Python 遵守 GIL，SDK／效能驗收留第四階段。

The approved notification-wakeup direction, policies, and implementation steps are recorded in [Pump wakeup design](PUMP_WAKEUP.md). OSAL, central/Host ownership, Bus routes and Context notification waits are implemented; existing batch and callback contracts below remain unchanged.

已同意的通知喚醒方向、政策與實作步驟見 [pump 喚醒設計](PUMP_WAKEUP.md)。OSAL、中央／Host 資源所有權、Bus 路由與 Context 通知等待已接線，下列 batch 與 callback 契約維持不變。

- `Result<PumpStats>` pumpOnce() fixes the subscription set and each source publication ceiling, then handles retained data. Sources/subscriptions/publications added during callbacks wait until the next batch. Per-source boundaries are captured sequentially, not as a global atomic snapshot. Stop/errors can end the batch early; an empty batch succeeds.
- `Result<void>` pumpLoop() repeats batches, waits when idle, and wakes/returns on stop. Bus publication uses direct OSAL notifications; config::module_pump_idle_interval keeps a 10 ms fallback scan, not a delivery deadline. See [wakeup](PUMP_WAKEUP.md).
- `Result<void> waitForWork(Deadline = Deadline::max())` exposes Host waiting to Manual loops without dispatching. It shares pump admission and teardown protection; success can mean a hint, fallback timeout or stop. See [Manual wait](PUMP_WAKEUP.md#manual-wait-api-2026-11-09--manual-等待介面) for deadlines, errors, Python and validation.
- bool living() reports local Runtime permission to continue. Stop/detected faults make it false; it does not instantly observe remote central state.
- Only one pump may be active per Context, including the whole pumpLoop. Concurrent/recursive use returns Busy. Manual may create a pump thread; FrameworkLoop creates none.
- `subscribe<T>(topic, callback, options)` gives a void callback ownership of a writable local `std::unique_ptr<T>`, which it may modify or retain by move. The callback-free overload supports get_last only. Keep the Subscriber handle; close/destruction ends future dispatch and may occur inside its callback.
- For ordinary subscriptions the framework copies the payload, releases Reader protection, validates the private copy and invokes application code without registry/inbox/read-lease locks. Applications must synchronize handle move/close/destruction with other operations; close does not join a running callback.
- `subscribe_loaned<T>("!publisher/topic", callback)` keeps the shared image protected through this callback. Its read-only views are confined to the calling thread. Use `loan.copy()` before handing data off. A busy `close()` returns `OperationInProgress` and leaves the subscription active. See [Dedicated Topics](../message_bus/DEDICATED_TOPICS.md).
- Shell commands/completion require pump; heartbeat/stop supervision remain independent. Shell retains Result/HookException replies. An uncaught subscription exception latches a terminal Module fault: watchdog exits even if Manual ignores pump Result; central applies restart policy.
- PumpStats reports callback/command counts, confirmed overwritten loss, and stopped state. Subscriber retains cumulative loss events/counts and current per-Publisher ID counters, without unbounded history or per-item log flooding. See RPC/Param contracts below for their additional pump dispatch/statistics.

- `Result<PumpStats> pumpOnce()`：固定本次訂閱集合與每個來源的已發布序號上限，
  處理仍保留的資料；callback 期間新增的來源／訂閱／發布留到下一輪。各來源界線依序擷取，
  不是全域同時快照。停止／錯誤可提前結束；空批次是成功。
- `Result<void> pumpLoop()`：重複批次；沒有資料／命令時等待，停止要求會喚醒並返回。
  資料發布透過 OSAL 通知喚醒，使用 `config::module_pump_idle_interval`（預設 10 ms）補查，
  這是閒置等待值，不是 callback 送達時限。
- `bool living()`：本地 Runtime 是否仍允許繼續；停止或已偵測故障後為 false，
  不承諾即時得知遠端中央狀態。
- 同一 Context 只允許一個 active pump（包含整段 pumpLoop），並行／遞迴呼叫回傳 Busy。
- `waitForWork()` 與兩種 pump 共用 admission／收尾保護；不派送 callback，醒來後仍需 pump。完整契約與驗收見 [Manual 等待](PUMP_WAKEUP.md#manual-wait-api-2026-11-09--manual-等待介面)。
  Manual 可自行建立 pump thread；FrameworkLoop 不另開 pump thread。
- `context.subscribe<T>(topic, callback, options)` 的 callback 回傳 void，收到
  `std::unique_ptr<T>` 的本地訊息所有權，可修改或 move 留存。無 callback 的 overload 只供 get_last。
  使用者必須保存 Subscriber handle；close／析構停止後續派送。callback 可自行 close。
- `context.subscribe_loaned<T>("!發布實例/Topic", callback)` 借讀期間保護唯讀映像。僅限本次 callback 與所在執行緒存取，要保留請先 `loan.copy()`。借讀中的 `close()` 回 `OperationInProgress`，訂閱仍有效。詳見[專線契約](../message_bus/DEDICATED_TOPICS.md)。
- 一般訂閱先複製訊息並釋放共享讀取保護，再驗證副本並執行 callback。
  同一 handle 的 move／close／析構仍須由應用與其他使用者操作同步；close 不作為正在執行 callback 的 join。
- Shell 命令與補全由 pump 派送，沒有 pump 就不執行；heartbeat 與停止監督仍獨立。
  Shell 原有 Result／HookException 回覆契約保留。訂閱 callback 未處理例外則鎖定 Module 終止故障，
  即使 Manual 忽略 pump 的 Result，也由 watchdog 終止並由中央套用重啟政策。
- `PumpStats` 回報本批次 callback／命令數、可確認覆蓋的遺失筆數及 stopped。
  Subscriber 保有累計覆蓋事件／筆數與目前來源的 Publisher ID 分項；不記錄無界歷史或逐筆洗版。
  RPC／Param 另有 pump 派送與統計，見下方對應契約。

**Registration / 訂閱登記** — Typed and image callbacks share the
[Context registry](CONTEXT_CAPACITY.md). There is no fixed registration count.
Parallel workers share a FIFO of distinct Topics. See the [scheduler checks](CONTEXT_CAPACITY_VALIDATION.md#stage-3)
and [installed SDK measurements](CONTEXT_CAPACITY_VALIDATION.md#stage-4).

**Open investigation / 待追蹤** · In one WSL Debug run the scale reader stopped
waiting for the writer's close gate after all expected deliveries. The first
cause was not recorded. The [probe](tests/context_scale/README.md) now reports
pump failures separately from stop requests, peer failures and timeouts.
WSL 256 筆序列測試曾在收尾時提前退出，新增診斷後連跑 16 次通過。
保留待追蹤，若再發生先核對兩端首個錯誤及各同步點時間。

Callback registration/batch metadata allocate locally; payloads are copied one at a time, not as a whole pre-copied batch. Bus integration uses designated message_bus/detail/dispatch.hpp without a reverse dependency. Multiple sources merge by monotonic_timestamp/Publisher rank, without global linear FIFO. [Param](../param/README.md) uses context.param and pump-driven version checks/callbacks; [RPC](../rpc/README.md) uses fixed pump batches. Timer registration remains unavailable; Bus notifications follow the linked pump wakeup contract.

Context 的 callback 登記與批次 metadata 在本地配置，訊息逐筆複製，不預先複製整批 payload。
本地登記沒有固定筆數門檻，已關閉項目在後續註冊／pump 時分批移除。平行排程按 Topic 合併工作，沒有固定筆數上限。
Bus 批次接線使用指定的 `message_bus/detail/dispatch.hpp`；Bus 不反向依賴 Module System。
同 topic 多來源維持 monotonic_timestamp／Publisher rank 合併，沒有新增全域線性 FIFO 承諾。
Param 已接入 `context.param`，共享版本補查與 callback 亦由 pump 派送，見 [Param README](../param/README.md)。
RPC 亦接入固定 pump 批次，見 [RPC README](../rpc/README.md)。timer 註冊仍未提供；Bus 跨程序通知依上述 pump 喚醒契約運作。

<a id="正常完成故障及收尾"></a>

### Normal completion, faults, and cleanup / 正常完成、故障及收尾

The no-restart rule for successful completion below describes ordinary Modules.
System Modules share the same completion proof, then apply their [restart mode](#system-modules).

下方成功完成不重啟的規則適用於一般 Module。
System Module 沿用相同完成判定，再套用其[重啟模式](#system-modules)。

After main() succeeds, framework stops dispatch and starts the stop deadline,
wakes/cancels Host waits, waits for active pump callers and their Topic pools to
drain, then runs on_stop. Module/callback destruction and service shutdown precede
Plugin unload. The same order covers Manual main returning while another application
thread pumps. on_stop joins application-created threads; it must not be the signal
an admitted callback needs to return. Framework cannot preempt user callbacks;
watchdog/central terminate a stuck process under the original stop_timeout.

`main()` 成功返回後先停止派送、開始停止期限並喚醒 Host 等待，等待 active pump 與
Topic worker 完成後才執行 on_stop，再銷毀 Module／callback；服務結束後才卸載 Plugin。
Manual 的 main 返回但另一條應用 thread 仍在 pump 時也適用。on_stop 仍負責停止／join
自建執行緒；callback 不可等待只有 on_stop 才會提供的訊號。
框架不能搶占 callback，卡住沿用 watchdog／中央的 stop_timeout，不另開或重設期限。

Normal self-completion uses empty Lifecycle Finishing Request/Response = 7 and Completed = 8 with request ID UINT64_MAX on the authenticated Session. Finishing starts central cleanup timing; Completed follows on_stop/destruction, and the child waits for acknowledgment before exit. Only this protocol, no recorded fault, and a real normal OS exit code 0 produce Stopped without restart. Direct exit(0) is insufficient; primary/cleanup faults/crashes take priority. wait_started accepts confirmed normal completion so short jobs do not race observation of Running; wait_running still returns NotRunning afterward. The existing watchdog checks local entry stop/faults at config::module_runtime_poll_interval (20 ms by default), adding idle wakeups but no thread or hard scheduling guarantee.

自行完成使用 Lifecycle Finishing Request/Response=7 與 Completed Request/Response=8，
兩者皆為空 payload、request ID=UINT64_MAX，由該 Module 認證 Session 傳遞。
Finishing 啟動中央收尾期限；on_stop／Module 解構完成後才送 Completed，等待確認後退出。
只有完成協定、未記錄故障且 OS 正常退出碼為 0，才記為 Stopped、不自動重啟。
直接 exit(0) 不構成正常完成；主要／收尾故障與 crash 優先，依原有政策重啟。
`wait_started()` 亦接受已確認正常完成，避免短工作在等待者觀察到 Running 前結束而誤報；
`wait_running()` 仍要求目前處於 Running，正常完成後回 NotRunning。
本地 watchdog 以 `config::module_runtime_poll_interval`（預設 20ms）檢查本地主入口停止／故障，
會增加少量閒置喚醒；不新增執行緒，也不保證 OS 排程的硬期限。

Host operates both BaseModule modes through internal non-template detail::ModuleObject, preserving paired Plugin create/destroy. See [Plugin compatibility](#plugin-compatibility) for the current entry and bootstrap versions. Old Plugins/Hosts reject explicitly; rebuild central, Host, Plugin, and SDK consumers together under matching toolchain/CRT. RuntimeServices remains fatal-only.

Host 經內部非模板 `detail::ModuleObject` 操作兩種公開 BaseModule，維持 Plugin 成對 create/destroy。
入口及啟動協定版號見[相容性契約](#plugin-compatibility)。舊 Plugin／Host 明確拒絕，
中央、Host、Plugin 與 SDK 消費端須一同重建。同工具鏈／CRT 的 ABI 限制維持。
RuntimeServices bridge 仍僅供 fatal，未加入一般 Context 服務。

<a id="中央-api-與命名"></a>

## Central APIs and naming / 中央 API 與命名

The ordinary registration/naming/forget rules below have a framework-only
[System Module exception](#system-modules): fixed reserved names and protected records.

下方一般登記／命名／移除規則有框架專用的 [System Module 例外](#system-modules)：固定保留名稱及受保護紀錄。

Framework-owned ModuleManager::create(limits, host_executable) returns `Result<std::unique_ptr<ModuleManager>>`; there is no implicit singleton/get compatibility entry. Shell explicitly owns/injects Manager. register_module_type registers ModuleType, absolute Plugin path, and policy; instance names belong to source. start_module returns `Result<MID>`, a nonzero central-assigned uint64_t identity; supervision performs startup asynchronously. Success does not mean spawn/Ready succeeded: call `wait_started(mid)` and check the optional from `inspect(mid)` before reading its name. ModuleSnapshot separates module_type, mid, and OS pid. Inspect/wait/command/stop/forget APIs accept MID or name; use MID before naming approval.

`ModuleManager` 由框架透過 `create(limits, host_executable)` 明確建立，回傳 `Result<std::unique_ptr<ModuleManager>>`，
不提供隱含 singleton 或 `get()` 相容入口。Shell 主程式明確持有並傳入 manager。
`register_module_type` 登記 ModuleType、Plugin 絕對庫路徑與政策；實例名稱由 source 擁有。
`start_module` 回傳 `Result<MID>`，成功值為中央配置的非零 `MID`（`uint64_t`），啟動工作由監督執行緒進行；
回傳成功不代表程序建立成功或應用已就緒，使用 `wait_started(mid)`，再確認 `inspect(mid)` 仍有結果才讀取核准名稱。
`ModuleSnapshot` 以 `module_type` 表示種類名稱、`mid` 表示框架身分、`pid` 表示 OS 程序 ID。
`inspect`、等待、命令、停止與移除 API 都接受 MID 或名稱；尚未取得名稱時必須使用 MID。

on_name(`std::vector<std::string>`&) proposes a name, defaulting to the constructor proposal. Central atomically registers it and rejects duplicates without _1/_2 suffixes. Names must be nonempty, at most 128 bytes, and contain only ASCII letters/digits, underscore, or hyphen; dots/slashes are forbidden. Reserved commands, vinc/param, ModuleTypes, and micro-program names cannot be used. Final names are unique per Manager. Authors parse arguments to name multiple instances. --name is an exampleModule/messageBusExample convention, not a universal framework flag:

名稱由 Module 的 `on_name(std::vector<std::string>&)` 提案，預設回傳建構時的名稱。
中央原子地登記名稱；撞名直接回報 `module already exists`，不再產生 `_1`／`_2`。
名稱不得為空、超過 128 bytes、含 ASCII 英數字、底線、連字號以外的字元（禁止點與斜線），或與 vinc／param、ModuleType、micro-program、保留控制命令衝突。
同一 manager 內最終名稱唯一；多個實例應由模組作者自行解析參數並回傳不同名稱。
`exampleModule` 與 `messageBusExample` 範例提供 `--name`，這是範例自己的選項，並非所有模組都必須支援的框架旗標：

```text
exampleModule --name frontCamera
exampleModule --name rearCamera
frontCamera status
rearCamera status
```

Every spawn/restart receives a new MID across all Managers in one central process; it is neither globally unique across restarts nor a persistent configuration key. generation equals MID. Restart retains the approved name while replacing MID/generation/Session. A changed on_name proposal stops retries; old MID never controls the replacement. Reuse waits for confirmed exit/cleanup; forget_module removes completed records. After final retirement, a new owner of the same name does not erase the previous diagnostic. Active supervision and the latest 256 completed user runs have independent lifetimes. See [lifecycle and diagnostics](MODULE_LIFECYCLE.md).

每次建立程序（含自動重啟）取得不同 MID，範圍涵蓋同一中央程序生命週期內的所有 manager；
不承諾跨中央程序重開仍全域唯一，不可把它當持久化設定鍵。generation 與 MID 使用同一數值。
重啟保留已核准名稱（等待重啟期間也保留），但更換 MID、generation 與連線。
若重啟時 `on_name` 改成其他名稱，中央拒絕並停止重試；舊 MID 不會操作新程序。
只有觀察到退出並回收後才可重用名稱；已完成紀錄可用 `forget_module` 移除。
前一個 Module 結束後，重新使用同名不會清掉舊 MID 診斷。自動重試則仍屬同一段生命週期。中央只監督仍有責任的 Module，最近 256 筆使用者終態另外保存。
`wait_running(name)` 可等待同一邏輯 Module 的自動重試。命令、補全與停止則在解析名稱時鎖定當代 MID。
一般清單使用 `snapshots(false)`，含診斷使用 `snapshots()`。詳見[生命週期與診斷契約](MODULE_LIFECYCLE.md)。

inspect retains state, last PID/generation, restart count, exit code/signal, and primary/cleanup Errors with MID. Supervision checks OSAL process state with an approximately 20 ms maximum polling interval, without hard real-time guarantees. Native spawn itself retains OSAL limitations and has no cancellable hard deadline.

`inspect` 保留狀態、最後的 PID、generation、重啟次數、退出碼／signal，以及帶 MID 的主要／收尾 Error。
監督執行緒以最長約 20ms 間隔檢查 OSAL 程序狀態；不承諾硬即時期限。
OS 原生 spawn 本身仍遵循 OSAL 的限制，不具有可取消的硬期限。

<a id="狀態與政策"></a>

## States and policies / 狀態與政策

The defaults and cumulative retry policy below apply to ordinary Modules.
System Modules use the separate recovery policy described [below](#system-modules).

下表與累計重試次數政策適用於一般 Module；System Module 使用[下方](#system-modules)的恢復政策。

Queued → Starting → Running → Stopping → Stopped/Failed. After unexpected exit/disconnection, terminate and confirm old-process exit before RestartWaiting → Starting according to policy.

Queued → Starting → Running → Stopping → Stopped／Failed。
意外退出或失聯後，先終止並確認舊程序退出，再依政策進入 RestartWaiting → Starting。

| Policy | Default |
| --- | --- |
| Heartbeat interval | 1 second |
| Heartbeat timeout | 5 seconds |
| Startup to Ready | 30 seconds |
| Normal stop grace | 3 seconds |
| Maximum automatic restarts | 0 (disabled) |
| Restart delay | 1 second |

| 政策 | 預設 |
| --- | --- |
| heartbeat interval | 1 秒 |
| heartbeat timeout | 5 秒 |
| 啟動至 Ready 期限 | 30 秒 |
| 正常停止寬限 | 3 秒 |
| 最大自動重啟次數 | 0（停用） |
| 重啟間隔 | 1 秒 |

Deadlines use steady clock. Retry count is cumulative over the logical instance, without resetting after brief success. Self-exit without completion protocol remains process loss; explicit stop, central shutdown, and confirmed normal completion do not restart. Stop timeout does not abandon ownership: OS termination refusal retains the record/native error and monitoring, without inventing exit.

所有期限使用 steady clock。重試次數是該邏輯實例整段生命週期的累計，不因短暫成功而歸零。
未完成正常完成協定的自行退出仍算程序遺失；明確 stop、中央正常關閉及已確認正常完成不觸發重啟。
停止逾時不放棄管理；若 OS 拒絕終止，保留程序紀錄及原生錯誤並繼續監看，不假造已退出。

Central destruction requests all children stop, waits policy deadlines plus observation grace, then requests OS termination where necessary. No absolute exit deadline is possible if termination fails or the process cannot be scheduled.

中央析構要求所有子程序停止，等待各政策停止期限加觀察寬限，必要時要求 OS 強制終止。
OS 終止失敗或程序完全無法排程時，無法提供絕對的退出時限。

begin_shutdown() seals admission; wait_shutdown(deadline) waits for completion. Timeout leaves supervision running and permits another wait. Success means confirmed managed-process exit and an empty Bus reclamation queue. snapshots() exposes pending Modules/OS errors. Shell Ctrl+C/exit waits for actual completion; destructor time limits are not proof of exit.

完整關閉使用 `begin_shutdown()` 停止接受新工作，再呼叫 `wait_shutdown(deadline)`。
Timeout 時仍持續監督，可以再次等待；成功代表受管理程序已確認退出且 Message Bus 回收佇列已排空。
`snapshots()` 可顯示等待中的模組與 OS 錯誤。互動 Shell 的 Ctrl+C／exit 使用此流程，
等待到完成才退出，不把析構的時間限制當成程序已退出的證明。

<a id="system-modules"></a>

## System Modules: central policy / System Module 中央政策

A System Module uses the same isolated Host, heartbeat, cleanup and supervisor as
an ordinary Module. Central adds role protection and bounded restart scheduling.

System Module 沿用一般 Module 的獨立 Host、heartbeat、回收及監督機制。
中央另負責身分保護及有界重啟排程。

- Only framework composition uses `detail::ManagerAccess::register_system_module`
  and `start_system_module`. Role and fixed instance name belong to central
  registration, never Plugin metadata or Context. This is an API boundary, not
  a security sandbox against native code in the central process.
- Ordinary start (including debug), stop by name/MID, forget, and unregister
  return `SystemModuleProtected`. Even the internal start entry cannot create
  a second logical instance or reset its attempt history. `begin_shutdown`
  still stops every Module and cancels all scheduled restarts.
- The reserved instance name cannot be claimed by another type, micro-program,
  or ordinary Module, including before startup and after failure/completion.
  Trusted registration may share that exact name with a framework command.
  The Plugin's `on_name` must still match; changing it fails that attempt.

- 僅框架接線可透過上述 detail 入口登記／啟動。角色與固定名稱由中央決定，
  Plugin 及 Context 不能自行宣告；這是 API 邊界，不是對中央原生程式碼的安全沙箱。
- 一般 start（含 debug）、以名稱／MID stop、forget、unregister 均回傳
  `SystemModuleProtected`。內部 start 也不能重複建立或重置嘗試紀錄。
  整體 `begin_shutdown` 仍會停止全部 Module，取消待執行的重啟。
- 系統實例名稱自登記起即保留，啟動前、失敗或完成後都不能被其他 ModuleType、
  micro-program 或一般 Module 占用。只有可信登記可以與指定的框架命令同名；
  Plugin 的 `on_name` 仍須吻合，不能自行改名。

Source catalogs and `vinc_add_app()` register `webUi` → `ui`, `bagRecorder` →
`recorder`, `vincNetwork` → `network` and `vincControl` → `control` through the trusted integration entry.
Ordinary Shell help/completion hides these ModuleTypes and instances. Their names are reserved.
[Control](../control_api/README.md) has no forwarding command or privileged Context.
Only its registered System record and active Session can send management requests.
The central manager retains operation results across Control restarts.
`help --verbose` has a separate System section with MID/PID, faults and retry delay.
Startup readiness failure reports a fault but leaves recovery active and continues
the remaining services/startup script. It does not call ordinary stop.

來源版 catalog 與 `vinc_add_app()` 都透過可信入口登記上述固定實例。一般 Shell help／
補全隱藏其 ModuleType 與實例。前三項可用 `ui`／`recorder`／`network` 內建命令操作。
[Control](../control_api/README.md) 預設關閉，沒有 Shell 轉發命令。只有被中央核名的系統角色及當代 Session
能發出管理請求。中央保留操作紀錄，Control 重啟後仍可查詢。
`help --verbose` 的 System 區段保留 MID／PID、錯誤與重試等待。啟動就緒失敗只回報，
保留重試並繼續其他服務／啟動腳本，不再呼叫一般 stop。

[VINC to VINC](../VINC_TO_VINC.md) defaults to disabled. Before admitting Hosts,
central validates the saved peer settings and configures Bus admission. Only
the authenticated `vincNetwork` System record for `network` receives the Bus
service role. A supervised restart reuses the App's VID and settings with a new
MID and Session. User-supplied names and fields in Bus frames carry no authority.

跨 App 服務預設關閉。中央在啟動 Host 前驗證啟動設定並套用 Bus 規則。
只有通過身分驗證、由中央登記的 `vincNetwork` 系統實例 `network` 具有匯入權限。
受監督的重啟沿用這次 App 的 VID 與設定，另配新 MID 和 Session。
自報名稱或 Bus 封包欄位不授予角色。

The optional `SystemModuleOptions.enabled` / `ModuleSnapshot.system_enabled` is
central-owned desired service state, currently used only for UI HTTP. It is passed
as a final `--enabled true|false` Host argument. `set_system_enabled` pins a running
command to its MID and updates intent only after successful enqueue under the same
generation lock; timeout/cancellation after enqueue may leave an unknown outcome
but cannot discard intent. Failed admission/send does not change it. Queued,
Stopping and RestartWaiting accept the intent for the next attempt; Starting
returns Busy without changing it. Framework shutdown rejects changes. No ordinary
commands are replayed after restart. Recorder starts with empty arguments and is
always idle after recovery. This does not persist settings or integrate Param.

上述 optional enabled 是中央持有的服務啟用意圖，目前只控制 UI HTTP。中央以最後一組
`--enabled true|false` 傳入 Host。Running 的切換固定 MID，送出成功後在同一代鎖內更新
意圖；送出後逾時／取消仍可能結果未知，但不遺失意圖。拒收／送出失敗則不更動。
Queued、Stopping、RestartWaiting 接受下次啟動意圖；Starting 回 Busy 且不更動。
框架 shutdown 拒絕切換。重啟不重播一般命令，Recorder 以空參數回到待命。
此設定尚未持久化，也尚未接入 Param。

Defaults live in `vinc/config.hpp`; the table is the authoritative policy description.
Only internal composition may override options within the validation limits.
Ordinary `ModulePolicy::max_restarts` and `restart_delay` do not select System recovery.

預設集中於 `vinc/config.hpp`，完整政策由本節維護；僅內部接線可在驗證限制內覆寫。
一般 `ModulePolicy` 的 `max_restarts`／`restart_delay` 不決定 System Module 的恢復方式。

| Setting / 設定 | Default / 預設 | Meaning / 語意 |
| --- | --- | --- |
| `system_module_restart_mode` | `Always` | `OnFailure`: failures only; `Always`: also confirmed normal completion. / 前者只重啟故障；後者亦重啟正常完成。 |
| `system_module_restart_delay` | 1 s | Minimum delay after cleanup, allowed 100 ms–24 h. / 收尾後至少等待，允許 100ms～24h。 |
| `system_module_start_limit_interval` | 60 s | Rolling steady-clock interval, greater than zero and at most 24 h. / 單調時鐘滾動時間窗，大於零且最多 24h。 |
| `system_module_start_limit_burst` | 3 | Maximum attempts per window and fixed history capacity; internal burst must be 1–capacity. / 時間窗內最多嘗試次數，也是固定歷史容量；內部設定須介於 1 與此容量。 |

After start admission creates the managed record, initial startup and resource/spawn
failures count. Invalid registration, a full registry, or initial MID exhaustion
return an admission error without creating a retrying record. Ready never resets history.
After confirmed exit (or failed acquisition before any process exists), schedule
the later of the restart delay and the oldest attempt's expiry. Limit exhaustion
waits and automatically retries; it does not permanently disable the service.
No restart overlaps an unconfirmed old process. Timing is not a hard OS deadline.
The fixed history cannot grow with repeated failures. Changing its capacity
requires rebuilding connected components; this setting is not runtime Param.

成功接受啟動並建立受管理紀錄後，首次啟動及資源準備／spawn 失敗皆計數，Ready 不清空紀錄。
無效登記、registry 已滿或初次 MID 配置耗盡則直接回傳 admission 錯誤，不建立待重試紀錄。
確認舊程序退出（或從未成功建立程序）後，取「重啟等待」與「最舊嘗試過期」的較晚時刻。
用盡額度時先等待，到期自動重試，不永久停用服務；未確認退出前絕不啟動替代程序。
不承諾 OS 硬期限。歷史紀錄固定容量，不隨失敗累積成長；更改容量須重建，不能搬到 runtime Param。

`ModuleSnapshot.kind` identifies the central role. `RestartWaiting`, `next_restart`
and `restart_rate_limited` expose recovery status locally; the flag means the
window extends the fixed delay. Timestamps use local steady clock, not UTC/wire
layouts. `last_failure`, `cleanup_failure`, and `last_exit` retain the old generation's
diagnostics. Each admitted retry receives a new MID; stale MIDs never select it.
MID exhaustion stops retries as Failed and sets separate `restart_failure` without
discarding the original process fault. Ordinary Module query protocol is unchanged.

本地 `ModuleSnapshot.kind` 區分角色；`RestartWaiting`、`next_restart` 與
`restart_rate_limited` 提供恢復狀態，旗標表示時間窗使等待超過固定間隔。
時間為本地 steady clock，非 UTC 或可直接傳送的布局。保留上一代主要／收尾錯誤及退出原因。
每次可接受的重試取得新 MID；舊 MID 不會選中新程序。MID 耗盡則停止重試，狀態為 Failed，
另存 `restart_failure`，不覆蓋原程序故障。一般 Module 查詢協定未改動。

<a id="system-module-stage3"></a>

**Stage 3 acceptance (2026-11-01):** The installed Release C++ SDK built two
Apps with Python Modules disabled, installed and moved their packages, and passed
the `sdk/tests/system_apps.py` runtime checks. They cover same-name exclusion,
independent Shell/Recorder processes, real port-8080 bind failures, observable
rate limiting, recovery after the actual 60-second window, HTTP graph ownership,
and recording/shutdown isolation. The first harness attempt incorrectly queried
a nonexistent graph PID field; the corrected MID assertion passed against the
same built Apps. This was a test defect, not a product failure.

Windows 11 x64 / MSVC 19.51.36257 (toolset 14.51.36231, MSVC STL), CMake 4.3.2
and Ninja: full Debug and Release builds passed. Debug passed **110/110 distinct
cases** after correcting the obsolete assertion below: the initial group passed
101/102 (570.29 s), the remaining group passed 8/8 (17.65 s), and the corrected
external SDK case passed 1/1 (148.19 s). Release CTest passed **110/110**
(681.08 s), including the real official-Plugin crash/shutdown test. The Recorder
test now reads SQLite metadata: interrupted recording remains incomplete, while
normal framework shutdown marks the new recording complete. The external SDK
fixture's old Socket Shell startup-text assertion was updated to match the
current readiness output; no runtime behavior was changed for this repair.

WSL Ubuntu 24.04.5 x86_64 / GCC 13.3.0 (libstdc++), CMake 3.28.3 / Ninja Debug:
`module.system`, `module.manager_faults`, `module.context`, `module.process`,
`module.debug`, `shell.socket`, `shell.unit`, and `shell.integration` passed
**8/8** (44.97 s). This configuration disables UI and Apps: it verifies the
supervisor and Shell contracts, not Linux official-Plugin deployment. macOS
has not run this System Module acceptance. The Python Runtime limitation below
remains deferred; C++ acceptance does not substitute for Python verification.

Local evidence: `build/system-stage3-sdk-apps.log`,
`build/system-stage3-sdk-runtime.log`, `build/system-stage3-*-tests.log`,
`build/system-stage3-debug-sdk-recheck.log`, `build/system-stage3-*-build.log`,
and `build/system-stage3-linux-*.log`.

**第三階段驗收（2026-11-01）：**安裝式 Release C++ SDK 建置兩個不含 Python Module
的 App，安裝並搬移後通過同名排他、Shell／Recorder 獨立、真實 8080 綁定失敗、限流
狀態、實際 60 秒時間窗後恢復、HTTP 關係圖歸屬及錄製／關閉隔離。首次腳本誤查圖中的
PID 欄位，改用公開 MID 後，以相同產物重跑通過；這是測試錯誤，不是產品故障。
Windows Debug／Release 完整建置通過。Debug 最初分組為 101/102 與 8/8，修正過時斷言
後單獨重跑 SDK 案例 1/1 通過，合計 **110 個不同案例皆通過**；Release CTest 一次完整
執行 **110/110** 通過（681.08 秒）。
Recorder 案例直接檢查 SQLite 完成旗標，分辨 crash 中斷與正常收尾；亦修正外部 SDK
fixture 沿用舊 Socket Shell 啟動文字的斷言，沒有為此修改 runtime 行為。
WSL Ubuntu 24.04.5／GCC 13.3.0 Debug 的上述核心案例 **8/8** 通過；該配置關閉 UI／Apps，
不代表 Linux 官方 Plugin 部署已驗證。macOS 本次驗收及下述 Python Runtime 問題仍待補。

**Stage 2 validation (2026-11-01):** Windows 11 x64 / MSVC 19.51.36257
(toolset 14.51.36231, MSVC STL), CMake 4.3.2 and Ninja: Debug and Release builds
passed, with `module.system`, `shell.socket`, `shell.unit`, `shell.integration`,
`ui.module`, `ui.shell`, `app.entry`, and `app.system_services` **8/8 each**
(64.23 s / 63.71 s). The final test-only fixture packaging adjustment was also
rechecked in Release (`app.system_services`, 4.72 s). HTTP tests cover disable,
same-MID enable, fresh browser credentials, and rejected cancelled/expired toggles.
Real official-Plugin tests kill only their own UI/Recorder children, confirming
disabled UI intent after restart, Recorder idle after an interrupted recording,
hidden ordinary listings, protected lifecycle commands and complete shutdown.
The same service test passed against an installed-and-moved C++ SDK App.

The broader installed multi-App suite built all three Apps but stopped at Python:
the local CPython 3.13 bundles VCRUNTIME140 14.42.34438.0, below the SDK's required
14.51.36244.0. Its guard rejected loading; later multi-App cases did not run.
This is an environment limitation, not a passing Python test or evidence of a
System Module defect. See [SDK follow-up](../sdk/README.md#system-module-validation).
Linux/macOS have not run this stage. No process-notification or wire-version change
is claimed. Local artifacts: `build/system-stage2-*-tests.log`,
`build/system-stage2-installed-services.log`, `build/system-stage2-sdk-multi.log`.

**第二階段驗證（2026-11-01）：**上述 Windows 工具鏈下 Debug／Release 各通過 8/8，
最後調整測試用 App 包裝後亦重跑 Release 整合案例。HTTP 驗證開關、MID 不變、憑證換發，
以及取消／逾時拒收不改意圖。真實官方 Plugin 案例只終止測試自己的子程序，驗證 UI 停用
意圖跨重啟、Recorder 中斷錄製後待命、清單隱藏、生命週期保護與完整關閉。
已安裝且搬移的 C++ SDK App 亦通過相同服務測試。
完整多 App 測試建置三個 App 後，因本機 Python 夾帶舊 Runtime 被既有 guard 拒絕；
後續案例未執行，不算 Python 通過，也不是已證實的 System Module 缺陷。
本輪尚未執行 Linux／macOS，未更動通知或 wire 版本。

**Stage 1 validation (2026-11-01):** `module.system` covers namespace/lifecycle protection, real crash
recovery, startup/spawn failure limits, automatic resumption, normal completion,
and shutdown during retry waiting. `module.manager_faults` covers permanent MID
exhaustion. Windows 11 x64 (build 26200), MSVC 19.51.36257 / toolset 14.51.36231,
MSVC STL, CMake 4.3.2 and Ninja: Debug and Release builds passed. The five tests
`module.system`, `module.process`, `module.context`, `module.manager_faults`, and
`module.debug` passed in both configurations (Debug 61.47 s; Release 53.12 s).
After strengthening the failure-classification assertions, the final Debug
`module.system` also passed (12.16 s); Release includes those assertions.
Linux/macOS execution of this new policy remains pending; prior platform evidence
for other features is unchanged. These are targeted tests, not a full-suite run.

**驗證（2026-11-01）：** `module.system` 涵蓋命名／生命週期保護、實際 crash、啟動／spawn 失敗限流、
自動恢復、正常完成與待重啟時關閉；`module.manager_faults` 驗證 MID 耗盡。
Windows 11 x64、MSVC 19.51.36257／工具集 14.51.36231、MSVC STL、CMake 4.3.2／Ninja：
Debug、Release 建置與上述五組測試皆通過，分別 61.47s／53.12s。
補強失敗分類斷言後，最終 Debug `module.system` 再次通過（12.16s）；Release 已包含該斷言。
這輪為針對性驗證，未跑全測試套件；新增政策的 Linux／macOS 執行仍待驗證，未否定既有平台紀錄。

<a id="命令與後續擴充"></a>

## Commands and future extensions / 命令與後續擴充

Central proxies module_interface(args)/module_autoComplete(args) through Socket. Only one unanswered command per Module is accepted; another returns ModuleSystem::Busy. Timeout means unknown outcome, not non-execution/cancellation, and never retries automatically. Restart/disconnect ends unanswered old-session waits; valid received replies still belong to their original waiter. Timed-out requests keep Busy until a late reply or process exit; late replies release Busy without reaching departed callers. IDs/domain/operation are validated. Command/completion/micro-program APIs use Common Result and unified Shell diagnostics. Interactive Shell waits asynchronously so keyboard remains responsive; scripts stay synchronous. wait_started uses startup deadline plus one second; timeout does not cancel background startup.

既有 `module_interface(args)` 與 `module_autoComplete(args)` 的呼叫已由中央代理經 Socket 送到子程序。
中央每個模組同時只接受一個等待回覆的請求；忙碌時回報 `ModuleSystem::Busy`。
逾時表示結果未知，不表示指令沒執行或已取消，不自動重送。
重啟／斷線會結束尚未收到回覆的舊會話等待；已收到的有效回覆仍交付原等待者。逾時後保留未完成請求的 Busy 狀態，直到收到其遲到回覆或程序退出；
遲到回覆不交付已結束的呼叫，但會釋放 Busy。回覆帶 request ID 並核對 domain／operation。
`call_*_interface`、補全與 micro-program 介面均使用 common Result；Shell 顯示統一錯誤文字。
互動 Shell 在工作執行緒等待啟動／命令／補全，鍵盤仍可用；既有腳本入口維持同步。
`wait_started` 依模組啟動期限加一秒等待 Ready；逾時不隱含取消背景啟動。

<a id="module-v3-協定"></a>

### Lifecycle, command, and error protocol / 生命週期、命令與錯誤協定

Current bootstrap is --vinc-module-v18, with debug flag 0/1 and notification name after Plugin path. Rebuild central/Host together; no old-bootstrap adapter exists. Socket numeric Error envelopes use version 1 below. Outer Control Channel frame remains v1; these are separate protocol version boundaries.

目前程序啟動標記為 --vinc-module-v18，在 Plugin 路徑之後帶本次啟動的 debug 旗標（0／1）及通知名稱。中央與 Host 須一同重建，不提供舊 bootstrap 轉接。下述 Socket 數字 Error envelope 為 version 1；外層 Control Channel frame 仍是 v1。這些是各自獨立的版本邊界。

- Lifecycle Domain = 1: Ready Event = 1 (approved name, complete flag and command catalog), Stop Event = 2 (empty), RegisterName Request/Response = 3 (request ID = 1, proposed name).
- RegisterName/Execute/Complete responses begin with u32 tag 0 for success or 1 for failure. Successful bodies are name string, a versioned command reply, or argument string list. Failure contains numeric Error: current domain must be ModuleSystem, with causes from other domains allowed.
- Command Domain = 2: Execute = 1, Complete = 2; requests contain argument lists. Unsupported operations return UnsupportedOperation; hook failures are not application integers.
- Lifecycle ReportFailure Request/Response = 4 uses IDs increasing from 2. Request is u32 role (0 primary, 1 cleanup) plus Error; central saves it and acknowledges with an empty response. config::module_error_report_timeout defaults to 500 ms. Watchdog stop deadlines take precedence; diagnostics never extend stop grace.
- Error header: u32 version = 1, record count 1..16, flags 0/1 (1 indicates omissions). Each record contains 32-bit domain/code/operation/native source and 64-bit native value. All fields use big endian, preserving signed bits; never copy C++ layouts. Reject truncation, trailing bytes, unknown format versions/flags, or invalid counts. Preserve unknown numeric codes. Receivers retain recent/deepest causes within local capacity and mark omissions; wire limits do not vary with local settings.

- Lifecycle Domain=1：Ready Event=1（已核名的名稱、完整性旗標與命令目錄）、Stop Event=2（空 payload）、
  RegisterName Request/Response=3（request ID=1）。Request 帶提案名稱。
- RegisterName、Execute、Complete 的 Response 先放 u32 tag：0 成功、1 失敗。
  成功 body 分別是名稱字串、帶版本的命令回覆、參數字串序列。
  失敗 body 為下述數字 Error；目前層必須是 ModuleSystem，底層原因可來自其他 domain。
- Command Domain=2：Execute=1、Complete=2，Request payload 仍是參數序列。
  不支援的操作回報 `UnsupportedOperation`；hook 失敗不會被解讀成應用結果整數。
- Lifecycle ReportFailure Request/Response=4。Request ID 從 2 遞增；payload 是
  u32 role（0 主要故障、1 收尾故障）＋Error。中央保存後回傳同 request ID 的空 Response。
  子程序等待確認最多 `config::module_error_report_timeout`（預設 500ms）；watchdog
  的停止期限仍優先，不會為了診斷延長程序停止寬限。
- Error header 是 u32 version=1、u32 record count（1..16）、u32 flags（0 或 1，1 表示省略）。
  每個 record 是 domain/code/operation/native source（各 32 bits）及 native value（64 bits）。
  所有欄位 big endian；有號值保留位元表示。禁止直接複製 C++ Error 布局。
  截斷／多餘 bytes、未知格式版本／flags、非法筆數均拒絕；未知數字代碼原樣保留。
  接收端依本地容量保留近因與最深原因，必要時標記省略；wire 上限不隨本地設定改變。

[Shared Memory Message Bus](../message_bus/README.md) is available through inherited context.`advertise<T>()`/`subscribe<T>()` from on_start, not construction/on_name. Watchdog routes Domain 3 controls; central BusManager owns registration/shared areas on another thread. Local message payloads stay in shared memory; confirmed OS exit precedes reader/history reclamation. Framework wiring calls ModuleManager::create(limits, host_executable); pass message_bus::Limits{} for default Bus budgets and always supply the absolute Host path. messageBusExample demonstrates cross-process exchange. Context pump dispatches subscriptions. [VINC to VINC](../VINC_TO_VINC.md) can forward ordinary Topics across hosts. Dedicated Topics stay within the App.

[Shared Memory Message Bus](../message_bus/README.md) 已接上：在 `on_start()`／後續工作
使用繼承的 `context.advertise<T>()`／`subscribe<T>()`，建構與 on_name 尚未開放服務。
Module watchdog 統一路由 Message Bus Domain=3 的控制訊息；中央另有 BusManager 執行緒管理註冊與共享區。
本機訊息資料走共享記憶體，中央確認子程序退出後才清除其 reader 占用與發布歷史。
框架以 `ModuleManager::create(limits, host_executable)` 配置 Message Bus 容量；
傳入 `message_bus::Limits{}` 使用預設容量，Host 絕對路徑仍須明確提供。
`messageBusExample` 提供可操作的跨程序發布／接收範例。
訂閱 callback 由 Context pump 派送。一般 Topic 可選用 [VINC to VINC](../VINC_TO_VINC.md) 跨機傳送，專線限同一 App。

<a id="驗證"></a>

## Validation history / 驗證

Root CTest runs control.channel/module.process/module.shell. Process cases cover concurrent naming, distinct PIDs, commands/completion, Unicode arguments, stop hooks, crash isolation, blocked commands/startup, startup failures, both heartbeat directions, central loss, restart bounds, and name reuse. OSAL owns children and CTest bounds execution, including exceptional cleanup. On 2026-10-02 Windows x64/MSVC full Debug/Release builds and 25 suites each passed. Naming cases include one winner, reserved/invalid rejection before on_start, stuck/throwing/crashing on_name, unnamed MID stop, restart name retention/new MID isolation, OutputHub name handoff, distinct ModuleType launch versus Module command/completion, and Snapshot identity. This record contains no native Linux/macOS or performance validation.

`control.channel`、`module.process` 與 `module.shell` 由根專案 CTest 執行。程序測試涵蓋同時命名、
獨立 PID、virtual 命令與參數補全、Unicode 參數、正常停止 callback、crash 隔離、
命令卡住、初始化卡住、啟動失敗、雙向 heartbeat 中止、中央斷線、重啟上限與名稱重用。
測試透過 OSAL 管理子程序，CTest 有總時間上限；正常及例外路徑都要求回收已啟動子程序。
2026-10-02：Windows x64、MSVC 工具鏈，完整專案 Debug／Release 建置成功，
兩種組態各 25 套 CTest 全通過。程序驗證包含同名競爭只核准一個、保留字／非法名稱拒絕、
拒絕後不進入 `on_start`、命名 hook 卡住／例外／crash、未命名程序以 MID 停止，
以及重啟等待期間保留名稱、新 MID 與舊 MID 隔離。OutputHub 名稱交接另有事件與文字輸出測試。
命名遷移另驗證 ModuleType 啟動入口與 Module 命令／補全入口沒有混用、
種類登記與已啟動模組的查詢，以及 Snapshot 的 `module_type`／`mid`／generation 對應。
後續各平台建置與行為驗證見[平台報告](../../../README.md#validation-and-limits)；本段沒有進行效能量測。

2026-10-03 readability pass: Windows x64/MSVC full Debug/Release builds and 25/25 suites each passed (79.83/40.44 seconds), covering lifecycle, Control, Bus, Shell/Socket/Tcl. Scenarios/wait values were unchanged. Linux/macOS were not run.

2026-10-03 可讀性整理後：Windows x64／MSVC 的完整 Debug、Release 建置成功，
各 25／25 套 CTest 通過（Debug 79.83 秒、Release 40.44 秒）。
驗證包含 Module 程序生命週期、Control Channel、Message Bus 與 Shell／Socket Shell／Tcl 整合。
本輪未更動測試情境與既有等待值；Linux／macOS 仍未執行。

2026-10-04 entry/examples pass: VincModule.cmake and apps/vinc/CMakeLists.txt use readable multiline catalog templates; examples/hooks were expanded without changing registration order, naming-argument consumption, or exception policy. Windows Debug/Release builds and shell.console/module.shell/message_bus.shell passed in both. [Application README](../../../apps/vinc/README.md) records CLI comparisons/limits.

2026-10-04 中央入口／範例收尾：`cmake/VincModule.cmake` 與 `apps/vinc/CMakeLists.txt`
已改用可閱讀的多行 catalog 模板；Module 範例與本頁 hook 範例也已展開。
註冊順序、命名參數消耗及例外政策保持原樣。Windows Debug／Release 建置通過，
兩種組態各通過 `shell.console`、`module.shell`、`message_bus.shell`；
CLI 前後比對與限制見 [中央程式 README](../../../apps/vinc/README.md)。

2026-10-04 naming pass: directory became module_system and domain ModuleSystem = 3; CMake/docs followed. Windows Debug/Release builds and 13 related Common/Module/Bus/Shell/SDK CTests each passed. Debug catalog initially lacked MSVC environment; it passed after environment setup. Other suites and Linux/macOS were not rerun.

2026-10-04 元件命名整理：目錄改為 `module_system`，錯誤分類改為
`ErrorDomain::ModuleSystem = 3`，同步更新 CMake 接線與文件引用。
Windows x64／MSVC Debug、Release 完整建置通過；各組態的 13 項相關 CTest
（Common error、Module、Message Bus 整合、Shell 與 SDK）均通過。
Debug catalog 測試首次因缺少 MSVC 環境失敗，補齊工具鏈環境後重跑通過。
本次未重跑其餘測試；Linux／macOS 未驗證。

<a id="統一錯誤與建立契約"></a>

## Unified errors and creation contracts / 統一錯誤與建立契約

2026-10-04: Windows x64/MSVC full Debug/Release builds, standalone public-header compilation, and 33/33 CTests each passed (74.25/68.89 seconds). module.error_protocol covers numeric causes, unknown codes/native sources, malformed formats, and local capacities. Real children cover hook failure versus negative results, separate primary/cleanup reports, retained previous MID after restart, pre/post-send semantics, dependency factories, and stop. After compiled factory registration became Result, both builds were repeated; Debug reran four Module/Bus process cases (22.66 seconds), while Release 33/33 already included that final change. No Linux/macOS or exhaustive allocation/thread-creation fault injection.

2026-10-04 本輪驗證：Windows x64／MSVC 完整 Debug、Release 建置成功，公開標頭
獨立編譯通過；完整 CTest 各 **33/33**（Debug 74.25 秒、Release 68.89 秒）。
新增 `module.error_protocol` 驗證數字原因鏈、未知代碼／原生來源、格式拒絕與不同本地容量。
真實子程序測試涵蓋 hook 失敗與負數應用結果的區別、主要／收尾故障分離、上一筆故障 MID
在重啟後保留、送出前／後失敗語意、依賴 factory 失敗及正常停止。
最後將編譯模組工廠註冊改為 Result 後，兩種組態重新建置；Debug 另重跑 4/4 項
Module／Message Bus 程序相關測試（22.66 秒），Release 的上述 33/33 為此調整後的完整驗證。
Linux／macOS 未建置或執行；未注入 OS 執行緒建立失敗及所有記憶體配置失敗點。

```cpp
// Framework-owned composition only; host_executable is the validated App path.
auto created = vinc::ModuleManager::create(vinc::message_bus::Limits{}, host_executable);
if (!created) {
    std::cerr << vinc::error_to_string(created.error()) << '\n';
    return;
}
auto manager = std::move(*created);
// Construct Shell with *manager; destroy Shell before manager.
```

Manager has neither default construction nor get singleton. It returns ownership only after services/private Socket directory/supervisor succeed; RAII rolls back partial acquisition. Shell injects it explicitly. MID exhaustion, name conflict, capacity, shutdown, startup, and connection failures have numeric codes, not string classifications. ErrorDomain::ModuleSystem enums live in vinc::module_system at `<vinc/module/error.hpp>`; static catalog providers do not depend on runtime.

Manager 移除預設建構與 `get()` singleton。服務、私有 Socket 目錄與 supervisor
都建立成功後才回傳 owner；失敗時以 RAII 回收已取得資源。Shell 需要明確注入 Manager。
MID 耗盡、名稱衝突、容量不足、關閉中、啟動／連線失敗有各自代碼；不靠字串判斷。
錯誤分類為 `ErrorDomain::ModuleSystem`，enum 位於 `<vinc/module/error.hpp>` 的
`vinc::module_system`；靜態 catalog provider 不依賴 runtime。

on_name/on_start/on_stop/module_interface/module_autoComplete return `Result<string>`, `Result<void>`, `Result<void>`, `Result<CommandReply>`, and `Result<vector<string>>` respectively. Hook failures become HookFailed with causes; exceptions become HookException, allocation failures ResourceExhausted, without sending what() strings. Once on_start was entered, on_stop is attempted even after expected failure/exception. Factory/name failures never enter that lifecycle. A command-hook failure does not automatically terminate the Module.

BaseModule 的 `on_name`、`on_start`、`on_stop`、`module_interface`、`module_autoComplete`
分別回傳 `Result<string>`、`Result<void>`、`Result<void>`、`Result<CommandReply>`、
`Result<vector<string>>`。hook 回傳失敗會包成 `HookFailed` 並保留原因；使用者例外在
hook 邊界轉成 `HookException`，配置失敗轉成 `ResourceExhausted`，不傳送 `what()` 字串。
`on_start` 已被呼叫時，預期失敗／hook 例外後仍執行 `on_stop`；factory 或名稱登記失敗
不會執行尚未開始的生命週期。命令 hook 失敗不會自動終止模組。

`Result<CommandReply>` carries application results, including negative values such as -111. Before admission, Timeout/Cancelled means this request was not queued. After admission, TimeoutOutcomeUnknown/CancelledOutcomeUnknown preserves uncertainty, with no resend or early Busy reset. Failed waiting cannot prove whether execution occurred. A received valid reply wins over simultaneous stop.

`Result<CommandReply>` 的整數是應用結果；包含 -111 等負數也可為成功的 value。
送出前的 `Timeout`／`Cancelled` 表示此次未排入請求；送出後則回報
`TimeoutOutcomeUnknown`／`CancelledOutcomeUnknown` 等結果未知分類，不重送、不提早清除 Busy。
命令本身是否執行，不能從等待失敗推斷。已收到有效回覆時，即使同時要求停止仍交付該回覆。

ModuleSnapshot.last_failure and cleanup_failure each hold {mid, error}; the first primary fault per MID is retained separately from cleanup. Restart keeps prior diagnostics, distinguishable by MID; last_exit stores OS exit independently. stop_module/wait_shutdown success means confirmed exit/reclamation, not absence of historical hook faults. Inspect snapshots for reasons; Shell shutdown still waits for real exit.

`ModuleSnapshot.last_failure` 與 `cleanup_failure` 各保存 `{mid, error}`：同一 MID
第一次主要故障不被連帶錯誤覆寫；收尾故障另外保存。成功重啟不清掉上一筆故障，
可由診斷的 MID 和目前 MID 區分。OS 退出狀態另外保存在 `last_exit`。
`stop_module`／`wait_shutdown` 的成功表示已確認退出／完成回收，不把歷史 hook 失敗
當成永遠無法關閉；需要查看原因時讀取 snapshot。Shell 的完整關閉仍等待實際程序退出。

<a id="待處理事項"></a>

<a id="control-record-retention"></a>

[Module lifecycle acceptance / 歷史診斷與並行驗收](MODULE_LIFECYCLE_VALIDATION.md)
covers same-name rejection, independent startup receipts and resource pressure.

## Outstanding issues / 待處理事項

<a id="macos-process-start"></a>

- macOS Debug 的 [`module.process`](tests/module_tests.cpp) 曾在
  `call_module_type_interface` 啟動 `adapterModule` 並等待結果時失敗，原因未明。
  [首輪與複驗](../sdk/MACOS_ENTRY31_VALIDATION.md#module-process)未證實可穩定重現。
  再現時保留原期限，擷取 Manager 啟動、Host 就緒、退出與 Log 收尾各階段的狀態及時間。

- [Notification coalescing](PUMP_READINESS_VALIDATION.md#coalescing) remains test-only.
  [Burst traces](PUMP_READINESS_VALIDATION.md#burst-backlog) put most tail latency before admission
  on Windows and in the ready queue on WSL2. [Thread measurements](PUMP_READINESS_VALIDATION.md#receiver-scheduling)
  show CPU contention and sensitivity to burst timing. [MMDD offline tests](PUMP_READINESS_VALIDATION.md#mmdd-offline)
  isolated a fixed sleep in the demo. Measure current traffic with the window open and check
  the eight-receiver WSL2 publishing delay on native Linux. [Shutdown diagnostics](PUMP_READINESS_VALIDATION.md#shutdown-correlation)
  occurred only in the two deliberately abnormal cases.
- [合併通知](PUMP_READINESS_VALIDATION.md#coalescing)在 4,000 Topic 八端突發時提高單筆 p99。
  [分段追蹤](PUMP_READINESS_VALIDATION.md#burst-backlog)顯示 Windows 主要等入列，WSL2 主要等取件。
  [執行緒量測](PUMP_READINESS_VALIDATION.md#receiver-scheduling)確認存在 CPU 競爭，發布節奏也會影響結果。
  [MMDD 離線對照](PUMP_READINESS_VALIDATION.md#mmdd-offline)已確認示範迴圈固定睡眠的影響。
  待測現行開窗流量與處理成本，並在原生 Linux 複核 WSL2 的八端發布落後。[停止診斷](PUMP_READINESS_VALIDATION.md#shutdown-correlation)
  已確認只出現在刻意製造的兩種異常退出案例。

<a id="windows-admission-sharing"></a>

**App recovery.** [Per-App journals](INSTANCE_JOURNAL.md) replace the global owner
scan. [Windows and WSL integration](INSTANCE_JOURNAL_VALIDATION.md#stage-3) covers
Bus restart, Context scale and the relocated Recorder. See [regression and
costs](INSTANCE_JOURNAL_VALIDATION.md#stage-4) for initial failures and retries.
Native macOS covered crash recovery, concurrent admission, history and relocated Recorder turnover on [entry 30](../sdk/MACOS_ENTRY30_VALIDATION.md).

**App 復原。** Windows 與 WSL 已完成跨 App 收發、並行復原及搬移後錄製驗收。
[完整紀錄](INSTANCE_JOURNAL_VALIDATION.md#stage-4)保留規模測試異常、重跑與成本對照。
macOS 的中斷回收、並行排他、歷史前綴及搬移 Recorder 換代，見[本版實測](../sdk/MACOS_ENTRY30_VALIDATION.md)。

**Context scale (2026-12-15).** The Debug two-worker probe stopped during sparse
delivery once on each platform. The earlier runner lacked delivery counts on
failure. Preserve the updated diagnostics and collect per-Topic cursor and
overwrite counts after pump quiescence if it recurs. See the
[scale and teardown observations](INSTANCE_JOURNAL_VALIDATION.md#stage-4).
兩平台都曾在 4,000 筆訂閱、10 個活躍來源的 Debug 雙 worker 階段中斷。
下次須保留逾時當下的交付數，停止 pump 後查核各來源游標及覆蓋量。

**Local socket path length.** On Windows, a deep TMP or TEMP can prevent Host
startup. The Manager appends a private directory and socket name. The full
UTF-8 path must fit `sun_path` including its terminator. Keep the temporary root
short. A follow-up could report the required and available byte counts at bind.

**本機端點長度。** Windows 暫存根目錄太深仍可能使 Module 啟動失敗。
`reserve_socket_directory()` 加上目錄和檔名後，實測 107 bytes 可用、108 bytes 被拒。
測試已縮短暫存路徑。正式診斷仍只有 `BindListener ← InvalidArgument / BindSocket`，
後續可補上端點長度與上限。

### Parallel image test diagnostics (2026-12-15)

One Windows Release run of `module.parallel_images` reported `NotRunning` during
`command()`. Thirty isolated repeats and a repeat of the full focused selection
passed. The fixture uses Eager. The original exit cause is unknown. See the
[Bus regression record](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-3).

WSL Debug 也出現過一次同樣的命令錯誤。[4.4 受控驗證](PUMP_READINESS_VALIDATION.md#hot-progress)
確認測試會把 Worker 合法送出的 RPC 誤認為被拒呼叫所占的名額。已隔離這兩個動作，
保留期限與斷言。`tests/parallel_tests.cpp` 現在會在命令失敗時輸出子程序診斷、
主要故障、收尾故障與退出狀態。兩次原始紀錄均不足以確定原因，若再發生請保留這些資訊。

### GCC Release diagnostic follow-up (2026-11-17)

Central-wakeup stage-three WSL Release builds report `-Wdangling-pointer` in
`record_failure()` at the assignments from local `now` to `Record::stop_deadline`.
Those assignments predate this change. Both fields are steady-clock time-point
values; code review finds no retained reference to the local value. The related
tests pass, but the compiler diagnostic has not been reduced to a standalone case.
Next step: isolate the optimized GCC 13.3 case before classifying or suppressing
the warning; do not change failure deadlines solely to silence it. Evidence:
`build/control-wakeup-stage3/wsl-release/{build,closure-build}.log`.

WSL Release 在既有 `record_failure()` 值複製處發出懸空指標警告；目前沒有確認
實際生命週期缺陷。需另做最小重現，不能直接當作已證實誤報或修改故障期限語意。

### Parallel pump cost follow-up / 多執行緒 pump 成本後續

Fresh installed SDK and Windows/WSL cost validation are recorded in
[acceptance](PARALLEL_PUMP_VALIDATION.md#stage-4-acceptance). Later [Mac acceptance](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md) includes the native cost matrix. The
[cost report](PUMP_COST_VALIDATION.md) documents recurring empty Topic batch work
and worker wakeups as profiling candidates; measurements do not attribute all
idle cost to them. Windows short CPU samples cannot quantify a precise worker
increment. See [current measurements](CONTEXT_CAPACITY_VALIDATION.md#stage-4)
for 4,000 idle subscriptions, sparse traffic and bursts. Zero workers remains the default.

SDK／搬移與成本已有 Windows／WSL 及上述 Mac 原生證據。空 batch／喚醒值得後續 profile，
新版已補 Windows／WSL 實測，不能以短時間的 Windows CPU 零值宣稱沒有成本。

### Context regression intermittency (2026-11-10) / Context 偶發驗收失敗

During parallel-pump stage-4 validation, Windows Debug `module.context` failed
once after `finish` and `batch`, in the following `loss` case, with
`ModuleNotFound / WaitRunning`. A Log shutdown diagnostic also reported native
10054; its relationship to the failure is unknown. The original test printed
neither the retained MID nor its primary/cleanup failure before `wait_started`
threw, so the original cause cannot be reconstructed from that log.

The unchanged case passed alone; after adding diagnostics (no changed assertions,
timeouts or Runtime behavior), ten consecutive runs passed in 151.83 s. The
[subsequent investigation](CONTEXT_SHUTDOWN_INVESTIGATION.md) now reproduces a
real Host teardown race: RuntimeGuard retires Bus before joining its receiver;
an in-flight NotificationRoutesChanged is rejected as Protocol and causes exit
72, restart, then an obsolete-MID lookup. Diagnostic Host/Bus copies confirm
receive-after-close while finished is already set. **Stage 2 repairs this order:**
after existing cleanup/completion exchanges, RuntimeGuard cancels adapter waits,
publishes finished, requests stop and joins the watchdog before retiring Bus/Session.
No watchdog-required mutex is held across join. Adapters and Plugin code remain
alive; real faults and existing stop deadlines are preserved. Closed Bus receive
now reports Closed, while malformed input remains Protocol.
The [staged repair contract](CONTEXT_SHUTDOWN_FIX.md) and
[repair evidence](CONTEXT_SHUTDOWN_INVESTIGATION.md#stage-2-repair-validation) record
9/9 focused tests and 10/10 controlled repetitions on each of Windows Debug and
WSL Release. A Windows old-order mutation fails with receive-after-close / exit 72.
Success-case tests disable retries and inspect the first generation before MID
queries. Stage 3's broader results are recorded in the
[shutdown regression report](CONTEXT_SHUTDOWN_VALIDATION.md). Native Mac C++
Host/Context Debug/Release acceptance is complete in the
[Mac report](MACOS_CONTEXT_SHUTDOWN_VALIDATION.md); the
[handoff checklist](MACOS_CONTEXT_SHUTDOWN_VALIDATION.md) remains a reproduction guide.
Source Python/GIL and SDK-only acceptance remain separate follow-ups.
Original logs remain preserved; their missing internal cause cannot be recovered
retrospectively with certainty.

第四階段 Windows Debug 首輪 `module.context` 在 `loss` 案例出現一次
`ModuleNotFound / WaitRunning`；同份 log 的 native 10054 與它是否相關尚未確認。
補診斷後曾連續十次通過；後續隔離調查已重現 Bus 先關閉、watchdog 尚在派送通知的
收尾競爭，造成 exit 72／重啟，再被舊 MID 查詢遮住原故障。第二階段已改成先 join
watchdog，再關閉 Bus／Session；已關閉與畸形封包分別回報 Closed／Protocol。
正常完成測試不再自動重啟，先檢查原 MID 與退出／故障紀錄。Windows Debug／WSL
Release 各 9/9 針對性測試、10/10 受控重跑通過，Windows 舊順序對照確實失敗。
不拉長期限、不吞掉真正故障；Windows／WSL 原始完整回歸與後續 Mac C++ Host／Context
Debug／Release 原生結果分別見上述報告，來源 Python 及乾淨 SDK 專項仍留後續階段。
原始偶發紀錄的證據限制保留，詳細步驟見 [修復契約](CONTEXT_SHUTDOWN_FIX.md)。

<a id="plugin-遷移後的限制"></a>

### Limitations after Plugin migration / Plugin 遷移後的限制

- Matching-build ABI, native discovery/hot loading, and central version checks retain the limitations above.
- Source-build Plugin catalogs still use absolute paths. App self-launch is implemented;
  installed SDK relocation is documented in [INSTALL.md](../sdk/INSTALL.md).
  Standalone Host build/export/copy wiring is removed; remaining deployment and
  integration validation follows the [single-executable plan](../../../apps/vinc/SINGLE_EXECUTABLE.md).
- Loader static constructors run before bridge injection and can only use fallback termination; static destructors after clearing also lack guaranteed fatal reports.
- Native load/unload executes arbitrary Plugin code without portable timeouts. Central startup/stop supervision terminates stuck Hosts; this is not a malicious-code sandbox.

- 相同建置 C++ ABI、自動掃描／熱載入與中央版本檢查的限制見上方建置邊界。
- Source-build Plugin catalog 仍使用絕對路徑；App 自我啟動已實作，安裝式 SDK 搬移驗證見
  [INSTALL.md](../sdk/INSTALL.md)。獨立 Host 建置／匯出／複製接線已移除，剩餘部署及
  整合驗證見[單一執行檔計畫](../../../apps/vinc/SINGLE_EXECUTABLE.md)。
- 載入器執行的 static constructor 早於 bridge 注入，只有 fallback termination；
  清除 bridge 後的 static destructor 同樣不保證有 fatal report。
- 原生載入／卸載可能執行任意 Plugin 程式碼，無 portable timeout；中央的啟動／停止
  監督負責終止卡住的 Host。這不構成對惡意 native Plugin 的安全沙箱。

<a id="runtimeservices-bridge-與後續整合2026-10-06"></a>

### RuntimeServices bridge and subsequent integration (2026-10-06) / RuntimeServices bridge 與後續整合（2026-10-06）

Host injects a minimal process runtime table during Plugin initialization. Normal services use Context; Context-free contract fatal paths use Host-owned report state through the bridge without depending on Context. Bridge/runtime wiring and real two-DLL validation are implemented. Production Host/Plugin loading and dynamic Module libraries were subsequently integrated; see build boundaries and validation below.

使用者提出由 Host 在 Plugin 初始化時注入最小 process runtime service table；
一般 Module 服務走 Context，無 Context 的 contract fatal 路徑只經 bridge 使用
Host 擁有的故障回報狀態，不反向依賴 Context。本輪已完成 bridge 與現有 Runtime 接線，
以及真實雙 DLL 驗證，詳見下方；正式 ModuleHost／Plugin 載入與 Module 動態庫接線已加入，見上方建置邊界及下方驗證紀錄。

**Existing behavior and staged handling:** ContractReportStorage::report_and_exit() in src/contract_report.cpp waits indefinitely while another writer is writing, to preserve its first diagnostic. A stuck first writer prevents later fatal callers from exiting themselves. Stalled/reentrant tests reproduce this; central bounded fatal supervision below handles it. Incomplete reports are an accepted limitation, not a universal report/exit guarantee. Unbound/invalid/returning callbacks fall back to _Exit(77), bypassing user terminate handlers. Ordinary initialization failures still use Result.

**既有行為與分階段處理：** `src/contract_report.cpp` 的
`ContractReportStorage::report_and_exit()` 在另一個 writer 處於 writing 時無限等待，
原意是保住第一筆完整診斷。若第一位 writer 停滯，後續 fatal 呼叫也無法自行終止；
本輪以停滯及同 thread 重入測試重現，並接上中央有界監督，見下方「Fatal 退出監督」。
回報可能不完整是已接受的限制；不能沿用原有 callback 宣稱所有環境都必定回報及退出。
未綁定、失效或 callback 返回的 fallback 已依使用者決策改成 `_Exit(77)`，
不再呼叫使用者 terminate handler；一般初始化失敗仍使用 Result。

**Child disconnection remains independent:** watch_central() invokes watchdog_failure() on channel loss. Central fatal grace does not make the child wait; this can interrupt an uncommitted writer. Source review confirms this existing policy, without a real disconnect-injection test in that pass. Additional child-side grace requires a separate bounded policy that still prevents orphan Modules when central dies; do not simply disable watchdog.

**子程序失聯退出仍是獨立限制：** `runtime/module_runtime.cpp::watch_central()` 在
通道失聯時透過 `watchdog_failure()` 退出。中央保留 fatal 寬限，不等於子程序也會等待；
此路徑仍可能中斷尚未提交的 writer。這是來源審查確認的既有政策，本輪未修改，也未以
實機斷線注入驗證。若未來要求失聯後仍保留回報時間，須另行確認子程序的有界等待政策，
同時維持中央真的死亡時不留下無限存活的 Module；不可直接停用 watchdog。

Historical Chromium comparison, inspected 2026-10-06: Crashpad delegates dump capture/writing to an external handler to reduce damaged-process work. The examined Windows first exception handler notifies the handler, waits 60 seconds, then terminates; concurrent handlers wait for process termination. This is one Windows-path policy, neither a cross-platform hard guarantee nor guaranteed dumps, and does not approve adding Crashpad here. Sources: [design](https://github.com/chromium/crashpad/blob/main/doc/overview_design.md), [Windows client](https://chromium.googlesource.com/crashpad/crashpad/+/refs/heads/main/client/crashpad_client_win.cc).

Chromium 對照：Crashpad 將 dump 擷取／寫檔交給獨立 handler process，減少在
受損程序內執行的工作。2026-10-06 查閱的 Windows client 實作中，第一個
exception handler 通知外部 handler 後等待 60 秒，再自行終止；其他同時進入的
thread 等待程序被終止。這是該 Windows 路徑的策略，並非全平台硬期限或必有 dump
的保證，也不表示本專案已決定引入 Crashpad。
參考：[Crashpad 設計](https://github.com/chromium/crashpad/blob/main/doc/overview_design.md)、
[Windows client 原始碼](https://chromium.googlesource.com/crashpad/crashpad/+/refs/heads/main/client/crashpad_client_win.cc)。

- **Confirmed limitation: diagnostics are not guaranteed delivery.** Runtime adds bounded acknowledgments for primary/cleanup reports. Crash, disconnection, OS kill, exhausted stop grace, or allocation failure may prevent delivery. Central retains observed channel/exit information rather than guessing a root cause from exit 70. Ordinary Result failures before connection only print local error_to_string diagnostics; no bootstrap IPC fallback exists. Bound contract failures use dedicated shared records below. More complete forensics/persistent crash reporting requires a separate design.
- **Resolved dependency issue (2026-10-05):** Bus Detach allocation/send failure no longer interrupts exit reclamation. Cross-topic Reader cleanup, budgets, and capacity reuse have fault tests; see [Bus review](../message_bus/README.md#2026-10-05-重審修正註冊回滾與退出回收).

- **已確認限制：故障診斷交付不是絕對保證。** `src/runtime/module_runtime.cpp` 已增加
  主要／收尾故障的有界確認回覆。突然 crash、已斷線、OS 強殺、停止期限用盡、配置耗盡
  仍可能來不及交付；中央保留可觀察的通道原因與實際退出狀態，不由 exit 70 猜測根因。
  建立控制連線前的一般 Result 失敗仍以本機 `error_to_string()` 輸出，尚無跨程序 bootstrap
  錯誤備援；已完成 reporter 綁定後的 contract violation 則使用下方專用共享紀錄。
  目前保留此限制；需要更完整故障鑑識時，另討論持久診斷管道與 crash report。
- **已修正的相依問題（2026-10-05）：** Message Bus 的 Detach 通知配置／送出失敗
  已不再中斷退出回收；跨 topic Reader 清理、預算及名額重用已有故障測試。
  範圍與限制見 [Message Bus 重審修正](../message_bus/README.md#2026-10-05-重審修正註冊回滾與退出回收)。

<a id="2026-10-05-module-system-重審修正"></a>

### Module System review fixes (2026-10-05) / 2026-10-05 Module System 重審修正

This pass fixed four confirmed issues and updated OSAL observation/control contracts:

本輪修正四項已確認問題，並同步更新 OSAL 的觀察／控制契約：

**English**

1. **Safe termination after observation failure.** record_failure no longer keeps extending stop deadlines. OSAL retains retryable native ownership and returns real exit after recovery; lost ownership forbids bare-PID termination. tick reads observation_error before cleanup, retaining an earlier fault even if observation recovered between passes. Primary and termination/cleanup faults stay separate; no ExitStatus means no Reader reclamation. See [OSAL ownership](../osal/README.md#所有權與回收).
2. **Scoped command waiters.** CommandWaiter detaches on return/unwinding. Pre-queue send bad_alloc clears pending; exceptions/wait failure after admission retain pending until late reply/exit. Existing STL exceptions may propagate, without automatic resend.
3. **Received replies belong to their request.** retire_command retains completed replies with waiters across exit/generation reset. New commands wait for old waiters; IDs/operation/generation are checked. Waiters deliver completed results before considering generation changes, never to another request.
4. **Stop hooks do not depend on diagnostic allocation.** run_started_hooks owns the entered lifecycle. Dispatch/Ready allocation failures become existing ResourceExhausted/SupervisorFailed errors. Failed reporting neither masks primary faults nor skips one on_stop attempt; primary/cleanup reports are independent. Factory/naming failure never enters this lifecycle; watchdog _Exit, OS kill, or crash can still interrupt cleanup.

**繁體中文**

1. **觀察失敗仍可安全終止。** `record_failure()` 不再把停止期限一再往後移。
   OSAL 保留可重試的 native owner，觀察恢復後交付真實退出狀態；所有權失去時禁止裸 PID 終止。
   `tick()` 在回收前讀取 `Process::observation_error()`，即使 OSAL 已在兩輪檢查之間恢復，
   仍保存先前原因。主要故障與終止／回收故障維持分開；沒有 ExitStatus 就不清 Bus Reader。
   詳見 [OSAL 所有權與回收](../osal/README.md#所有權與回收)。
2. **命令等待者以作用域管理。** `CommandWaiter` 在正常回傳與例外展開時都解除 waiter。
   `Session::send()` 的 bad_alloc 發生於排入前，清掉 pending；成功排入後的例外／等待失敗
   保留 pending，直到遲到回覆或真正退出才解除 Busy。既有 STL 例外仍可傳播，沒有自動重送。
3. **已收到的回覆屬於原請求。** `retire_command()` 在退出與 generation 重設時保留仍有
   waiter 的完成回覆；新命令須等原 waiter 離開。回覆核對 request ID、operation 與 generation，
   等待端先交付已完成結果，再判斷 generation 變更；舊結果不交給新命令。
4. **停止 hook 不依賴診斷配置成功。** `run_started_hooks()` 管理開始後的生命週期。
   框架 dispatch／Ready 配置例外轉成既有 ResourceExhausted／SupervisorFailed；
   故障回報失敗不覆蓋主因，也不跳過一次 `on_stop()`。主要／收尾報告各自嘗試。
   factory／名稱登記失敗不進入此生命週期；watchdog 的 `_Exit`、OS 強殺、程序 crash 仍可能中斷收尾。

<a id="故障驗證邊界"></a>

#### Fault-test boundaries / 故障驗證邊界

- osal.process_faults connects the real ProcessService state machine to a test native backend: persistent poll failure, controlled termination, pre-exit Busy/shutdown timeout, recovered observation, and retained first diagnostics. ObservationLost must prevent native terminate and fabricated exit. Retry/non-spin checks are included, not native Linux/macOS ECHILD proof.
- module.manager_faults uses real children/Sockets with pre/post-send allocation failures, waiter cleanup, and late Busy release. It saves a reply, confirms OS termination, resumes the same tick, then restarts with a different command to check generation isolation. Record tests cover fixed stop deadlines, preserved replies, and exception cleanup.
- module.runtime_faults exercises the real lifecycle helper with report/Ready allocation failures, checking exactly one on_stop, primary preservation, and independent report attempts.
- VINC_MODULE_TESTING is limited to fault targets. Production libraries have no checkpoint/registry. Private fixtures add no public test API; CTest bounds every test.

- `osal.process_faults` 將真實 ProcessService 狀態機接到測試 native backend：持續 poll
  失敗、受控終止、退出確認前的 Busy／shutdown timeout、恢復觀察及首次診斷保留；
  另模擬 ObservationLost，確認不再呼叫 native terminate，且不產生虛假的退出結果。
  包含背景重試與非忙迴圈檢查；這不是 Linux／macOS 原生 ECHILD 的實機驗證。
- `module.manager_faults` 使用真實子程序與 Socket，注入送出前／後配置例外，確認
  waiter 清除與遲到回覆釋放 Busy；在保存回覆後先透過 OSAL 終止並確認退出，
  再讓同一 tick 繼續，驗證結果仍能交付。隨後重啟並送不同命令，驗證新舊結果隔離。
  record 級測試另驗證反覆故障不延後停止期限、保留回覆跨 generation 重設與 waiter 例外清理。
- `module.runtime_faults` 執行實際 lifecycle helper，注入故障報告及 Ready 配置失敗，
  驗證 `on_stop()` 恰好一次、主因保留，以及主要／收尾報告分別嘗試。
- Module 故障 target 使用 `VINC_MODULE_TESTING`；正式 library 不包含測試 checkpoint 或 registry。
  測試以私有實作 fixture 驗證生命週期，不提供新的公開測試 API；CTest 均有總時間上限。

<a id="本輪驗證結果"></a>

#### Validation for that pass / 本輪驗證結果

Windows x64, MSVC 19.51.36257, SDK 10.0.26100.0, CMake 4.3.2, Ninja 1.13.2: related Debug/Release targets built; nine suites each passed (26.32/21.62 seconds): osal.process_faults/process/process_output, module.manager_faults/runtime_faults/process/error_protocol/shell, and message_bus.module. After OSAL backoff-test scheduling tolerance changed, Debug reran all nine and Release rebuilt/reran that test (1/1, 0.29 seconds). Compile commands confirm Module test defines occur only in the two fault targets. Other project suites were not rerun.

Windows x64／MSVC 19.51.36257、Windows SDK 10.0.26100.0、CMake 4.3.2、Ninja 1.13.2：
相關 Debug／Release target 建置通過；`osal.process_faults`、`osal.process`、
`osal.process_output`、`module.manager_faults`、`module.runtime_faults`、`module.process`、
`module.error_protocol`、`module.shell`、`message_bus.module` 各 **9/9** 通過
（Debug 26.32 秒，Release 21.62 秒）。最後調整 OSAL 退避測試的排程容忍度後，
Debug 上述整組已重跑；Release 另重建並重跑該測試 1/1 通過（0.29 秒）。
已核對兩種組態 compile commands：Module 測試 define 只用於兩個 fault target。
未重跑全專案其餘測試。

No native Linux/macOS build/run was performed in that pass. Injection does not establish coverage of every OS failure or scheduling condition.

後續平台證據見[平台報告](../../../README.md#validation-and-limits)；注入結果不代表所有 OS 故障與排程均已驗證。

<a id="測試路徑轉換收尾2026-10-05"></a>

## Test path conversion closeout (2026-10-05) / 測試路徑轉換收尾（2026-10-05）

tests/module_helper.cpp startup/stop markers use [OSAL path helpers](../osal/README.md#utf-8-與原生路徑), removing char8_t pointer access to char storage. StartHook Result retains OSAL causes. Windows Debug/Release module.process passed, within 20 related tests each. Linux/macOS were not verified.

`tests/module_helper.cpp` 的啟動／停止 marker 路徑改用
[OSAL 路徑 helper](../osal/README.md#utf-8-與原生路徑)，不再透過 char8_t 指標讀取 char 儲存區。
失敗由 StartHook 的 Result 保留 OSAL 原因。Windows Debug／Release 的 module.process 均通過，
包含在本輪各 20/20 相關測試內。後續平台與測試範圍見[平台驗證報告](../../../README.md#validation-and-limits)。

<a id="契約故障共享紀錄"></a>

## Shared contract-fault records / 契約故障共享紀錄

Accepted on 2026-10-05: central retains committed records independently of Socket locks/transmission delays. This handles framework-detected contract violations, not arbitrary segmentation faults, memory corruption, or OS kills as catchable C++ failures. Recoverable failures still use Result.

2026-10-05：已接受「中央保留已提交的紀錄，回報不受 Socket 鎖與傳送延遲影響」的方向。
這個機制處理框架偵測到的 contract violation，不把任意 segmentation fault、記憶體毀損或
OS 強殺當成可攔截的 C++ 契約失敗；可恢復失敗仍走 Result。

<a id="責任與生命週期"></a>

### Responsibilities and lifetime / 責任與生命週期

- Before each spawn, Manager exclusively creates uniquely named SharedMemory per MID. Existing supervision only observes its atomic state while the child lives. Internal vinc_module_contract shares codec/OSAL ownership between central/Runtime; Common depends on neither it nor OSAL.
- Child validates bootstrap v18, maps the record, binds RuntimeServices, then creates controls/application objects/hooks. Binding survives service shutdown; unbinding waits for active readers before unmapping. Earlier faults lack this guarantee.
- Fatal writes preallocated bytes, publishes committed, and _Exit(76), without RuntimeInbox/Socket/stdio locks, strings, packets, on_stop, or destructors. First writer owns diagnostics; others yield waiting for commit, without a 500 ms early kill. Watchdog/central/OS termination can interrupt this fatal-only wait.
- Central mapping survives child exit. It reads payload only after real OSAL ExitStatus, then saves/unmaps/removes POSIX name. Restart gets a new MID/name/empty record. Partial pre-spawn failures roll back; only the successful central creator may unlink.
- Explicit close stores cleanup failures separately. POSIX unlink-name allocation exhaustion becomes ResourceExhausted while local unmap/close continues; destructor failure must not terminate central. A name may remain, so cleanup success is not claimed. Destructor fallback is best effort without a retry thread.

- ModuleManager 在每次 spawn 前建立排他、唯一命名的 SharedMemory。每個 MID 一份，
  中央既有監督迴圈只讀原子狀態，存活時不讀 payload。`vinc_module_contract` 是元件內部共用 target，讓中央／Runtime
  使用同一份紀錄 codec 與 OSAL owner；Common 不依賴它，也不依賴 OSAL。
- 子程序先驗證 bootstrap v18、開啟／映射紀錄，再綁定 Common 的 RuntimeServices，最後
  建立控制服務與呼叫使用者工廠／hooks。綁定活到 Runtime 服務停止後；解除綁定等待正在
  使用 context 的讀者離開，才解除映射。bootstrap 以前或綁定以前的故障仍沒有這份保證。
- 故障呼叫端直接寫入預先配置的 bytes，發布 committed 狀態後 `_Exit(76)`。
  不取得 RuntimeInbox／Socket／stdio 鎖，不建立字串、封包，不呼叫 `on_stop` 或解構。
  同時故障時第一位 writer 負責紀錄；其他 fatal 呼叫等待提交，不用 500ms 把第一位提前殺掉。
  這個等待只在 fatal 路徑以 yield 發生；既有 watchdog、中央停止政策及外部 OS 強殺仍可能中斷它。
- 中央持有自己的 mapping，子程序退出不會讓紀錄消失。只有取得 OSAL 的真實 ExitStatus 後
  才讀取 payload，保存後再解除映射／移除 POSIX 名稱。重新啟動使用新 MID、新名稱、新的 empty 紀錄。
  尚未 spawn 的部分取得失敗由 owner 回滾；只有成功 create 的中央 owner 可 unlink。
- 明確 `close()` 將清理失敗存入 `cleanup_failure`。POSIX unlink 的名稱配置若耗盡，
  轉成 ResourceExhausted 並繼續本機 unmap／close，不因 destructor 例外終止中央；
  名稱可能遺留，不能宣稱清理成功。析構 fallback 為盡力清理，沒有另建重試執行緒。

<a id="fatal-退出監督2026-10-06"></a>

### Fatal exit supervision (2026-10-06) / Fatal 退出監督（2026-10-06）

- First observation of writing/committed/invalid state latches fatal and Stopping. config::module_fatal_exit_timeout defaults to 5 seconds from observation, bounded by earlier startup/stop and later explicit stop/shutdown deadlines.
- Repeated observation does not reset grace. Later channel/observation faults become cleanup diagnostics without shortening granted fatal grace; the separate child-disconnection limitation remains.
- Fatal sends no Stop and admits no Ready/name/new Bus work; new commands return NotRunning. Saved/queued valid replies retain existing delivery semantics; unanswered in-flight commands remain outcome-unknown.
- At the effective deadline, request OS termination. Failure retains diagnostics/ownership and existing retry timing. A termination request is not exit proof; payload reads and Reader reclamation require ExitStatus.
- Existing supervision adds one atomic read per active generation/pass until latching, with no new thread or normal wakeups. Approximately 20 ms polling is not a hard detection/exit bound; scheduling, central stalls, or OS refusal can delay exit.
- Faults before writing cannot be detected through this record. Restart resets fatal state/deadline while retaining the previous MID diagnostic, without applying it to the replacement.

- 中央第一次觀察到 writing、committed 或非法狀態，即鎖存本 MID 的 fatal 狀態，
  轉入 Stopping。`config::module_fatal_exit_timeout` 預設 **5 秒**，從中央首次觀察起算；
  原有 startup／stop 期限，以及之後明確停止或框架關閉所給的期限，取較早者。
- 重複觀察不重設期限。中央後續 Socket／退出觀察失敗保留為 cleanup 診斷，不縮短
  已給定的 fatal 寬限；此政策不改變子程序自身的失聯退出，限制見上方待辦。
- Fatal 後不送 Stop，不接受 Ready／名稱註冊或新 Bus 工作，新命令回報 NotRunning。
  已保存或已在接收佇列中的命令回覆仍依既有規則交付；沒有回覆的在途命令維持結果未知。
- 有效期限到期才要求 OS 終止；失敗保留錯誤，沿用既有重試間隔與程序所有權。
  OS 終止請求不等於已退出。只有確認 OS ExitStatus 後，才讀取診斷並回收 Bus reader leases。
- 使用既有中央監督流程，每個活躍 generation 每輪增加一次原子讀取，鎖存後不再讀。
  未新增 thread 或正常期間的喚醒。既有約 20ms 的迴圈等待不構成硬即時偵測／退出上限；
  OS 排程、中央停滯或 OS 拒絕終止仍可能延遲退出。
- 尚未發布 writing 的故障無法靠這份紀錄偵測。重啟清除 fatal 期限及狀態，
  保留舊 MID 的最後診斷，不將它套用到新 generation。

<a id="格式成本與驗證"></a>

### Format, cost, and validation / 格式、成本與驗證

Each process generation uses a fixed 1904-byte shared record, possibly rounded by OS pages, plus bounded central snapshot storage. Allocation/mapping occurs at creation, never in fatal handling. No extra thread or periodic watchdog wakeup is introduced by the record. Shell reads a revision atomic in its existing collection loop and fetches snapshots only on change.

共享區固定 **1904 bytes／程序 generation**，原生 OS 可能按頁取整；中央另外在 snapshot
保留固定容量的診斷值。建立時配置和映射，fatal 路徑無配置；沒有新增 thread 或定期 watchdog
喚醒。Shell 在既有收集迴圈讀取一個 revision 原子值，只有變更時取得 snapshots。

| Offset | Bytes | Content |
| --- | ---: | --- |
| 0 | 8 | OSAL SharedWord: empty=0, writing=1, committed=2 |
| 8 | 8 | Record format version 2 |
| 16 | 8 | MID, checked against central-owned identity |
| 24 | 8 | Flags: bit 0 index/size present; bit 1 text truncated |
| 32 | 8 | Detection line, rejected if greater than uint32_t |
| 40 | 8 | Index |
| 48 | 8 | Size |
| 56 | 256 | Reason including NUL |
| 312 | 768 | File including NUL |
| 1080 | 256 | Function including NUL |
| 1336 | 568 | Independent [Health](MODULE_HEALTH.md) revision and two atomic slots |

| Offset | Bytes | 內容 |
| --- | ---: | --- |
| 0 | 8 | OSAL SharedWord：empty=0、writing=1、committed=2 |
| 8 | 8 | 紀錄格式版本 2 |
| 16 | 8 | MID，讀取端必須與中央持有身分一致 |
| 24 | 8 | flags：bit0 有 index／size，bit1 文字被截短 |
| 32 | 8 | 偵測行號，解碼拒絕超過 uint32_t |
| 40 | 8 | index |
| 48 | 8 | size |
| 56 | 256 | reason（含終止 NUL） |
| 312 | 768 | file（含終止 NUL） |
| 1080 | 256 | function（含終止 NUL） |
| 1336 | 568 | 獨立的[業務健康](MODULE_HEALTH.md)版號和兩份原子欄位 |

For the first 1336 bytes, the state word follows OSAL same-host 64-bit shared-native-atomic size/alignment/synchronization. Other fields are explicitly little-endian bytes, never memcpy of structs/pointers. Parse only committed records; reject unknown states/versions/MID/flags, invalid lines, and unterminated text. Writing yields IncompleteFaultReport. Long text is truncated with a flag. source_location identifies detection, not necessarily the application call site. This is neither a stable cross-version ABI nor a malicious-Module sandbox.

前 1336 bytes 的狀態字遵循 OSAL 同主機 64-bit 原生 shared atomic 的大小、對齊與同步契約；其餘欄位明確
編碼為 little endian bytes，不 memcpy C++ struct 或 pointer。讀取者只解析 committed，
拒絕未知狀態、版本、MID、flag、非法行號與無終止文字；writing 回報 IncompleteFaultReport。
文字超長會截短並帶旗標；偵測位置來自 source_location，不保證是使用者呼叫端行號。
這不是跨版本 ABI 或惡意 Module 的安全沙箱。

<a id="中央診斷與限制"></a>

### Central diagnostics and limits / 中央診斷與限制

ModuleSnapshot.last_contract_failure stores the latest {sequence, mid, pid, exit, termination_requested, exit_deadline_expired, report}; report is a valid record or incomplete/malformed Result. Central owns MID/PID; OSAL owns exit evidence, not child-supplied PID. termination_requested requires Requested, not AlreadyExited; it records a request, not proof of exit causation. exit_deadline_expired means central observed an expired effective fatal/startup/stop deadline before confirming exit, even if OS termination failed; it does not mean OS accepted a kill.

`ModuleSnapshot.last_contract_failure` 保存最後一次 `{sequence, mid, pid, exit,
termination_requested, exit_deadline_expired, report}`；`report` 是完整紀錄或不完整／格式錯誤的 Result。
MID／PID 來自中央紀錄，退出狀態來自 OSAL，不相信子程序自行提供的 PID。
`termination_requested` 只在 OSAL 回傳 Requested 時成立，不把 AlreadyExited 當成強殺。
它描述中央曾要求終止，不宣稱該要求必然是退出原因。
`exit_deadline_expired` 表示中央在尚未確認退出時觀察到有效 fatal／startup／stop 期限已到；
即使終止要求失敗也可成立，不得以此冒充 OS 已接受終止。

last_failure retains the first primary fault per MID; earlier Socket closure cannot hide later shared diagnostics. Successful restart retains prior contract details; another contract fault replaces the latest record. forget_module removes the logical record. This is bounded last-diagnostic storage, not complete history or disk persistence.

原有 `last_failure` 保持「同 MID 第一筆主要故障」優先；Socket 關閉即使先被觀察到，
也不遮蔽後續共享紀錄。成功重啟保留上一筆 contract 診斷；再次 contract 故障覆寫為較新一筆，
`forget_module` 移除整個 logical Module 的紀錄。這是有界的最後診斷，不是完整歷史日誌或磁碟保存。

Local/remote Shell automatically displays observed diagnostics independently of Module output switches; `help --verbose` can query again (see [Shell help](../shell/README.md#compact-help--精簡說明)). A stalled Shell/fault storm may expose only the latest record per logical Module. TCP acceptance/display does not prove human reading. Committed payload remains recoverable after Socket loss while central retains that generation. Kill before commit, corruption, central/OS/machine failure can still lose it; universal delivery is not promised.

Shell 本機／遠端自動顯示已觀察的診斷，`help --verbose` 可再次查詢；顯示不受 Module output 開關影響。
Shell 停滯或故障風暴時可能只觀察到每個 logical Module 最後一筆；TCP 接受或畫面輸出不代表
操作者已閱讀。完整提交後，只要中央仍保留該 generation 資源，即使 Socket 已斷仍能取回。
提交前的外部強殺、記憶體損毀、中央／OS／整台機器崩潰仍可能丟失，不能承諾任何故障都送達。

<a id="共享故障紀錄驗證"></a>

### Shared-record validation / 共享故障紀錄驗證

The 50/50 result below is historical; fatal-supervision results are listed separately afterward.

本段下方 50/50 為前輪歷史紀錄；本輪 fatal 監督的結果另列於後。

Windows x64/MSVC 19.51.36257, SDK 10.0.26100.0, CMake 4.3.2, Ninja 1.13.2: full Debug/Release builds and 50/50 CTests each passed (98.76/89.13 seconds). Final named format capacities/comments preserved layout/behavior; Release full tests included them, and Debug artifacts were rebuilt.

Windows x64／MSVC 19.51.36257、Windows SDK 10.0.26100.0、CMake 4.3.2、Ninja 1.13.2：
Debug／Release 完整建置通過；全專案 CTest 各 **50/50** 通過
（Debug 98.76 秒，Release 89.13 秒）。最後的格式容量具名化與註解整理不改布局或行為；
Release 全套測試包含此整理，Debug 另同步重建產物。

- module.contract uses real child [] violations, another thread holding stderr lock, and four simultaneous fatal callers. After confirmed exit it recovers index/size/reason/location and central MID/PID, checks no on_stop, healthy peers, new generation after restart with retained diagnostics, and reporter availability during on_start.
- Fixed-offset fixtures cover empty/writing/unknown state/version/MID/flags, missing NUL, exclusive creation, child release without parent unlink, and inability to reopen after final cleanup. Malformed fixtures are not portrayed as normal Module behavior.
- shell.unit covers C0/ESC sanitization, identity/index/truncation/incomplete text. shell.integration covers revision deduplication/help/local responsiveness. Real TCP shell.socket verifies diagnostics with output off and later help.
- Full regressions include Common catalog clean/missing/incremental rebuild, causes, OSAL, Storage contract termination, Control, Bus, lifecycle, Tcl, Shell, and SDK.

- 新增 `module.contract`：真實子程序 `[]` 越界、另一 thread 持有 stderr 鎖、四個 thread
  同時觸發違約；確認退出後取回完整 index／size／reason／偵測位置與中央持有的 MID／PID。
  檢查不執行 `on_stop`、另一個 Module 仍回應、重啟後新 generation 正常且保留前次診斷，
  以及 `on_start` 故障已具備 reporter。
- 同套測試另以獨立固定 offset fixture 驗證：empty、writing、未知狀態、錯版本／MID、
  未知 flag、無 NUL 文字、同名排他建立、子程序端 owner 釋放不刪父名稱，以及最後清理後
  名稱不可再開啟。格式錯誤測試不假裝是正常 Module 行為。
- `shell.unit` 驗證 C0／ESC 顯示處理、身分、索引、截短提示及不完整紀錄文字；
  `shell.integration` 驗證 revision 不重複通知、help 可重查、本機 Shell 持續運作；
  `shell.socket` 以真實 TCP 驗證 output off 仍收到中央診斷，且之後仍能操作 help。
- 既有 Common catalog clean／缺檔／增量重建、錯誤原因鏈、OSAL、Message Storage
  契約終止、Control Channel、Bus、Module 生命週期、Tcl、Shell 與 SDK 測試均包含於上述全套。

No native Linux/macOS mapping/unlink behavior, exhaustive allocation failure matrix, performance measurement, or central/machine crash-dump guarantee was established.

Linux／macOS 未原生建置或執行；未注入 native mapping／unlink 失敗或完整的配置耗盡矩陣，
未量測效能，也未模擬中央／整台機器崩潰。這些結果不能當成 crash dump 或磁碟持久化保證。

<a id="fatal-監督驗證2026-10-06"></a>

### Fatal supervision validation (2026-10-06) / Fatal 監督驗證（2026-10-06）

module.contract_supervision uses a dedicated production-source test copy for injection; production code contains no test hooks.

新增 `module.contract_supervision`，使用正式 Manager／report writer 的測試專用編譯副本，
注入點與終止失敗 adapter 不進入正式 library。測試涵蓋：

- Stalled first writer, committed-but-not-exited, same-thread reentry, and delayed commit with healthy heartbeat all trigger fatal supervision while peers remain healthy.
- Deadlines latch once and honor earlier policies; no ordinary stop hook is sent after fatal.
- Payload reads wait for confirmed exit. Injected termination PermissionDenied retains ownership/retries; this adapter result is not claimed as native Windows refusal.
- Restart clears fatal state with a new MID while retaining old diagnostics. Shell distinguishes deadline expiry from accepted termination.

- writing 狀態停滯、提交後尚未退出、同 thread 重入，以及延遲後成功提交。
  以真實子程序維持 heartbeat，確認中央仍偵測 fatal、拒絕新命令，另一 Module 可繼續回應。
- 中央首次觀察後的期限只設定一次；重複狀態及次級錯誤不能延後或提前該期限。
  startup、明確 stop 及整體 shutdown 的較早期限優先，不呼叫 fatal Module 的 stop hook。
- 完整／不完整 payload 只在確認退出後收集；OS 終止請求失敗時保留程序所有權及錯誤，
  下一次重試才終止。PermissionDenied 為 adapter 注入，不是假稱實際 Windows 拒絕權限。
- 重啟後新 MID 清除 fatal 狀態，保留舊 MID 診斷；Shell 區分期限已到與 OS 已接受終止請求。

Windows x64/MSVC Debug fully built. Initial 51/52 failed only because a new test configured restart_delay below the existing 100 ms minimum; correcting it passed. After final timing-point adjustment/rebuild, 14/14 Module/Shell tests passed (48.77 seconds), with the other 38 passing in the prior full run. Final Release build/full suite passed 52/52 (115.56 seconds). No Linux/macOS, performance, or hard-deadline guarantee.

Windows x64／MSVC 的 Debug 完整建置通過。全套初跑 51/52，唯一失敗是新增測試將
restart_delay 設得低於既有 100ms 下限；修正測試設定後該測試通過。
最後校正觀察計時點並重建後，Module／Shell **14/14** 通過（48.77 秒）；
其餘 38 項在前述全套中通過。Release 完整建置與最後版本全套 **52/52** 通過
（115.56 秒）。Linux／macOS 未執行，沒有新增效能或硬期限保證。

<a id="runtimeservices-bridge-接線2026-10-06"></a>

## RuntimeServices bridge integration (2026-10-06) / RuntimeServices bridge 接線（2026-10-06）

Common owns minimal detail::RuntimeServices and per-image bindings. Module System detail::HostRuntimeServices owns an immovable service table whose callback forwards only to Host-owned ContractReportStorage::report_and_exit(). Old ContractReporter/ContractReportBinding are removed rather than maintaining duplicate state.

Common 擁有最小 `detail::RuntimeServices` 契約與每個 binary image 的綁定；
Module System 的 `detail::HostRuntimeServices` 擁有不可移動的 service table，
其中 callback 只轉到 Host 擁有的 `ContractReportStorage::report_and_exit()`。
原有 ContractReporter／ContractReportBinding 已移除，不維護兩套狀態。

```text
common/include/vinc/detail/runtime_services.hpp       # table、借用 view、綁定契約
common/src/runtime_services.cpp                      # image-local pointer／reader 保護
module_system/include/vinc/module/detail/runtime_services.hpp
module_system/src/runtime/runtime_services.cpp       # Host provider、Result 接線
```

Dependency remains Module System → Common/OSAL. Plugin bridge needs static Common and invokes Host through function pointers, without linking Host Runtime/OSAL/control services. Pointers are process-local; central still reads shared diagnostics. This bridge stage did not change shared layout/bootstrap. Ordinary Bus/Param services remain in Context, outside the table.

相依維持 Module System → Common／OSAL。Plugin 的 bridge 只需靜態 Common，
透過 table 的函式指標呼叫 Host，不直接連結 Host 的 Module Runtime、OSAL 或控制通道。
這些指標只在同一程序內使用，中央仍透過既有共享紀錄取得診斷；該次 bridge 接線未改動共享布局和 bootstrap 版本。
一般 Bus／Param 服務保留給 Context，未加入 table。

<a id="初始化及失效順序"></a>

### Initialization and invalidation / 初始化及失效順序

**English**

1. Host creates/maps the MID report, then constructs HostRuntimeServices.
2. bind_host binds this image; failure returns ModuleSystem ServiceFailed/BindRuntimeServices with Common cause. Runtime/application creation follows success.
3. Plugin initialization receives the same table and binds Common inside its own image, without copying report ownership. Two real DLL fixtures validate this.
4. Stop/join application/Plugin work, clear every image binding, then destroy Host table/report. Host destruction cannot clear another image. Production LoadedPlugin owns the single-Plugin ordering.

**繁體中文**

1. Host 建立／映射該 MID 的故障紀錄，接著建立 HostRuntimeServices。
2. `bind_host()` 為本 image 綁定 table，失敗回傳 ModuleSystem ServiceFailed／
   BindRuntimeServices，保留 Common 原因；成功後才建立 Runtime 服務及使用者 Module。
3. Plugin 初始化接收同一份 table，在 Plugin image 內呼叫 Common 的 bind；
   不複製故障紀錄 owner。這輪用兩個真實 DLL fixture 驗證此接線。
4. 停止並 join 使用者／Plugin 工作，逐一清除各 image 的綁定；確認完成後才銷毀
   Host table 及故障紀錄。Host 的析構只管理自己的本地綁定，不能代替 Plugin 的清除。
   呼叫端必須管理這個順序；正式 LoadedPlugin owner 依此流程管理單一 Plugin。

Clearing first withdraws the pointer, then waits for entered fatal readers; do not unmap while callbacks use the context. A nonreturning callback may block clearing, handled by central fatal supervision without another bridge timer/thread. Unbound/cleared/returning callback falls back to _Exit(77); committed reporting exits 76. Exit codes do not prove delivery: central reads records and OS ExitStatus separately. General STL/third-party/user exception policy is unchanged.

清除保留現有「先撤銷 pointer，再等待已進入的 fatal reader」保護，不能在 callback 仍使用
context 時解除映射。非返回的故障 callback 可能讓清除無法返回，仍由前輪中央 fatal 監督
要求 OS 終止，bridge 不另加 timer／thread。未綁定、清除後或 callback 返回，Common
直接 `_Exit(77)`；已提交紀錄後仍 `_Exit(76)`。退出碼不證明回報已送達，中央以紀錄與 OS
ExitStatus 分別判斷。一般 STL／第三方／使用者例外政策未變更。

Table size/version validates this internal matching-build interface, not central-version compatibility or cross-compiler/CRT ABI. Static initialization before injection can only fall back. This historical bridge stage preceded production ModuleHost; later Plugin integration/validation follows below. Hot loading remains unavailable.

服務 table 的版本與大小驗證僅處理這個同建置環境的內部介面，不是中央版本檢查，
也不承諾跨編譯器／CRT 的穩定 ABI。DLL 靜態初始化早於注入時只能 fallback。
此 bridge 歷史輪次尚未實作正式 ModuleHost；後續 Plugin 遷移及驗證見本文末節，熱載入仍未實作。

<a id="驗證範圍"></a>

### Validation scope / 驗證範圍

- common.runtime_services covers bad version/short table/missing callback, duplicate bind, forbidden rebind after clear, catalog, three fallbacks, and context/index/location transfer without ordinary C++ allocation.
- module.runtime_services uses two real SHARED libraries, each statically linking Common. Host injects local bindings to one preallocated Host record. Tests cover both reporting, clearing A while B/Host still report, unbound B not borrowing other bindings, fallback after clear/teardown, and initialization Result causes. Parent decodes only after confirmed OS exit and cleans timed-out children.
- Fixtures load actual DLLs through OS APIs with explicit initialization, not the production loader. Arbitrary unload races, all allocation failures, signal handlers, and machine failure were not tested.

- `common.runtime_services`：錯版、短 table、缺 callback、重複綁定、清除後禁止重綁，
  錯誤 catalog，三種 fallback，以及無一般 C++ 配置下的 context／索引／來源位置交付。
- `module.runtime_services`：兩個真正 SHARED library 各靜態連結 Common；同一 Host
  注入兩份本地綁定，兩者均寫入 Host 的同一份預配置紀錄。驗證逐一回報、清除 A 後 B／Host
  仍可回報、未注入 B 不會誤用 A／Host 的綁定、清除及 Host teardown 後 fallback，
  以及 ModuleSystem 的初始化 Result 原因鏈。父程序只在 OS 確認退出後解碼，逾時會清理子程序。
- fixture 透過作業系統載入實際 DLL 並明確呼叫初始化；沒有把 fixture 當成正式 Plugin loader。
  沒有測試任意 DLL 卸載競爭、完整配置耗盡矩陣、signal handler 或機器崩潰。

Windows x64/MSVC 19.51.36257: full Debug/Release builds and 54/54 CTests each passed (146.39/115.05 seconds). After fixing test-sentinel C4722 and explicit C++23/warnings, both rebuilt and reran common.runtime_services; bridge implementation was unchanged. dumpbin confirmed Plugin A exported only its test entry. No native Linux/macOS or ELF visibility verification.

Windows x64／MSVC 19.51.36257：Debug／Release 完整建置通過，全專案 CTest 各
**54/54** 通過（146.39 秒／115.05 秒）。最後消除測試哨兵的 C4722 警告並明確指定
其 C++23／警告選項後，兩種組態重新建置及 `common.runtime_services` 重跑通過；
正式 bridge 實作未因此變動。`dumpbin /exports` 確認 Plugin A 只匯出測試入口。
Linux／macOS 未原生建置或執行；ELF symbol visibility 設定尚待該平台驗證。

<a id="plugin-host-生命週期與故障隔離"></a>

## Plugin Host lifetime and fault isolation / Plugin Host 生命週期與故障隔離

**English**

1. Validate bootstrap v18, map fatal storage, bind Host RuntimeServices.
2. Create Control Service, Session, Bus Client, and existing watchdog; open the central-created notification receiver/local sender before user code.
3. Load library through OSAL DynamicLibrary, validate entry/type, initialize Plugin bridge.
4. Plugin create constructs Module; use MID/name approval/on_start/commands/on_stop lifecycle.
5. Plugin destroy disposes Module; Host closes notification endpoints, closes Bus/Session, joins watchdog, releases Client/services.
6. Clear Plugin bridge/release loader reference, then clear Host bridge/fatal storage.

**繁體中文**

1. Host 驗證 bootstrap v18，映射 fatal storage，綁定自己的 RuntimeServices。
2. 建立 Control Service、Session、Bus Client 與既有 watchdog；在使用者程式之前開啟中央建立的通知接收端／本機發送端。
3. 透過 OSAL DynamicLibrary 載入指定庫、驗證入口與種類，再初始化 Plugin bridge。
4. Plugin create 建立 Module；沿用 MID、名稱核准、on_start、命令及 on_stop 流程。
5. Plugin destroy 銷毀 Module；Host 關閉通知端點、Bus／Session，join watchdog，釋放 Client 與服務。
6. 清除 Plugin bridge、釋放 loader reference；最後清除 Host bridge 與 fatal storage。

LoadedPlugin is declared before service owners and outlives their destruction. Module exists only inside run_hooks. User work must stop/join in on_stop/destruction; no Plugin callback/deleter/vtable/thread may survive unload. DllMain/loader hooks do not bind the bridge; REGISTER_MODULE performs no static-constructor registration. Normal completion releases the library once; no in-process reload or bridge rebind.

LoadedPlugin 先於服務 owner 宣告，晚於它們析構；Module 物件只存在於 run_hooks 範圍。
使用者工作仍須在 on_stop／析構停止並 join。禁止在卸載後保留 Plugin callback、deleter、
vtable 或 thread。DllMain／loader hooks 不執行 bridge 綁定，靜態建構不執行 REGISTER_MODULE。
正常結束可釋放庫一次，不提供同程序 unload/reload 或 bridge rebind。

Load failures return ModuleSystem PluginLoadFailed/InvalidPlugin/IncompatiblePlugin. Initialization retains Common causes; OSAL failures preserve causes. Established control reports failure to central; only that Host exits. Central/peers continue. Bus leases wait for confirmed OS exit.

載入失敗回 ModuleSystem 的 PluginLoadFailed／InvalidPlugin／IncompatiblePlugin，
初始化失敗保留 Common 原因；OSAL 失敗保留原因鏈。故障透過已建立的通道回報中央，
只有該 Host 退出，中央與其他 Module 繼續運作。Bus lease 仍等確認 OS exit 後才回收。

module.plugin covers loading/symbols/move/close, missing library/entry, entry version, wrong type, initialization rejection, null factory, loader stall, and Plugin destroy. Existing Module/fatal/Bus/Shell/SDK tests use real Plugins; silent peers and fault-injection Hosts remain test executables.

`module.plugin` 驗證載入／符號查詢／move／close、缺庫、缺入口、入口版本、種類不符、
初始化拒絕、null factory、載入期停滯，以及 Plugin destroy。既有 module、fatal、
Bus、Shell、SDK 測試改用真實 Plugin；silent peer 與故障注入 Host 仍是測試專用執行檔。

<a id="modulehostplugin-本輪驗證2026-10-06"></a>

## ModuleHost / Plugin validation (2026-10-06) / ModuleHost／Plugin 本輪驗證（2026-10-06）

Windows x64/MSVC 19.51 (toolset 14.51.36231, compiler 19.51.36257), SDK 10.0.26100.0: full Debug/Release builds, SDK public-header smoke, and 55/55 CTests each passed (34.50/78.10 seconds, not benchmarks). Cases include actual DLLs, Unicode/space paths, absent library/symbol, incompatible entry/type, init rejection, null factory, constructor exception, load stall, destroy, and Host spawn failure. Lifecycle/restart/heartbeat/fatal supervision, Bus reclamation, Shell/Tcl/Socket, and external SDK consumers use production Host/Plugin paths.

Windows x64／MSVC 19.51（toolset 14.51.36231，compiler 19.51.36257）、Windows SDK
10.0.26100.0；完整 Debug／Release 建置及 SDK 公開標頭 smoke 成功。
最終全套 CTest 兩種組態各 **55/55** 通過，耗時 34.50／78.10 秒（不是效能基準）。
包含真實 DLL 載入、中文／空白路徑、缺庫／缺符號、入口版本／ModuleType 不符、
初始化拒絕、null factory、建構例外、載入停滯、Plugin destroy，以及 Host spawn failure。
既有 Module 啟停／重啟、雙向 heartbeat、fatal report 與有界監督、Bus 發布／訂閱／
退出回收、Shell／Tcl／Socket Shell、獨立 SDK consumer 皆經正式 Host／Plugin 路徑驗證。

Initial Debug 54/55 exposed a shell.console fixture hardcoding .exe; changing it to .dll yielded full success. Fault writer stays in a dedicated test Host while Module is a Plugin; production Host has no fault checkpoint. Historical bootstrap v4 was rejected in favor of library-path v5 at this stage; current versions are listed at the top of this page.

Debug 首輪為 54/55，shell.console 的既有 fixture 寫死 .exe 路徑，改為 .dll 後全套通過。
故障注入 fixture 將 report writer 留在專用 Host，Module 本體另編為 Plugin；未把故障
checkpoint 加入正式 Host。Bootstrap v4 不提供相容模式，正式接線使用新增庫路徑的 v5。
這是該輪歷史版本；目前版本見本頁開頭。

Ninja link closures confirm Module/SDK Plugins exclude vinc_control, Module Runtime, Manager, and Shell, while retaining control_protocol, Bus client, and utilities. dumpbin confirms Bus example exports only vinc_module_plugin. Later native build and Module execution evidence is recorded in the [platform reports](../../../README.md#validation-and-limits), with revision-specific coverage.

檢查 Ninja 實際 link closure：Module 與 SDK Plugin 不含 vinc_control、Module Runtime、
Manager 或 Shell；仍有 vinc_control_protocol、Bus client 及必要工具。
`dumpbin /exports` 確認 Message Bus 範例 DLL 只有 `vinc_module_plugin` 匯出。
後續原生建置與 Module 執行證據見[平台驗證報告](../../../README.md#validation-and-limits)，各項覆蓋以報告的原始碼版本為準。

<a id="module-除錯支援2026-10-06"></a>

## Module debugging support (2026-10-06) / Module 除錯支援（2026-10-06）

Confirmed policy: central launches, then a debugger attaches; debug is explicit per launch. Automatic heartbeat/startup/fatal deadlines and restart pause, while explicit stop/full shutdown retain bounded OS termination. [Debugging guide](DEBUGGING.md) owns operations, symbols, and limitations.

使用者已確認：中央啟動後附加 debugger；明確選擇本次啟動的除錯模式；自動 heartbeat／
startup／fatal 期限及自動重啟暫停；明確 stop／完整 shutdown 仍保留有界 OS 終止。
詳細操作、符號及限制見 [除錯指南](DEBUGGING.md)。

- start_module(type, args, ModuleStartOptions{.debug = true}) immediately returns MID. Snapshot retains debug/debug_waiting/plugin_path/PID independently of build configuration.
- wait_debug_ready(mid, deadline, stop) waits for the pre-load gate. Timeout/cancellation ends only the wait, not background Host; inspect/help locates MID for explicit stop.
- continue_debug queues a one-time event, not proof of Ready. Duplicate continuation, normal/unknown/stopping/faulted Modules return errors.
- After Session/Bus/watchdog creation, Host sends empty Lifecycle DebugWaiting Event = 5. Existing watchdog receives empty DebugContinue Event = 6 and wakes main via condition variable. Stop wins before load/create/hooks. No extra thread or gate polling.
- Central debug startup deadline is infinite but OS exit remains observed. Connection/handshake remain bounded; attach only after DebugWaiting. Heartbeat expiry is disabled afterward; format/EOF/backpressure contracts remain.
- Fatal still seals work/retains reports but automatic fatal deadline is infinite. Explicit stop uses normal stop_timeout; deadline versus real exit remains distinct.
- Debug mode does not recover from fatal or change Result/exit semantics. Reports still _Exit; no debugger launches automatically.
- Command/Bus/stop deadlines are not universally disabled. Detach does not restore normal supervision: stop and relaunch normally. Reader leases require release or confirmed exit.

- `start_module(type, args, ModuleStartOptions{.debug = true})` 仍立即回傳 MID。
  Snapshot 保存 `debug`、`debug_waiting`、`plugin_path` 與既有 PID；建置組態不影響此政策。
- `wait_debug_ready(mid, deadline, stop)` 等 Host 到達載入 Plugin 前的 gate。
  呼叫者逾時／取消只結束等待，不停止背景 Host；以 help／inspect 找到 MID 後再停止。
- `continue_debug(mid)` 將一次性的放行 Event 排入 Session，成功不等於應用 Ready。
  重複放行、正常啟動的 Module、未知 MID 與正在停止／故障的 Module 均回 Result 錯誤。
- Host 建好 Session／Bus client／watchdog 後才送 DebugWaiting（Lifecycle Event=5，空 payload）；
  既有 watchdog 收 DebugContinue（Event=6，空 payload）喚醒主執行緒的條件變數。
  等待中 Stop 優先，不執行 Plugin load／create／hooks。沒有新增 thread 或定時 gate 輪詢。
- 中央在除錯啟動以無限 startup deadline 監督，仍觀察 OS exit；Host 建立連線與握手仍有界。
  必須等 DebugWaiting 後才附加。之後 heartbeat 不判逾時，但格式、EOF、背壓仍按原契約處理。
- fatal 仍標記故障、不再接納新工作，保留共享回報；自動 fatal deadline 為無限。
  明確停止會套用既有 stop_timeout，fault／stop deadline 與實際 OS exit 判讀仍分開。
- 不修改錯誤後的程式執行語意：contract report 完成仍 `_Exit`，一般失敗仍回報並退出。
  debugger 放行 fatal 不代表可回復運作；未附加 debugger 也不會自動觸發 debugger。
- 停止期限、命令及 Bus 請求期限不因除錯全面取消；debugger detach 不自動恢復正常監督，
  需停止並以一般方式重新啟動。共享 reader lease 仍只於釋放或確認 OS exit 後回收。

<a id="除錯支援驗證"></a>

### Debug support validation / 除錯支援驗證

Windows x64/MSVC 19.51.36257: final full Debug/Release builds and 56/56 CTests each passed (197.03/189.70 seconds including external SDK rebuild, not performance).

Windows x64／MSVC 19.51.36257：最終 Debug／Release 完整建置成功，CTest 各 **56/56**。
耗時 197.03／189.70 秒，含外部 SDK 重新建置，不是效能量測。

- module.debug checks real pre-load gate, Shell MID/PID, continue/duplicate refusal, waiting beyond startup timeout, hooks, no restart on crash, waiting-Host stop, and stuck-hook shutdown.
- Native Windows DebugActiveProcess breakpoint remains paused beyond heartbeat/startup deadlines while a peer responds; detach preserves commands in the same Session. Explicit stop at breakpoint still produces real OS termination observed by debugger.
- module.contract_supervision checks infinite debug fatal grace shortened by explicit stop; normal fatal/cause/reclamation cases remain.
- control.channel checks disabled-expiry silence/recovery/EOF, mismatched peer policy, old/unknown Hello versions, invalid flags, and existing heartbeat/handshake/backpressure.
- shell.integration checks help/Ctrl+C during gate wait; Socket/Tcl/SDK regressions passed.

- `module.debug`：正式 Host／Plugin 的載入前 gate、Shell MID／PID、放行／重複放行拒絕、
  掛起超過 startup 期限、正常 hook、崩潰不重啟、停止等待中的 Host，以及 shutdown 回收卡住的 hook。
- Windows 原生 DebugActiveProcess 附加並停在 breakpoint，超過 heartbeat／startup 期限仍存活；
  另一 Module 繼續回應；detach 後同一 Session 仍能執行命令。
  停在 breakpoint 時明確 stop，中央仍透過 OS 終止，debugger 收到實際 termination exit。
- `module.contract_supervision` 加驗 debug fatal 的無限自動期限，以及明確 stop 縮短期限；
  原有正常 fatal 監督、故障鏈、退出回收測試仍通過。
- `control.channel` 加驗停用 expiry 的靜默／恢復與 EOF、雙方政策不一致、舊 Hello、
  未知 Hello version／非法旗標拒絕；正常 heartbeat、握手、背壓等原有測試保留。
- `shell.integration` 加驗載入前等待期間 help 與 Ctrl+C 完整回收；完整 Socket／Tcl／SDK 回歸通過。

Initial native tests closed debug event process/thread handles too early, breaking detach; debug session now owns them and both configurations passed. Initial external Debug SDK reused stale objects and passed after cleaning. The subsequent [SDK incremental-build fix](../sdk/README.md#msvcninja-增量建置修復2026-10-06) resolved dependency-prefix tracking; affected existing artifacts need one reconfigure/clean rebuild, rather than leaving this as an unresolved concern.

首輪原生測試提早關閉 debug event 的 process/thread handles，造成 detach 失敗；已改由 debug session 管理，兩種組態通過。首輪外部 Debug SDK 沿用舊 object，清理後重建成功；後續 [MSVC／Ninja 增量建置修復](../sdk/README.md#msvcninja-增量建置修復2026-10-06) 已修正相依前綴追蹤。既有受影響產物需重新配置並 clean rebuild 一次，不再列為未解疑慮。

Local logs: build/debug-support-final-build.log, build/debug-support-release-final-build.log, build/debug-support-debug-final-tests.log, build/debug-support-release-tests.log. Later native build/test evidence is in the [platform reports](../../../README.md#validation-and-limits). Manual GDB/LLDB attachment and Visual Studio GUI/PDB source breakpoints are outside those reports.

紀錄：`build/debug-support-final-build.log`、`build/debug-support-release-final-build.log`、
`build/debug-support-debug-final-tests.log`、`build/debug-support-release-tests.log`。
後續原生建置與測試證據見[平台報告](../../../README.md#validation-and-limits)；GDB／LLDB 實際附加與 Visual Studio GUI／PDB 原始碼斷點的人工操作不在該報告範圍內。

<a id="contextpump-實作驗證2026-10-06"></a>

## Context / pump validation (2026-10-06) / Context／pump 實作驗證（2026-10-06）

Windows x64/MSVC full Debug/Release builds and isolated SDK headers passed. Full CTest was 57/57 each (74.44/86.76 seconds), covering source SDK, incremental headers, Plugin delivery, supervision, and Shell. After final short-Manual wait_started race correction, both rebuilt and eight related Context/Module/Manager/Runtime/debug/Shell/SDK suites each passed (14.21/14.33 seconds). These are test durations, not benchmarks.

Windows x64／MSVC：Debug、Release 完整建置與 SDK 公開標頭獨立編譯成功。
本輪兩組完整 CTest 各 **57/57** 通過（Debug 74.44 秒、Release 86.76 秒）；
包含外部 SDK 原始碼消費端、增量標頭相依、Plugin 交付、既有故障監督及 Shell 整合。
最後補上短 Manual 工作的 wait_started 競爭修正後，兩組重新完整建置，
Context、Module 程序／Manager／Runtime 故障、debug、兩項 Shell 與 SDK consumer
各 **8/8** 通過（Debug 14.21 秒、Release 14.33 秒）。這是測試耗時，不是效能量測。

module.context validates real Plugin/ModuleHost processes:

新增 `module.context` 以真正 Plugin／ModuleHost 程序驗證：

- Successful main/cleanup finishes without restart; direct exit(0), main failure, and failed/stuck cleanup follow fault policy.
- Pump publication ceilings defer new publications/Publishers/Subscribers from callbacks until the next batch.
- Multi-Publisher merge, NewOnly start, get_last without callback cursor movement, and successful empty batches.
- Loss on retired uncommitted-loan slots without double counting; callbacks may retain owned messages.
- Recursive pump refusal, unsubscribe inside callbacks, actual main/custom-worker dispatch locations, and stop.
- Ignoring callback-exception pump Result still exits/restarts and preserves SubscriptionCallback source.
- wait_started accepts completed short work while wait_running returns NotRunning.

- main 正常返回、收尾成功不重啟；直接 exit(0)、main 失敗、收尾失敗／卡住依故障政策處理。
- pump 固定發布上限、callback 中新增發布／Publisher／Subscriber 延至下一輪。
- 多 Publisher 合併、NewOnly 起點、get_last 不推進 callback 游標、空批次成功。
- 借出未 commit 已淘汰 slot 的覆蓋計數，不重複計數；callback 接管可留存的訊息。
- 遞迴 pump 拒絕、自行取消訂閱、主執行緒與自建 worker 的實際派送位置及停止。
- 忽略 callback 例外的 pump Result 仍退出／重啟，中央保存 SubscriptionCallback 故障來源。
- 已完成短工作的 wait_started 成功，wait_running 仍回 NotRunning。

CTest bounds failures/exits; Manager owns/cleans children. Bus protected-copy waiting/crash recovery, parent loss, Plugin rejection, and SDK consumers were also regressed. No native Linux/macOS or large-Module polling/allocation/callback workload measurements. Local build/context-*-build.log and *-tests.log are untracked.

故障與退出案例有 CTest 期限，Manager 持有及回收子程序。既有 Bus 保護讀者等待、
崩潰回收、父程序失聯、Plugin 版本拒絕及 SDK 消費端也在回歸範圍內。
Linux／macOS 未執行；未量測大量 Module 的輪詢、配置與 callback 負載成本。
本機紀錄為 build/context-*-build.log、build/context-*-tests.log，未納入版本控制。

<a id="共享鎖第二輪待處理事項"></a>

## Shared-lock integration: remaining work / 共享鎖接線：剩餘事項

Central admission, resource generations, private Host leases, stop cancellation, and confirmed-exit recovery are connected; [INSTANCE.md](INSTANCE.md) owns contracts/tests. Subsequent Param integration is complete; see [Param](../param/README.md).

中央 admission、資源世代、Host 私有 lease、停止取消與確認退出回收已接線，契約與
測試案例見 [INSTANCE.md](INSTANCE.md)。後續 Param 接線已完成，契約見 [Param README](../param/README.md)。

- [Windows and WSL results](INSTANCE_JOURNAL_VALIDATION.md#stage-3) cover admission, interrupted cleanup and cross-App restart. Apple Silicon checks cover the same admission and recovery cases. See the [native report](../sdk/MACOS_ENTRY30_VALIDATION.md).
- [Per-App recovery](INSTANCE_JOURNAL.md) retains prefix reservations without scanning global history.

- Windows 與 WSL 已驗證啟動排他、清理中斷復原與跨 App 重啟。新布局在 Apple Silicon 的並行與中斷復原實測見 [macOS 驗收](../sdk/MACOS_ENTRY30_VALIDATION.md)。
- 中央按 App 回收，永久保留前綴，無須掃描全域歷史。

<a id="2026-10-08-第二輪驗證"></a>

### Second-stage validation (2026-10-08) / 2026-10-08 第二輪驗證

Windows x64/MSVC Debug/Release built; all 61 suites obtained passing results (three Release build tests reran after toolchain environment setup). Coverage includes instance/locks/lock_protocol, existing fault/exit tests, and external SDK; details in [INSTANCE.md](INSTANCE.md).

Windows x64／MSVC Debug、Release 建置成功，各 61 套測試皆取得通過結果
（Release 的三套建置型測試補載工具鏈環境後重跑）。包含新增的 instance、locks、
lock_protocol、原有故障／退出測試及外部 SDK；詳細紀錄見 [INSTANCE.md](INSTANCE.md)。

<a id="context-log-與中央保存2026-10-08"></a>

## Context Log and central persistence (2026-10-08) / Context Log 與中央保存（2026-10-08）

context.log uses Host-owned adapter/separate Log Session; Plugin links API/fmt only. Central Manager owns collector/writer; framework entry sets the storage path. Normal shutdown drains OutputHub, then stops Log, then releases Control Service. Log setup failure is diagnostic, not a Module startup/stop failure; fatal remains separate. This historical Context change used entry 5/bootstrap v10; current versions are listed at the top of this page, requiring complete connected rebuilds. [Log](../log/README.md) owns API/backpressure/fence/capacity.

Context 增加 context.log；Host 持有 adapter 與獨立 Log Session，Plugin 僅連入 API／fmt。
中央 Manager 擁有 collector／writer；Framework entry 自動設定保存路徑。
正常停止先排空 OutputHub，再停止 Log，最後釋放 Control Service。
Log 建立失敗可診斷，不當作 Module 啟停失敗；fatal report 仍獨立。
該次 Context 布局更新為 Plugin entry version 5／bootstrap v10（目前版本見本頁開頭），需完整重新建置相連程式。
API、backpressure、fence 與容量見 [Log](../log/README.md)。

<a id="recorder-接線2026-10-12"></a>

## Recorder integration (2026-10-12) / Recorder 接線（2026-10-12）

Framework-only `detail::ContextImageAccess::subscribe()` now registers an owned
image callback on the inherited Context. Its returned `ImageSubscriber` must be
retained. It shares typed subscriptions' finite batches, same-Topic sequencing,
cross-Topic workers, notification waits, exception classification and callback
drain before `on_stop()`. No image callback is exposed to public Python or the
Context API. See the [Bus image contract](../message_bus/README.md#framework-image-subscriptions)
and [Recorder stage plan](../bag/IMAGE_RECORDING.md).

框架專用 `ContextImageAccess` 把通用映像 callback 接入既有 pump，仍須保留訂閱 handle。
同 Topic 序列、跨 Topic 並行、通知等待、故障分類與停止排空規則均共用；
Recorder 已改用這條路徑；Python 公開介面維持 typed 訂閱，沒有公開 raw image API。
該輪 Context 訂閱派送結構改變時，Plugin entry 升至 23。現行版本及重建要求見本頁開頭。

Context list_topics(after) borrows the existing Host Bus Client/control Session. Bag Recorder is Manual: main calls pumpOnce and bounded periodic discovery; a dedicated disk worker writes. config::bag_stop_timeout is 30 seconds for the built-in recorder. CMake STOP_TIMEOUT_CONFIG changes only that ModuleType policy, not other defaults or central shutdown. See [Bag](../bag/README.md).

Context 新增 list_topics(after)，仍借用 Host 的既有 Bus Client／控制 Session。
Bag Recorder 是 Manual Module：main 呼叫 pumpOnce 與有界週期探索，另有一個專用磁碟 worker。
內建錄製 Module 的收尾期限使用 config::bag_stop_timeout（30 秒）；CMake module helper 的
STOP_TIMEOUT_CONFIG 只調整該 ModuleType policy，不改其他 Module 預設或中央關閉政策。
見 [Bag README](../bag/README.md)。

<a id="source-擁有實例命名與公開-cmake-接線2026-10-12"></a>

## Source-owned instance names and public CMake integration (2026-10-12) / Source 擁有實例命名與公開 CMake 接線（2026-10-12）

- add_module replaces vinc_add_process_module and accepts no MODULE_BASE_NAME. ModuleType has no module_base_name and central catalog has no instance-name default.
- Parameterless Plugin create calls the Module constructor. BaseModule("name") proposes a default or on_name supplies it. Empty proposals yield InvalidName; names are never derived from type/target or suffixed automatically.
- Before approval get_module_name is a possibly empty source proposal; only after on_name/central approval is it official. MID allocation and Context availability are unchanged.
- Python source receives no central default name. Default on_name requires --name; custom hooks may return source-defined names. Central does not execute Python to discover names beforehand.
- Restart reruns identical source/arguments and compares the approved old name. Renaming fails; reserved-command/name conflicts are checked on submission without advance knowledge of source defaults.
- That migration used entry 6/bootstrap v11; current versions are listed at the top of this page. Historical version numbers below describe their own stage. Connected C++ programs/Python extensions must rebuild together.
- [SDK functions](../sdk/README.md#公開-cmake-functions) document configuration/generation order and usage.

- `add_module()` 取代 `vinc_add_process_module()`，不接受 MODULE_BASE_NAME。
  ModuleType 移除 module_base_name；中央 catalog 不再包含預設實例名稱。
- C++ Plugin create 改為無參數，呼叫 Module 的無參數建構子。Module 可在建構子以
  BaseModule("name") 提供預設提案，或覆寫 on_name。未提供名稱且 hook 返回空字串，
  中央回報 InvalidName；不從種類／target 名稱推導實例名稱，不自動加尾碼。
- `get_module_name()` 在中央核准前是 source 的提案，可能為空；完成 on_name／中央核准後
  才是正式名稱。MID 仍由框架配置，Context 的服務使用時機不變。
- Python source 不再收到中央提供的預設名稱；既有預設 on_name 仍要求 --name，
  自訂 hook 仍可直接回傳 source 定義的名稱。中央不執行 Python 來預先取得名稱。
- 重啟重新執行相同 source／啟動參數，由中央比對上次核准名稱；改名仍拒絕。
  保留命令與名稱的衝突在 Module 提交名稱時拒絕，無需預先知道 source 的預設名稱。
- 該次 Plugin entry **6**、bootstrap **v11**（目前版本見本頁開頭） 移除原有名稱傳遞，舊 Plugin／Host 明確拒絕。
  下方或前文歷史驗證中的版本號是當時版本；所有相連 C++ 程式與 Python 擴充須重新建置。
- 完整 functions 使用方式與配置／生成時序見 [SDK README](../sdk/README.md#公開-cmake-functions)。

<a id="雙時間-metadata-abi2026-10-13"></a>

## Dual-time metadata ABI (2026-10-13) / 雙時間 metadata ABI（2026-10-13）

BaseMessage gained monotonic publication time while timestamp became Unix time. That migration used entry 7/bootstrap v12; current versions are listed at the top of this page. Rebuild central/Host/Plugin/Python together; old entries reject. General control/lifecycle remained unchanged. See [Bus metadata](../message_bus/README.md#雙時間發布-metadata2026-10-13) for fields/failures.

BaseMessage 新增單調發布時間，原 timestamp 改為 Unix 時間；當時 Plugin entry 更新至 **7**、bootstrap marker 至 **v12**（目前版本見本頁開頭）。中央、Host、Plugin 與 Python 擴充須一起重建；舊入口拒絕。
一般控制協定與生命周期不變，欄位及失敗契約見 [Message Bus](../message_bus/README.md#雙時間發布-metadata2026-10-13)。

<a id="rpc-接線2026-10-14"></a>

## RPC integration (2026-10-14) / RPC 接線（2026-10-14）

Context adds register_rpc/rpc_client/call_rpc/rpc_stats; [RPC](../rpc/README.md) owns typed APIs, capacity/timeouts/faults, and Python contracts. Pump dispatches a fixed RPC batch without endlessly following new callbacks. Independent watchdog maintains heartbeat; escaping callback exceptions latch Module failure.

Context 提供 register_rpc、rpc_client、call_rpc、rpc_stats；完整 typed API、容量／逾時／故障與 Python
契約見 [RPC README](../rpc/README.md)。RPC 控制事件在 pump 固定批次派送，新增 callback
不在同一輪無限追送；heartbeat 仍由獨立 watchdog 維護。逃出 callback 的例外鎖定 Module 故障。

Central owns one RpcManager worker; Host owns unique RPC integration; Plugin keeps only Context facade/application closures. Normal stop seals new work; confirmed OS exit precedes dead-party slot recovery. A full central inbox retains the current control frame for retry rather than dropping transfer completion/release. Current entry/bootstrap versions are listed at the top of this page; rebuild Host/Plugin/SDK together.

中央持有一個 RpcManager worker，ModuleHost 持有唯一 RPC Host 接線；Plugin 只保留 Context
facade 與應用 closures。正常停止封住新工作，確認 OS 退出才回收死亡方共享槽位。
中央 inbox 滿時保留當前控制 frame 延後重試，不丟棄 transfer 的完成／釋放通知。
RPC 接入當時的 Context 布局為 Plugin entry 8／bootstrap v13；當前版本見本頁開頭，需完整重建 Host、Plugin 與 SDK。

<a id="context-唯讀-topic-診斷2026-10-25"></a>

## Context read-only Topic diagnostics (2026-10-25) / Context 唯讀 Topic 診斷（2026-10-25）

context.inspect_topics(after) uses the existing Host Client/authenticated Session for bounded Bus diagnosis. Like list_topics, it is an ordinary read-only service, without central authority or privilege granted by name/official claims. Failures wrap as ModuleSystem BusFailed/AccessMessageBus with lower causes. No Context fields, workers, RPC singleton, or independent controls were added; see [Bus contracts](../message_bus/README.md#唯讀診斷與-reader-計數2026-10-25). UI HTTP workers do not call it: UI Manual main processes admitted query jobs. Existing pump/heartbeat/stop policy is unchanged.

`context.inspect_topics(after)` 透過既有 Host Client／認證 Session 取得有界 Bus 診斷。
它與 list_topics 一樣是普通唯讀服務，並非中央管理身分，也不因 Module 名稱或 Plugin 自稱官方提權。
Bus 的失敗以 ModuleSystem BusFailed／AccessMessageBus 包裝，保留下層原因。
沒有新增 Context 欄位、worker、RPC singleton 或獨立控制服務；詳見 [Bus 契約](../message_bus/README.md#唯讀診斷與-reader-計數2026-10-25)。
UI HTTP worker 不呼叫此 API，由 UI Manual main 處理已受理的查詢。現有 pump／heartbeat／停止契約不變。

## Read-only Module queries / 唯讀 Module 查詢（2026-10-27）

`Context::list_modules(MID after, Deadline)` returns `Result<ModulePage>`. `after=0`
starts a scan; `next=0` ends it. A page contains at most eight `ModuleInfo` entries
(MID, name, ModuleType, ModuleState, notification diagnostics and [health](MODULE_HEALTH.md)), sorted by strictly increasing MID. Retained
stopped/failed records and Modules without Bus registrations appear; launch arguments,
paths, credentials and unstarted ModuleTypes never appear. Names can be empty until
registration. Each authenticated Context can read these diagnostics; this is not
administrative authority. The new C++ diagnostic API is not a Python binding yet.

`Context::list_modules` 回傳最多 8 筆身分、生命週期、通知診斷與[業務健康](MODULE_HEALTH.md)資料，以 MID 遞增分頁；0 為初始／結束游標。
保留停止／失敗及沒有連線的 Module；名稱登記前可為空，不暴露路徑、參數、憑證或未啟動的
ModuleType。所有已驗證的 Context 均可唯讀查詢，不增加管理權。本輪新增 C++ 診斷 API，
尚未提供對應 Python 綁定。

The Host-owned `ModuleQueries` admits one request, uses the existing watchdog receiver,
and reports Busy/Timeout/Cancelled without killing a healthy Module. Late replies are
retired. The supervisor defers collection until releasing the requester Record mutex;
it holds the registry mutex during the bounded page scan and locks one active Record at a time.
Pages are independently sampled, with no global atomicity or restart-history promise.
The caller supplies a deadline for each call; a shared whole-scan deadline is optional. `Context::list_topic_connections` wraps
Bus errors into ModuleSystem; its pagination/timeout contract belongs to the
[Message Bus README](../message_bus/README.md#read-only-connections).

Host 只允許一筆查詢，沿用 watchdog 接收；Busy、Timeout、Cancelled 不讓健康 Module 死掉，
晚到回覆丟棄。中央先離開 requester Record 鎖才收集，任何時刻最多持有一個 Record 鎖。
各頁獨立取樣，不保證全域原子性；呼叫端提供每次查詢期限，也可自行共用總期限。Context 的 Bus 查詢會包回 ModuleSystem 錯誤。

ContextRuntime's virtual interface changed: rebuild all connected C++ components,
SDK consumers and Python native extensions. That change introduced Plugin entry 10/bootstrap v16. Current versions are listed
at the top of this page; old combinations are explicitly rejected. No ABI compatibility promise
has been added.

ContextRuntime 虛擬介面改變，中央、Host、Plugin、SDK consumer 與 Python 原生擴充均須重建。
該次更新使用 Plugin entry 10／bootstrap v16；目前版本見本頁開頭，未新增 ABI 相容保證。

### RPC synchronous Host wiring (2026-11-06) / 同步 RPC 接線

Plugin entry 15 adds Context-owned pump-thread identity and `ContextRuntime::module_name()`.
The guard rejects blocking RPC from the current pump thread before admission, including
Host-dispatched command hooks that enter Plugin code. Other threads remain allowed. Host
owns request-specific wait/cleanup records; no extra worker or Plugin control service exists.
Full APIs, lifetime and validation are owned by the [RPC README](../rpc/README.md#synchronous-calls).

Windows Debug/Release and WSL Release each passed the focused 13-test RPC/Context/Plugin/
fault suite. Later macOS source/Python/SDK acceptance is linked in the RPC README; these original runs cover only their recorded scope. Existing user-thread shutdown responsibilities remain.

Plugin entry 15 加入 Context 本體的 pump 執行緒紀錄；Shell hook 跨 Host／Plugin 也會受防護。
同步等待／回收由 Host 負責，未新增背景執行緒。Windows 兩組態與 WSL 各 13/13；
後續 Mac、Python 與 installed SDK 結果見 RPC README，各紀錄保留原版本範圍。

## Reusable RPC Context wiring / 可重複 RPC Context 接線

Plugin entry 16 adds the revocable endpoint owned by Context's RPC facade. C++ and Python
issue reusable RpcClients without owning another control service. Stage-3 Windows/WSL
validation, Python GIL/exception behavior and subsequent installed-SDK/macOS acceptance
are maintained in the [RPC record](../rpc/README.md#integration-acceptance).

Plugin entry 16 加入 Context 持有的可撤銷端點，C++／Python 沿用 Host 單一通訊服務。
實際驗證、installed SDK 及 Mac 結果統一見 RPC 紀錄，避免重複維護。

## macOS 來源功能補驗（2026-11-11）

[第二階段報告](MACOS_SOURCE_FUNCTIONAL_VALIDATION.md)補齊 entry-19 的來源 Python／GIL、
parallel pump、十項 RPC、Recorder 與三項 Param 遷移 Debug／Release 功能驗收，
並保留兩項首輪失敗及共用 fixture／教學輸出的最小修正。後續乾淨 SDK-only 見下節；最新成本結果見 [Mac 補驗](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。

### macOS 第三階段交付補驗（2026-11-11）

[乾淨 SDK／搬移報告](../sdk/MACOS_SDK_DEPLOYMENT_VALIDATION.md)補齊目前 entry-19 的
Debug／Release SDK-only C++／Python／App、多 App／System Module 隔離、公開標頭與部署位置。
功能補驗已完成；當時未執行成本矩陣，後續結果見 [Mac 補驗](../sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。來源／Host 歷史報告維持各自測試範圍。

### Paged Topic browsing / Topic 分頁查閱

`Context::query_topics(TopicQuery, Deadline)`, `query_topic_diagnostics(TopicQuery, Deadline)`
([batch summaries](../message_bus/TOPIC_DIAGNOSTICS.md)) and `inspect_topic(name, Deadline)`
use the existing Host-owned Client. They add no Context fields or worker and no
management privilege. Failures wrap as BusFailed/AccessMessageBus, preserving causes.
These C++ readonly APIs are not Python-bound in this stage. Paging, exact-lookup,
missing/failed distinction and restart cursor rules belong to the
[Bus query contract](../message_bus/README.md#topic-browsing).

Context 提供分頁篩選、分頁診斷摘要及單筆精確診斷，沿用 Host Client／watchdog，不讓 HTTP worker
直接操作 Context。錯誤仍包成 ModuleSystem 並保留原因；規則由上述 Bus 契約維護。
