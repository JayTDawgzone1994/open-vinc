# Topic capacity validation / Topic 容量驗證

2026-12-16 的 Apple Silicon 實測、工具鏈與仍待驗證的規模見 [macOS entry 30 驗收報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

## Stage 1 — 2026-12-11

**This is a reproducible failing baseline, not acceptance of the new feature.**
**這份報告證明回歸能抓到舊限制，不代表功能已修好。**
Production baseline: `638237189e2ae1fe03cd542e883b4e39be5b1eb2`, equal to the freshly
fetched `origin/develop`. Runtime, protocol, Param and UI implementation files are
unchanged. Test sources and instructions: [capacity suite](tests/capacity/README.md).
Decisions and remaining work: [contract](TOPIC_CAPACITY.md).

## Environment / 環境

| | Windows | Linux |
| --- | --- | --- |
| OS | Windows x64, build 26300 | WSL2 Ubuntu 24.04.5, kernel 6.18.58.1 |
| CPU | AMD Ryzen 7 5700X3D; same physical host | 16 logical CPUs exposed |
| Compiler / STL | MSVC 19.51.36257, accompanying MSVC STL; toolset directory 14.51.36231 | GCC 13.3.0, accompanying libstdc++ |
| CMake / generator | 4.3.2 / Visual Studio 18 2026, SDK 10.0.26100 | 3.28.3 / Ninja |
| Configuration | Debug | Debug |
| Frontend | Node 24.19.0, existing UI TypeScript | Existing Linux Node 24.19.0, same TypeScript source |

JSON headers and TypeScript come from the existing checkout's dependency tree;
this fixture did not install dependencies or update lockfiles. Linux tests ran as
WSL root: this is **not** evidence about unprivileged permissions or FD exhaustion.
The controlled collision is exclusive creation, not an OS permission test.

## Results / 結果

C++: **16 cases, 6 pass and 10 fail as predicted**, with the same classifications
on Windows and WSL. Windows ran the final suite three times; WSL retried each of
the 10 failing cases three times. No timeout/crash is accepted as a reproduction.
Node boundary suite on both platforms: **3 pass, 2 fail**.

| Case / 案例 | Original observation / 修復前實測 | Required outcome / 新契約 |
| --- | --- | --- |
| Monitor, 257 Topics | `Ui / CapacityExceeded / InspectTopics`; unavailable | 可分頁遍歷，不停用整個面板 |
| Monitor, 256 Topics × 32 Publishers, 256-byte names | `Diagnostic snapshot exceeds UI budget` | 不收齊全部 diagnostics 才檢查 4 MiB；逐頁按需查 |
| Preview last Topic of 257 | `empty`; same unknown schema with 2 Topics gives `unknown` | 不因清單超限假裝沒有 retained data |
| Graph, 1,025 Topics | `Ui / CapacityExceeded / Graph` | 可分批遍歷 |
| Graph, 257 Modules | 同上 | 不把 Module 總量變成替代 Topic 上限 |
| Graph, 16,385 connections | 同上 | 不把端點總量變成替代 Topic 上限 |
| Graph JSON, 512 Topics / 16,384 connections | 同上；每個名稱 256 bytes，JSON escape 超過 8 MiB | 不因整圖 JSON 大小拒絕，逐頁傳輸 |
| Bus quota 0 | `MessageBus / InvalidArgument / Create` | 0 代表停用總額度，仍可建立 Bus |
| Default quota | `1073741824` bytes | 0 |
| Valid Publisher defaults with 1,024-byte quota | `InvalidArgument / Advertise` from defaults validation | 尺寸合法性不受總額度影響；實際配置另做准入 |
| Browser search for unloaded name | HTTP request does not contain search term | 搜尋交給 registry，而非只篩本頁 |
| Browser Graph, 1,025 Topics | `Graph topic limit exceeded` | 移除前端總量門檻，保留逐筆驗證 |

The six passing C++ controls are small Topic listing, small unknown-schema preview,
small Graph, checked alignment/multiplication overflow, injected reservation failure
with successful native retry, and native payload-create collision cleanup.
The three passing browser controls are stale reply isolation/disposal, small Graph,
and rejection of a malformed Topic name. These guards must survive later changes.

原生故障案例確認：payload 同名建立失敗確實走到 `CreatePayload`，保留 OSAL
`AlreadyExists / CreateSharedMemory` 原因。Windows native code 183、Linux errno 17。
先建立的 control 名稱已清掉，journal 預留撤銷；既有 payload 物件仍能開啟，
測試最後自行關閉／移除它。這不等於已驗所有 create/map 或 journal 故障。

## Evidence and interpretation / 證據與解讀

- Topic Monitor fixture supplies one diagnostic record per page through the real
  encoder/decoder; Graph supplies at most 32 connections per page through its real
  codec. Large inputs are not malformed oversized single protocol frames.
- The JSON-byte cases stay within old count ceilings. Graph uses legal quoted
  Topic names to exercise JSON expansion; this is separate from the count cases.
- UI collectors are real code, but Context is a test-only transport facade.
  The empty message catalog tests unknown-schema behavior only. There are no real
  Module processes, publishers or HTTP requests in these UI cases.
- The frontend runs actual panel/model source in a controlled Node VM with a
  minimal DOM; delayed replies resolve after cancellation intentionally. The old
  reply cannot replace the newer result, and dispose clears timers.
- Tests use real nonzero failures and are isolated from the default test suite
  while red. Future API adapters must preserve the workloads and end-to-end
  traversal expectations; merely increasing constants is not a valid fix.

保留的本機原始紀錄（不當成可搬移的發行產物）：

- Windows: `build/capacity-windows/build.log`, `ctest-1.log` through `ctest-3.log`,
  corresponding `results-*.xml`, and `browser.log` in this topic worktree.
- WSL: `/home/jay/vinc-capacity-stage1/build.log`, `repeated.log`, `repeated.xml`,
  and `browser.log`. Earlier single-run `ctest.log` is retained. An earlier shell
  loop expanded its output suffix to an empty string, so `ctest-.log` is **not**
  evidence of three separately retained runs; final repetition uses CTest directly.

Initial harness compile errors (namespace ambiguity and access-enum spelling)
were corrected only in tests. A sandboxed Windows MSBuild did not progress;
it was stopped and the native build rerun with approval. Neither attempt is a
production failure. Existing GCC missing-initializer and MSVC C4819 warnings
remain visible in the raw build logs; this task does not refactor those targets.

## Stage-1 remaining validation (historical) / 第一階段當時待驗（原始紀錄）

No functionality is implemented by this stage. Live Param changes, accounting,
all native fault stages, full HTTP/Host/central paging and search, real visual
acceptance, installed SDK/relocation, Release and cost comparisons remain in
stages 2–4. macOS must run the same source and native behavior tests; older Mac
acceptance reports do not cover this work. No claim of unlimited OS RAM or browser
scale follows from these regressions.

<a id="stage-2"></a>

## Stage 2 — 2026-12-11 / Bus 預算與 Param

Implemented on `codex/topic-capacity-contract`, based on `6382371`, still uncommitted
at validation. The [Bus budget contract](../message_bus/SHARED_BUDGET.md) now applies.
UI implementation, HTTP formats and frontend code remain unchanged; stage 1's
original failures above are retained, not rewritten as passes.

本階段已接入 `vinc.message_bus_max_shared_bytes`，預設 0；尺寸合法性與總額度分離。
沒有新增執行緒、訊息熱路徑 Param 查詢或變更協定。下列是本輪新實測，
不是把前一輪紀錄重新標示成功，也不是完整專案驗收。

### Environment and results / 環境與結果

Same CPU, OS/compiler/STL versions as stage 1. The full source build now uses
**Ninja Debug** on both platforms, `BUILD_TESTING=ON`, `VINC_BUILD_APPS=OFF`.
The original Windows standalone capacity fixture still uses the VS generator.
Dependencies retain the repository's pinned submodule revisions; no global tool
installation or version upgrade was performed. WSL tests ran as root.

| Validation / 驗證 | Windows x64 / MSVC 19.51 | WSL Ubuntu 24.04 / GCC 13.3 |
| --- | --- | --- |
| Bus/Module/Param selected source regressions | 30/30, 63.46 s | 36/36, 67.47 s |
| Supplemental suites | 5/5, 18.74 s | `param.values` 1/1, 0.04 s |
| Original six Bus capacity cases, unchanged assertions | 6/6, 0.13 s | 6/6, 0.02 s |

The Windows supplement covers `message_bus.module`, `app_restart_isolation`,
`topic_limit_param`, `release_routes`, and `param.values`. WSL's main selection
already includes the three recovery/limit/routes cases plus three POSIX FD tests;
it does not include `message_bus.module`. Thus these are **35 Windows / 37 Linux
selected source cases**, not identical whole-project CTest runs.

Windows 額外五項含多程序 Bus、雙 App 同名 Topic 重啟隔離、Topic 上限／141 筆回收與
Param 數值。Linux 主組已含後三項及三個 FD 耗盡案例，未跑 `message_bus.module`。
兩平台原始 `budget_zero`／`budget_default`／`budget_independent` 三項由紅轉綠；
算術、清理、原生名稱碰撞三項繼續通過。UI／browser 原始失敗留待第三階段。

### What the tests establish / 證據邊界

- `message_bus.shared_budget`: real Socket control and native mappings verify
  one-byte-short rejection, exact fit including counter, one budget read per
  registration, existing traffic after lowering, no-cost subscription, source
  read failure, release without reading Param, reuse, zero and uint64 overflow.
- `module.publisher_defaults`: real Param persistence/consumers verify uint64
  type/range, Limited/None, saved overrides, no implicit save, two independent
  instances, failed reads, and valid dimensions unchanged under a tiny quota.
- `message_bus.defaults_process`: real Manager/Host/Plugin startup, reduction to
  one byte, rejected new Publisher with preserved cause, existing publication,
  live increase, release below usage, and restoring unlimited admission.
- `message_bus.budget_mapping_failure`: private test target substitutes one OSAL
  map Result after native creation, at counter/control/payload separately. It
  verifies cleanup of native names and journal entries, preserved cause, a live
  first ring, and retry at an exact two-ring quota. **This is not a native Windows
  low-memory fault injection.** The fault hook is absent from production builds.
- Existing counter/reservation tests exercise real exclusive-name collisions on
  both platforms and retain uncertain journal cleanup. Linux additionally wraps
  native `ftruncate`, `mmap`, `shm_unlink`, and uses FD limits at counter/control/
  payload creation; existing communication and re-registration are checked.

映射替身只用於私有測試 executable，正式庫不含注入登記或呼叫。
Windows 未刻意耗盡 RAM，也未攔截 `MapViewOfFile`；Linux 的 native wrapper 與 FD
限制是另一層證據。兩者都不能推論 OS OOM kill 可恢復，或保證任意大配置成功。

### Reproduction and retained logs / 重跑與紀錄

Build the normal targets `message_bus_cleanup_tests`, `message_bus_defaults_process_tests`,
`module_publisher_defaults_tests` and their dependencies, then:

```sh
ctest --test-dir <build> -C Debug --output-on-failure -R '^(message_bus\.(shared_budget|budget_mapping_failure|defaults_process|counter_registration)|module.publisher_defaults)$'
ctest --test-dir <capacity-build> -C Debug --output-on-failure -R '^capacity\.(budget_.*|arithmetic|cleanup|native_failure)$'
```

Full selection logs retain every actual test name and result:

- Windows: `build/budget-win-debug/{build-stage2,build-extra,tests-stage2,tests-extra,focused}.log`;
  `build/capacity-windows/{build-stage2,tests-stage2}.log`.
- Linux: `/home/jay/vinc-budget-debug/{build,build-stage2,tests-stage2,values}.log`;
  `/home/jay/vinc-capacity-stage1/{build-stage2,tests-stage2}.log`.

An initial Windows full-source configure used a VS generator; Tcl correctly
rejected it because this integration requires Ninja. A fresh Ninja directory
configured and built successfully. Existing GCC missing-initializer warnings
remain in the logs. Neither is counted as a functional test failure.

### Remaining acceptance / 後續驗收

Release, clean installed SDK/relocation, full-project tests and cost comparison
belong to stage 4. Native macOS must validate this same revision's budget, Param,
fault/recovery and later UI/SDK behavior; see the [root TODO](../../../TODO.md).
No third-stage UI behavior or browser visual acceptance is claimed here.

第二階段只涵蓋預算。UI 分頁與整合驗收分別記錄於下方第三、第四階段。
macOS 待驗已列 TODO，舊 Mac 報告不能替本輪新增契約背書。


<a id="stage-3"></a>

## Stage 3 — Paged UI / 第三階段 UI 分頁（2026-12-11）

Source: `6382371` plus the uncommitted stages 1–3 on `codex/topic-capacity-contract`.
This record does not claim publication. Same host/compilers as above; normal source
builds use Ninja Debug on both platforms. Windows Chrome is the installed browser
selected by `VINC_UI_BROWSER_CHANNEL=chrome`; Node is 24.19.0. Dependencies and
lockfiles were not upgraded. WSL ran as root; no native macOS run is claimed.

### Results and evidence boundaries / 結果與證據邊界

| Check | Windows | WSL Ubuntu 24.04 |
| --- | --- | --- |
| Standalone controlled capacity suite | 16/16, 11.02 s | 16/16, 5.65 s |
| Bus query/error protocol, Context, UI codec/history/server/Module | 7/7, 28.73 s | 7/7, 22.48 s |
| Browser DOM/state/graph cases | Chrome 10/10, 33.0 s | Not run in a Linux browser |
| TypeScript / Node VM boundary tests | typecheck; 5/5 | Native C++ coverage above; no separate VM claim |

The capacity suite executes production UI collectors against a test Context facade.
It traverses **4,001 Topics**, **257 Modules**, **1,025 Topic graph nodes** and
**16,385 endpoint registrations**, preserving the old count/byte workloads.
The dense diagnostics case returns more than 4 MiB across bounded requests, and the
dense graph exceeds its former whole-response threshold across pages. It also checks
exact off-page lookup, new Publisher/schema measurement baselines, removal, stop and
foreign graph-generation cursors. This is not a 4,001-Topic full-App load benchmark.

`message_bus.topic_queries` uses real BusManager, control Sessions and Client:
257 subscriber-only registrations, empty scan pages with forward progress, lookup
beyond two 128-entry scans, all-row traversal, exact/missing diagnostics, filter-bound
and foreign-generation cursors, and Session usability after rejection. Codec tests
reject truncation at every byte, wrong versions, trailing bytes and invalid cursors.

`ui.module` uses real Host/Plugin processes and shared memory: known payload/MID,
Hz, collision red/yellow/green recovery, unknown schemas, idle preview Reader release,
Module pages (nine isolated Modules), same-Topic endpoint pages (40 subscriptions),
stopped-record retention, endpoint cleanup, UI disable/enable and normal shutdown.
A final follow-up also exercises filtered Topic/schema queries and sampling policy
through HTTP → UI main → Host → central, plus completed empty search: Windows
ui.module 1/1 (17.54 s) and WSL ui.module 1/1 (14.88 s).

Browser fixtures test backend pagination/search, stale replies, selected off-page
preview, initial Measuring, schema selection, 1,025-Topic graph traversal, partial
failure marked Incomplete, manual-only refresh, dragging, safe text, pause/dispose,
light/dark theme and mobile width. These are HTTP fixtures, not native payload tests.
Screenshots were inspected for the new Topic page, light Topic theme, dark Graph/mobile
and partial Graph failure. The latter preserves the viewport; Fit view may be needed
when a partial graph's remaining nodes are outside the preceding full graph's view.
No cross-browser or large-layout performance claim is made.

本輪兩平台各 16 項受控容量、7 項真實程序／協定相關測試通過；Windows Chrome 10 項、
TypeScript 及 Node VM 5 項通過。大數量 collector 使用受控 Context 替身；真實 Host 測試
另外驗證 HTTP／中央接線、共享訊息、碰撞、預覽 Reader 回收及正常停止。不可混成
「完整 App 已實測 4,001 Topic 負載」。畫面已檢視，沒有拿 WSL 結果替 Mac 背書。

### Failures retained and resolved / 保留的失敗與修正

- The first Client query fixture reused a Session with manually assigned request IDs;
  Client's sequence then collided and closed it. Separate registration/query Sessions
  fixed the fixture; no product timeout was relaxed.
- An added dense-history fixture changed the first Publisher ID and broke the codec's
  sorted-order contract. Replacing the last ID keeps a legitimate new identity; the
  same baseline-reset assertion passes on both platforms.
- HTTP duplicate-input tests exposed cpp-httplib collapsing identical pairs before
  `params` inspection. UI now checks raw field count as well; identical/conflicting
  duplicate `api` parameters return 400 on both platforms. Upstream code is unchanged.
- New codec-test compilation initially missed a local namespace alias; it was fixed
  before running acceptance. Direct MSVC builds without vcvars failed on missing STL
  includes; the validated builds use the configured developer environment.
- The first browser launch lacked Playwright's downloaded browser. Existing Chrome
  was used instead, with no installation. A theme assertion raced detached table rows;
  it now retries the actual contrast assertion. A drag assertion incorrectly included
  selection z-index; it now checks the position transform. No production color or
  drag contract was relaxed.

Earlier stage-1 failures above remain unchanged. Failed stage-3 native logs are
retained as `tests-stage3-first.log`, alongside final logs. Tests use ephemeral UI
ports and stop their own processes, not other developers' applications.

### Reproduction / 重跑

```sh
ctest --test-dir <source-debug-build> --output-on-failure -R '^ui\.(module|graph|topics|server)$|^module.context$|^message_bus\.(topic_queries|error_protocol)$'
ctest --test-dir <capacity-build> -C Debug --output-on-failure
npm --prefix src/vinc/ui/web run typecheck
node --experimental-vm-modules src/vinc/ui/tests/capacity/browser.mjs src/vinc/ui/web/node_modules/typescript
```

Browser tests use `VINC_UI_BUILD=<source-debug-build>` and optionally
`VINC_UI_BROWSER_CHANNEL=chrome` with `npm --prefix src/vinc/ui/web test`.
Windows build logs/results: `build/budget-win-debug/{build-ui-final4,tests-stage3-final,
build-integration-final,module-stage3-final,browser-stage3-final}.log`;
`build/capacity-windows/{build-stage3-final,tests-stage3-first,tests-stage3-final}.log`.
WSL results: `/home/jay/vinc-budget-debug/{build-ui-final,tests-stage3-first,
tests-stage3-final,module-stage3-final}.log` and
`/home/jay/vinc-capacity-stage1/{build-stage3-final,tests-stage3-first,tests-stage3-final}.log`.
Screenshots remain local under `build/budget-win-debug/ui-*.png`.

### Remaining acceptance / 尚待驗收

Stage 4 owns full Debug/Release integration, clean installed SDK/custom-message
consumers, relocated deployment, two-App isolation and measured CPU/memory/latency/
traffic costs. The SDK multi-App test reader is adapted to Graph API 3, but was not
run as a clean installed SDK acceptance in stage 3. Native macOS must rerun this
revision's query, lifecycle, budget/cleanup, browser and SDK cases; see TODO.
Module enumeration retains the existing Manager record-snapshot implementation
and its framework record limit; this change does not claim its CPU cost is independent
of Module count. Stage-4 cost measurements must include it. Topic/connection browsing
does not collect a whole registry before returning pages.
Preview still instantiates known message types; large-catalog compilation remains
its separately recorded issue. No claim of unlimited browser memory or layout speed.

第三階段結束時，Release、乾淨 SDK、搬移與成本尚待驗收。結果見[第四階段](#stage-4)。
本輪沒有改一般 Module 權限、Reader 保護、訊息布局或既有等待／回收政策。

<a id="stage-4"></a>

## Stage 4 — 2026-12-14 / 整合、部署與成本

Based on `6382371` plus the working changes on `codex/topic-capacity-contract`.
The earlier stage results above describe their own revisions.

### Real App / 搬移後的真實 App

Windows and WSL Release each passed the [standalone consumer](tests/capacity/README.md)
using a fresh installed SDK, its own `CostSample.msg`, a second copy of the
installed App and ephemeral loopback ports. The test used the real central,
Publisher process, UI and Recorder. The HTTP token stayed local.

1. Register 128 Topics and retain one sample per Publisher. Check ordered Topic
   pages, all Graph Publisher edges and exact preview of `cost/t99`.
2. Set `vinc.message_bus_max_shared_bytes` to 1. Require the specific Bus
   resource-exhaustion diagnostic, unchanged registrations and retained preview.
3. Set it to 0. Retry in the same Module. Verify all 257 names and 257 publishing
   endpoints, including no duplicates. Search to the last key across empty
   continuation pages, read the retained sample, ping the Module and verify exit.

Windows／WSL 的 Release 搬移 App 皆通過。這項測試故意降低框架額度，
沒有耗盡作業系統 RAM。數千筆的規模測試仍是第三階段的受控來源。
首次編寫測試 Module 時遺漏純虛擬命令介面，補上後又發現 Shell 會傳入實例名稱；
已修正測試端參數判斷，未改框架命令契約。

### Topic requests / 查詢交接

- With one actual Publisher, 10 alternating search edits 320 ms apart in Windows
  Chrome produced 10 HTTP 429s (two lists and eight previews). Independent
  timers could compete for the same native mailbox. Serializing reads in the
  Topic plugin gave 34 successful responses and zero 429s in the same exercise.
- With 128 Publishers and 150 ms between edits, cancelling an in-flight HTTP
  request still left native work running. The first serialized version saw
  eight 429s. Queued cancelled requests now skip dispatch. Only the next request
  following an in-flight cancellation can retry a 429 once after 50 ms, using
  the original 3 s deadline. Native admission and other clients are unchanged.
- Final Windows Chrome observation with 128 Topics, three runs of ten edits.
  76 / 74 / 75 successful responses and **four HTTP 429s in each run**.
  Observing the actual panel in its shadow root found no disconnected or
  unavailable state. The selected preview remained readable. The initial
  observer used the document root and failed to attach, so those attempts
  provide no visual evidence.
- Type checking, the initial 10 Chrome workspace tests and 7 controlled Node cases passed.
  The controlled tests include skipped obsolete work, failure releasing the
  next request and persistent 429 rejection without an unbounded retry loop.

實際瀏覽器仍可能收到忙碌回覆。驗證重點是官方面板可從自身切換造成的短暫競爭
恢復，沒有承諾多個瀏覽器同時查詢也一定成功。

### Reproduction / 重跑

Use the stage 1 machine and compiler versions with Ninja for both full builds,
Windows CPython 3.13.12 and WSL system Python 3.12. Build Debug and Release in
separate directories. Set `$python` to a matching CPython with development files.
Run one full suite per OS at a time. Keep 31411 free for the SDK fixtures which
exercise intentional port contention. The standalone consumer uses port 0.

```sh
cmake -S src -B "$out" -G Ninja -DCMAKE_BUILD_TYPE="$config" -DBUILD_TESTING=ON -DVINC_BUILD_APPS=ON -DVINC_INSTALL_SDK=ON -DVINC_TEST_SDK_PYTHON_EXECUTABLE="$python"
cmake --build "$out" --parallel 6
ctest --test-dir "$out" -C "$config" --output-on-failure --timeout 300
```

See [capacity test instructions](tests/capacity/README.md) for the consumer and VM.
Run `npm --prefix src/vinc/ui/web run typecheck` and the stage 3 Playwright command
against the current build. Windows uses the x64 developer environment and UTF-8.

The first WSL mounted-source build hit the [known Tcl deployment lock timeout](../../../library/tcl/README.md).
Retried from a native WSL copy, retaining the pinned upstream checkouts. The
copy initially lacked Git metadata for revision checks and the executable bit
on Tcl configure. Restored the dependency links and script permissions.
No timeout or resource protection was disabled.

### First failures and rechecks / 首輪失敗與重測

- Windows Debug initially passed 184 of 185. `sdk.installed_application`
  used legacy URLs and received HTTP 400. The installed consumer now requests
  Topic API 2 and Graph API 3 and checks both the custom sample and the
  publishing endpoint. After rebuilding, the failed test, all five UI tests
  and `app.system_services` passed together (7/7). This was a targeted rerun.
- WSL Debug initially passed 195 of 197. The staging copy linked the entire
  Kconfiglib directory instead of copying its contents. The installed SDK
  inventory tried to hash a directory. The copy also omitted
  `tests/sdk_consumer/verify.cmake`, so `sdk.external_consumer` could not
  start. Restored both inputs, kept the checks intact and installed the
  standalone SDK under a new prefix. The relocated 257-Topic test passed
  again. The Release installed application verified both updated URLs.
- Both platforms reran the standalone Debug capacity tests (16/16 each)
  and the Node VM checks (7/7 each). The VM suite simulates replies. Only
  the Windows Chrome tests above exercised a real browser in this stage.

Windows Debug 首輪失敗的安裝範例已改用新版 API，相關 7 項重跑通過。
WSL 首輪兩項失敗源自驗收副本，修正副本後重新驗收。保留首輪記錄，
不把不同輪次合併成一次全綠。

### Pending diagnostics / 尚未取得診斷

A Chrome fixture held the first diagnostic reply until the user selected a row.
The lightweight page had no collision sample. The old panel rendered `0` and
the new test failed. The panel now uses `—` and “Waiting for diagnostics” until
the sample arrives. It only reports removal after a missing diagnostic. On
release of the test gate, a measured zero must display as `0`. Type checking and
all **11/11** Chrome cases passed against the rebuilt Debug assets.

清單抵達時尚未量測的碰撞數以 `—` 顯示。點開該列不會誤報沒有發布者。
Chrome 測試先重現舊顯示，再驗證等待中及取得實際零值兩個狀態。

### Suite results / 測試範圍

| Environment | First full run | Recheck after the first failures |
| --- | --- | --- |
| Windows Debug | 184/185 | 7/7 affected tests including the failed case |
| Windows Release | 185/185 | Updated Tcl consumer included |
| WSL Debug | 195/197 | 197/197 full rerun with the complete source tree |
| WSL Release | 197/197 | Complete staging tree and updated Tcl consumer included |

The overall suites cover multi-App separation, installed Python, Recorder,
Publisher defaults, custom C++ consumers, SDK inventory and subsystem tests.
The final display-only pending state was added during those runs. The full
counts above precede that change. It does not change the protocol or native
code. Its rebuilt assets were checked separately below.

完整套件與最後的畫面修正分開記錄。安裝版測試使用的直接執行路徑及各次
結果可在本機 `build/{budget-win-debug,phase4-win-release}` 和 WSL
`/home/jay/vinc-p4-{debug,release}` 的 `p4-tests.log`、Debug `p4-recheck.log`
及 `p4-final-ui.log` 追溯。

On the final assets, Windows and WSL each passed 7/7 focused tests in **both**
Debug and Release (UI, system services and package inventory). Both platforms
installed the Release SDK to another fresh prefix, built a new consumer and
again passed the relocated 257-Topic verification. Windows Chrome passed all
11 tests against Release as well. The final VM checks passed 7/7 on both OSes.

### Release costs at 128 Topics / 相同負載的成本對照

Use `6382371` and the stage 4 build with separate fresh installed SDKs. Build
the same [TopicCost consumer](tests/capacity/README.md) for each SDK. Start
`costSource` once. Keep 128 Publishers, two 4096-byte slots each, one retained
184-byte serialized sample per Topic and no periodic publishing. No browser
or other suite was driven during these runs. The local HTTP client bypassed
proxies, used a new connection per request and verified the results.

- Run two passes per OS. Reverse old/new order on the second pass. Use a fresh
  App process for each version and pass. Measure the same six consecutive 8 s
  windows. Disable UI serving for the first window, enable and authenticate
  for the rest. Hidden means no HTTP requests. Warm up each query before timing.
- Send `costPublisher ping` through Shell at 10 Hz throughout each window.
  Pool both windows and report nearest-rank p95 from 160 round trips. This includes Shell
  and Module scheduling. It does not measure message publication latency.
- List, search and full Graph run once per second. Preview runs twice per
  second after warming the Reader. Each mode runs alone. Old list/search load
  the entire cached response and filter locally. New list reads 16 names then
  requests each diagnostic sequentially. Search matches only `cost/t99`.
  Graph reads all 3 Modules and 128 connections, including the Manager snapshot.
  The 1 Hz Graph probe models repeated manual refreshes. The panel does not poll.
- Each pair below is **old → new**. CPU is total user and kernel time relative
  to one logical core, summed over central, UI, Recorder and Publisher processes.
  RSS is the sum of their end-window resident sets in MiB, counting shared pages
  more than once. The external probe used local psutil. CPU and RSS are averages
  of two readings. Latencies pool both passes. The CPU clock is coarse on
  Windows. Short windows show cost trends and noise, not performance guarantees.

| OS | Work | CPU % | RSS MiB | JSON bytes/action | First list p50 ms | Complete p50 ms | Shell p95 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows | disabled | 0.78 → 1.37 | 46.90 → 47.27 | 0 → 0 | — | — | 35.20 → 34.83 |
| Windows | hidden | 3.42 → 0.98 | 48.53 → 48.34 | 0 → 0 | — | — | 36.08 → 35.12 |
| Windows | list | 5.08 → 0.39 | 48.52 → 48.34 | 57671 → 9554 | 2.24 → 26.54 | 2.29 → 527.87 | 35.14 → 35.08 |
| Windows | search | 5.18 → 0.29 | 48.56 → 48.21 | 57671 → 720 | 3.28 → 20.18 | 3.36 → 51.57 | 34.62 → 35.09 |
| Windows | graph | 4.49 → 0.78 | 48.47 → 48.33 | 13156 → 14179 | — | 24.72 → 156.92 | 35.64 → 35.10 |
| Windows | preview | 7.62 → 2.64 | 48.70 → 48.42 | 254 → 254 | — | 1.26 → 11.92 | 35.60 → 35.08 |
| WSL | disabled | 2.06 → 1.75 | 35.15 → 35.08 | 0 → 0 | — | — | 20.56 → 20.52 |
| WSL | hidden | 5.19 → 1.87 | 36.43 → 35.78 | 0 → 0 | — | — | 20.52 → 20.35 |
| WSL | list | 5.50 → 2.62 | 36.60 → 35.96 | 57671 → 9554 | 1.19 → 12.64 | 1.21 → 338.65 | 20.44 → 20.31 |
| WSL | search | 5.56 → 2.06 | 36.61 → 35.96 | 57671 → 720 | 1.17 → 9.72 | 1.20 → 30.06 | 20.47 → 20.41 |
| WSL | graph | 4.69 → 2.06 | 36.68 → 35.99 | 13156 → 14179 | — | 17.15 → 92.95 | 20.54 → 20.44 |
| WSL | preview | 4.75 → 1.81 | 36.91 → 36.20 | 254 → 254 | — | 0.64 → 11.01 | 20.42 → 20.36 |

With 128 stable Topics, response bodies for a visible page including diagnostics
shrank 83.4% and the single-hit search shrank 98.8%. Complete Graph responses
grew 7.8%. Request bytes, headers, browser rendering, high-rate traffic and
larger registries are outside this comparison. Old cached data could predate
the request. The timing measures client wait, not freshness. The UI-disabled
Windows CPU difference changed sign between passes. Avoid interpreting small
changes, particularly in that row. These process totals do not estimate OS
shared-memory capacity or prove absence of leaks.

名稱清單先回來，Windows／WSL 的中位數為 26.54／12.64 ms。補齊 16 筆診斷
則要 527.87／338.65 ms。每次循環處理查詢後，UI Module 會再睡 20 ms，
逐筆等待把多次循環成本加在一起。完整 Graph 查詢在此負載也需要分五次回覆。
Shell 控制往返 P95 在這兩輪變動不大。測的是穩定登記與保留資料，
不代表高頻收發下的延遲。後續[單頁批次診斷](#batch-ui)已完成接線，這組數字保留為改動前基線。

Local measurement files are under `build/` and excluded from version control.
`cost.py` used `--seconds 8` with `before` and `after`. The two local JSON samples
per version are in `p4-cost-{before,ready}` for Windows and copied from WSL
into `p4-linux-{before,ready}`. The [consumer and verification instructions](tests/capacity/README.md)
remain in the test tree.

### Platform boundary / 平台範圍

No native macOS result is claimed for this revision. Repeat the capacity,
budget rollback, paging, browser, complete suites, relocation and comparison
on the same revision. See [TODO](../../../TODO.md).

<a id="batch-ui"></a>

## Batched Topic panel / Topic 批次診斷第二階段（2026-12-14）

Ryzen 7 5700X3D, Ninja, Node 24.19.0. The regular suite used
`ctest -C <config> -R "^ui[.]" --output-on-failure` in each build.
See [capacity fixture instructions](tests/capacity/README.md) and
[Bus evidence](../message_bus/README.md#summary-validation).

| Environment | UI Debug | UI Release | Capacity Debug | Node boundary | vue-tsc |
| --- | --- | --- | --- | --- | --- |
| Windows x64 26300, MSVC 19.51.36257, CMake 4.3.2 | 5/5 | 5/5 | 16/16 | 8/8 | pass |
| WSL2 Ubuntu 24.04.5, GCC 13.3 / libstdc++, CMake 3.28.3 | 5/5 | 5/5 | 16/16 | 8/8 | pass |

The standalone Windows capacity target used the VS 18 2026 generator.
The controlled Context counted 251 batches for 4,001 single-Publisher Topics
and no exact reads during page generation. Separate checks exercised every
exact record, dense 32-Publisher rows, removal, history reset and shutdown.
The real Host test saw the same missed sample and blocked Writer in a page
and an exact query. The clock-controlled test checked that a second read
20 ms later updates health without adding an Hz sample.

Windows Chrome 158.0.8127.108, Playwright 1.64.0. First run 10/11.
The added assertion matched both the workspace and panel connection labels.
Scoping it to the Topic panel gave 11/11. The browser suite uses controlled
HTTP replies for malformed pages, 64-bit counters, selection, unavailable
states and recovery. The Node fixture also resolves cancelled A → B → A
responses out of order.

另以 Windows Release 的 Vinc 暫存副本與動態本機埠啟動 17 個
`messageBusExample` Publisher，逐一發布一筆。Chrome 連線至實際服務，
未選取時第一頁 16 列與下次刷新各只發出一次 `/api/topics`，第二次可見閒置
0 Hz。選取第 1 筆、切至第 2 頁、選取第 17 筆再搜尋第 10 筆，詳細與預覽只
查兩個曾選取的名稱。共收到 4 筆清單、4 筆詳細與 4 筆預覽成功回覆，未觀察到
頁面錯誤。Shell 正常退出，中央確認所有 Module 已退出且 Bus 清理完成。

實機次數為單次觀測，未計 session 與靜態檔請求。4,001 筆是受控登記，
並非 4,001 個實際程序。後續 SDK、搬移部署與延遲結果見[整合驗收](#batch-integration)。
Apple Silicon 後續在搬移後的 SDK App 完成原生驗收，見 [Mac 報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

<a id="batch-integration"></a>

## Batch integration / 整合與搬移驗收（2026-12-14）

Same host, compilers and generators as the [panel tests](#batch-ui).
Rebuilt each existing source tree. Installed each SDK under a new prefix
and built a new [TopicCost consumer](tests/capacity/README.md) with
`find_package(vinc CONFIG REQUIRED)`, its own CostSample schema and the
official UI. Installed the App separately and ran a temporary copy using
ephemeral Shell and UI ports. The SDK, consumer and moved App directories
were clean. The source builds were incremental.

For each source configuration, the focused run selected
`^(ui[.]|app[.]system_services|sdk[.]package_inventory$|message_bus[.](module|topic_queries|error_protocol)$)`.
The separate 16-test capacity suite uses the controlled Context for UI queries.
These are scoped results, not full-project CTest counts.

| Platform | Config | Focused CTest | Capacity | Installed and moved App |
| --- | --- | ---: | ---: | --- |
| Windows x64 | Debug | 10/10 | 16/16 | Pass |
| Windows x64 | Release | 10/10 | 16/16 | Pass |
| WSL2 Ubuntu 24.04 | Debug | 10/10 | 16/16 | Pass |
| WSL2 Ubuntu 24.04 | Release | 10/10 | 16/16 | Pass |

**HTTP** — 128 short, single-Publisher Topics needed eight pages. Lowering
the shared-byte budget to one byte rejected expansion and left all 128
summaries and the preview readable. Restoring zero allowed 257 Topics in
17 pages. Filtering for `cost/t99` took three requests, including two
empty pages with a continuation. The verifier checked every name, unique
Publisher identity, the custom type, cold or idle Hz, zero loss and collisions,
Graph connections, preview contents, a Shell command and clean shutdown.

**Bus** — the controlled UI counted one Context call and no exact lookups
while constructing each page (4,001 entries in 251 batches). Its separate
per-row detail checks are not page work. The Bus socket test supplied one
request/reply per page (17 pairs for 257 subscriber-only Topics). The timeout
case checked the actual operation code. This counts logical diagnostic requests
at the two boundaries independently, excluding heartbeat, registration and
transport fragmentation. No packet capture was used for the relocated App.

實際搬移版使用一個 Module 發布 257 個不同 Topic。4,001 筆案例使用測試替身。
每頁只發出一個批次查詢。選取後的完整資料與預覽有各自的請求，未納入清單計數。

### Browser observations / 瀏覽器驗收

The first local browser probe tried to copy the App before installation
finished and failed to start it. After installation the first traversal
passed, but a blanket assertion against any HTTP 429 rejected two responses
during rapid navigation. The follow-up traced cancellation, the exact retry
URL, status and panel text. It exposed an independent rendering error.

- Changing filters cleared the connection flag. The detail panel reported
  “Monitoring unavailable” while the new page was still loading, including
  when the server was healthy. A controlled Node check reproduced it (7/8).
  The panel now uses the failure flag. It shows “Waiting for diagnostics”
  until a reply arrives. Genuine page failures remain unavailable. No
  admission, retry, timeout or sampling policy changed.
- After rebuilding, Node passed 8/8 on both platforms. Windows type checking passed.
  The Windows Chrome workspace suite passed 11/11. Three additional Chrome
  runs used the real Windows Release App from a fresh SDK. Each traversed
  all 257 names in 17 requests before selection with no exact or preview
  calls. Selected details and the retained message survived a search with
  two empty pages. Each run saw one 429 after cancellation followed by a
  successful retry of the same URL. No visible failure or page error was
  observed. All three Apps shut down cleanly.

快速切頁仍可能收到 429。三次實測均在取消舊請求後重試一次成功，沒有再把載入中
顯示成故障。持續忙碌或不同客戶端互相競爭仍可能失敗，回覆不得偽裝成空頁。

### Release comparison / Release 成本對照

The reference is the two recorded “new” runs from the
[pre-batch measurement](#stage-4) on the same machine. Those runs already
used paged discovery followed by sequential detail requests. The old cached
API is not the reference. Recomputed the reference from the saved samples.
The baseline and this revision ran at different times.

For each OS, run the installed Release App in two fresh temporary copies,
one OS at a time with builds and browsers stopped. Use 128 stable Topics,
one Publisher and one retained 184-byte sample each. Run the same six 8-second
windows, warming each query first. Use a new authenticated localhost HTTP
connection for every GET. For list and search read only the returned page
and verify the summary fields. No row is selected. Search for `cost/t99`
in this 128-Topic registry. Graph and preview are separate probes.

Pool 16 list, 16 search, 16 full Graph and 32 preview actions per OS.
Shell p95 is nearest rank over 160 `costPublisher ping` calls per mode
at 10 Hz. HTTP times include JSON parsing and checks, excluding page rendering.
Bytes are mean response-body bytes per action. CPU and resident memory use
the [previous accounting](#stage-4), averaged across the two passes. The
external probe used psutil 7.2.2 on Windows and 5.9.8 on WSL.
The order here was Windows, WSL, WSL, Windows. Every run verified shutdown.

以下箭頭左側是前次已分頁、仍逐筆補診斷的實測基線，右側是本次整頁摘要。
使用同台電腦、同負載、不同時段的樣本。沒有選取 Topic，未計 session、
瀏覽器繪製或額外預覽。每個 HTTP 操作各自驗證回覆。

| OS | Mode | GETs/action | Bytes/action | Full p50 ms | Shell p95 ms | CPU % | RSS MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows | disabled | 0 | 0 | — | 34.83 → 34.95 | 1.37 → 0.29 | 47.27 → 47.59 |
| Windows | hidden | 0 | 0 | — | 35.12 → 34.95 | 0.98 → 0.29 | 48.34 → 48.50 |
| Windows | list | 17 → 1 | 9554 → 4410 | 527.87 → 26.14 | 35.08 → 34.61 | 0.39 → 1.56 | 48.34 → 48.72 |
| Windows | search | 2 → 1 | 720 → 399 | 51.57 → 27.61 | 35.09 → 35.16 | 0.29 → 1.27 | 48.21 → 48.57 |
| Windows | graph | 5 | 14179 | 156.92 → 152.47 | 35.10 → 34.71 | 0.78 → 1.27 | 48.33 → 48.62 |
| Windows | preview | 1 | 254 | 11.92 → 27.27 | 35.08 → 34.75 | 2.64 → 0.00 | 48.42 → 48.73 |
| WSL | disabled | 0 | 0 | — | 20.52 → 20.54 | 1.75 | 35.08 → 36.26 |
| WSL | hidden | 0 | 0 | — | 20.35 | 1.87 → 1.56 | 35.78 → 36.96 |
| WSL | list | 17 → 1 | 9554 → 4410 | 338.65 → 10.85 | 20.31 → 20.49 | 2.62 → 2.19 | 35.96 → 37.18 |
| WSL | search | 2 → 1 | 720 → 399 | 30.06 → 11.04 | 20.41 → 20.58 | 2.06 → 1.87 | 35.96 → 37.18 |
| WSL | graph | 5 | 14179 | 92.95 → 92.85 | 20.44 → 20.42 | 2.06 → 1.94 | 35.99 → 37.20 |
| WSL | preview | 1 | 254 | 11.01 → 10.59 | 20.36 → 20.62 | 1.81 → 2.06 | 36.20 → 37.34 |

The list met the full-page p50 goal of 50 ms on both platforms. Client
wait fell by 95.0% on Windows and 96.8% on WSL. Response bodies shrank
53.8%. List p95 changed from 555.08 to 51.83 ms on Windows and 345.66 to
20.13 ms on WSL. With only 16 observations, nearest-rank p95 here is the
maximum. The 50 ms goal applies only to the median.

The control p95 change during list reads was −0.47 ms on Windows and
+0.18 ms on WSL. End-window RSS increased by 0.38 and 1.22 MiB respectively.
WSL RSS was also higher before querying. The short Windows CPU windows show
coarse accounting, including no recorded tick in the preview runs.
A reported zero does not establish zero cost. Neither CPU savings nor
memory neutrality follows from fewer requests.

兩平台都達到完整頁面中位數低於 50 ms 的目標。Windows 最慢一筆仍為
51.83 ms，不能解讀成每次都在 50 ms 內。控制命令往返沒有觀察到同量級的
變化。短時間 CPU 與 RSS 取樣不足以斷言節省資源或判定洩漏。

### Windows preview recheck / Windows 預覽交錯重測

The original Windows preview median rose from 11.92 to 27.27 ms. To check
whether this tracked the build, reran the retained Release Apps in the order
reference, batch, batch, reference. Each fresh copy ran only the 8-second
list and preview windows with the same 128 Topics and 10 Hz Shell probe.
All four copies shut down cleanly.

| Request | Samples per build | Reference p50 ms | Batch p50 ms | Reference p95 ms | Batch p95 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| List | 16 | 520.58 | 30.08 | 546.27 | 58.12 |
| Preview | 32 | 29.36 | 28.91 | 53.68 | 52.41 |

The individual preview medians in run order were 29.39, 29.86, 26.20 and
29.36 ms. Each preview still used one GET with a 254-byte body. The earlier
difference did not reproduce. The cause of the low historical baseline
remains unknown.

交錯重測再次確認整頁查詢改善。獨立預覽的舊版與新版中位數接近，未重現
先前的差距，保留兩組觀測供後續對照。macOS 原生驗收見 [TODO](../../../TODO.md)。

<a id="visibility"></a>

## Topic visibility and Module Graph / 顯示模式與大圖（2026-12-30）

測試基準為 `ca43441`，對照本輪工作樹的 [Topic API 4、Graph API 6](README.md#paged-browsing)
與 Plugin entry 35。三組量測各自計時，不能將 Bus、模擬 HTTP 與完整 App 的耗時相加。
採用合成資料，沒有使用 MMDD 私有資料或遊戲。

### 測試範圍

同一台 Ryzen 7 5700X3D、32 GiB，Ninja Release，開啟 `BUILD_TESTING`、`VINC_INSTALL_SDK`。

| 環境 | 相關 CTest | 乾淨 SDK 搬移 | 獨立容量案例 | Node 邊界案例 |
| --- | ---: | ---: | ---: | ---: |
| Windows 11 26300 x64、MSVC 19.51.36257、MSVC STL 14.51、CMake 4.3.2、Ninja 1.13.2、Node 24.19 | 34/34 | 1/1 | 16/16 | 11/11 |
| WSL2 Ubuntu 24.04.5、GCC 13.3、libstdc++ 14.2、glibc 2.39、CMake 3.28.3、Ninja 1.11.1、Node 24.22 | 33/33 | 1/1 | 16/16 | 11/11 |

範圍含 Message Bus 登記、回滾與退出、專線、Lazy、Module 查詢與 Plugin、
UI、Network、Control API、SDK consumer 和清單。Windows 多跑 Winsock 生命週期。
另跑 `sdk.installed_application`，確認搬移 SDK、重新產生訊息、App 脫離原建置目錄、
自訂訊息預覽與 Graph。兩邊都直接核對 875 個 App 檔案。
重跑可用 [容量測試說明](tests/capacity/README.md) 和 [SDK 驗收](../sdk/README.md)。
未跑整份專案 CTest。另見 [macOS 同版覆驗](#visibility-macos)。

### 原生 Bus 成本

兩個同程序 Session 經 loopback TCP 連上實際 Bus，每次登記 4,365 個 Lazy Publisher，
只在字典序最後 14 個 Topic 訂閱，再退訂。每平台三對獨立程序，依序 AB、BA、AB。
A 完整讀取 All 再數符合條件的項目，B 在中央選 In Use。均驗證 0 → 14 → 0、
關閉與清空。下表為有訂閱時遍歷的中位數，包含 Session 往返，不含 HTTP。

| 工作 | 原版頁數 → 新版 | Windows ms | WSL ms |
| --- | ---: | ---: | ---: |
| Topic 摘要 | 273 → 1 | 57.068 → 0.203 | 60.105 → 0.239 |
| Graph 連線 | 137 → 1 | 28.835 → 0.194 | 29.448 → 0.241 |

每筆 Lazy 登記／關閉中位數在 Windows 為 153.4 → 162.3／174.2 → 167.9 µs，
在 WSL 為 205.6 → 208.2／226.6 → 237.9 µs。另用一個 Eager Publisher 反覆送出空 Frame，
每批 4,096 次，每平台每版共 96 批。無訂閱／有一個訂閱時每批平均每筆耗時的中位數，
Windows 為 1,985 → 1,946／2,020 → 2,098 ns，WSL 為 854 → 887／875 → 906 ns。
有訂閱的結果高約 3.5–3.8%，各有一對反向變化。接收端只在計時後讀末筆。
此量測尚不足以判定穩定回歸，亦無法推算 callback 延遲。兩份索引只在登記成員改變時更新。

### Chrome 畫面與受控回應

Windows Chrome 159.0.8154.113、Playwright 1.64、Vue Flow 1.48.2、1600 × 900。
相同測試資料，3 個 Module（含 1 個無連線）、14 個均勻分布的接收端，每頁 32 筆登記。
Playwright 供應各版 HTTP 回應，從開啟面板至顯示已完成後的下一個動畫影格。
原版各一次，新版取三輪暗色中位數。此組先量渲染與畫面外連線合併，之後另補驗
隱藏頁首次載入、詳情頁碼、取消交接與長名稱斷行。

| Topic 數與模式 | 原版 | 新版 | 新版 Graph 請求（含 Module 頁） |
| --- | ---: | ---: | ---: |
| 14 All | 659 ms | 429 ms | 2 |
| 512 All | 2,886 ms | 409 ms | 18 |
| 4,365 All | 110 秒仍未完成 | 678 ms | 138 |
| 4,365 In Use | 無此模式 | 531 ms | 2 |

原版首次大圖與編譯重疊而逾時。暫停編譯後重測仍逾時，110 秒只收到 87 個請求，
後續診斷取樣已有 30,286 個 DOM 元素。新版 All 完成後可搜尋 4,368 個節點，
初始 Graph 內 166 個 DOM 元素，Fit 後 50 個。畫布由 1036 × 380 增至 1336 × 705。
14 個 Topic 的首屏字級由縮放後約 6.44 px 增至 15 px。

13 輪新版測試均能從節點中鍵起拖，沒有移動該節點，也未記錄到拖曳期間 ≥50 ms 的長任務。
20 次連續平移輸入的總時間在 14 筆時由 163 → 240 ms，512 筆由 176 → 140 ms。
這包含自動化來回成本。新版 4,365 All 載入階段仍觀察到最長 96 ms 的任務。
Fit 僅供總覽，放大或搜尋後可查看文字。

### Windows 搬移 App 實測

以安裝後搬移的 Windows SDK 和 `tests/capacity/cost` 的隔離副本建立外部 App。
每輪搬移 App 後重新啟動，使用獨立 loopback 埠和全新 Chrome。
除了 UI 與 Recorder，再啟動發布、接收、無連線三個 Module。
發布端宣告 4,365 個 Lazy Topic，各兩格、每格 4,096 bytes，接收端只訂最後 14 個。
不送出資料，藉此驗證 In Use 不以 Hz 判斷。每次操作計至完成狀態後兩個動畫影格，
量測包含 Playwright 操作、本機 HTTP 和跨程序查詢，未包含啟動 App 或開啟工作區。

| 操作順序 | 三輪 ms | 中位數 ms | Graph 請求 | 節點／關係 |
| --- | --- | ---: | ---: | ---: |
| 初次開圖 In Use | 616.6、615.9、612.6 | 615.9 | 2 | 19／28 |
| 改選 Subscribed | 111.9、127.1、115.2 | 115.2 | 2 | 19／28 |
| 改選 All | 4386.4、4367.7、4396.8 | 4386.4 | 138 | 4370／4379 |
| 切回 In Use | 115.3、112.6、118.8 | 115.3 | 2 | 19／28 |

每輪都找到最後一筆 Topic，無連線 Module 仍在圖上，Topic Monitor 預設只列 14 筆。
無訂閱時完整巡覽後配置數為 0。有 14 個訂閱者時，查閱前後均為 14 個已配置、
4,351 個未配置。未開預覽。共三輪正常退出。All 模式在相同 App 單獨遍歷連線
HTTP 頁仍需約 4.3 秒。大圖的完整讀取時間仍受逐頁查詢影響。

Windows 另通過 TypeScript、Chrome 工作區 14/14 與 UI 原生 5/5 複測。
涵蓋深淺色、窄畫面、交接 429、隱藏時掛載、舊回應、跨頁縮減、刷新保留拖曳位置、
搜尋未渲染節點與失敗時保留部分圖。長路徑分行的最後調整只在 Windows 瀏覽器複驗。
兩平台均透過 TopicCost 驗證 128 → 預算拒絕 → 257、查詢、預覽及正常關閉。

### 首次失敗紀錄

- Windows 沙箱編譯探針曾中斷並出現 C1902，改用原生環境建置兩版。
  WSL 首次來源副本缺少相依庫的 Git 資訊，依鎖定提交重建後配置成功。
- Windows 擴大測試時漏建 `sdk_consumer_tests`，該案列 Not Run。補建後整組 34 項重跑通過。
- 新增的隱藏分頁測試首次漏掉樣式 URL 的內容雜湊目錄，未攔到 CSS。修正測試網址後重跑。
- 額外的外部 App 首次使用相對 SDK prefix 遭拒，改用絕對路徑。
  自訂測試 Module 又把 Shell 指令當成實例名而遭拒，等待 Ready 逾時。
  修正隔離副本的命名後重跑，框架的名稱檢查和期限未放寬。

<a id="visibility-macos"></a>

### macOS 同版覆驗（2026-12-30）

受測提交 `58b3aa77cc64a1613cd5de198eca75c47065e347`（#68）。Apple M1 Pro 8 核、
16 GiB、macOS 26.7.3 arm64、Apple Clang 21.0.0、libc++ 210106、SDK 26.5、
CMake 4.4.4、Ninja 1.13.2、CPython 3.12.16。使用[同一輪搬移 SDK](../sdk/DEPLOYMENT_VALIDATION.md#msvc-link-macos)。
兩組態從乾淨副本重建 Host、Plugin、Python 原生擴充和 UI，核對安裝標頭的 Plugin entry 35。

Debug／Release 各通過 95/95 項相關 CTest（`-j 1 --no-tests=error`），涵蓋 Message Bus 58
（含 `message_bus.topic_queries`、專線與 Lazy）、Module 13（含 Plugin 和 Python）、
UI 5、App 4、SDK 4、Network 7、Control API 4。另跑 SDK 報告列出的五項，未跑全專案 CTest。

每個組態在專用暫存目錄留下 4 個 `.sock.log` 路徑。將 CTest 登記的
`message_bus.app_restart_isolation` 和 `message_bus.coalescing_restart_isolation`
分別以全新 `TMPDIR` 重跑，4/4 通過，每次強制終止中央後各留下兩個路徑。
首輪和複測合計 16 個路徑，`lsof`、`netstat -an -f unix` 均查無占用程序或活動端點。
此現象與下列正常退出的搬移 App 分開記錄。

Node 24.22.0、Vue 3.5.44、Vue Flow 1.48.2、Playwright 1.64.0。TypeScript 檢查通過，
Node 邊界案例 11/11。兩組態各通過[獨立容量測試](tests/capacity/README.md) 16/16、
Chrome 工作區 14/14，含深淺色、窄畫面、跨頁、429 交接、局部失敗、拖曳及刷新。
各用搬移 SDK 跑原版 TopicCost，128 筆用 8 頁，預算拒絕後重試至 257 筆用 17 頁，
篩選掃描 3 頁，預覽與正常退出通過。以下大圖另外量測，刻意不開預覽。

#### 搬移 App 與實際 HTTP

以 `tests/capacity/cost` 訊息建立隔離的外部 App，啟動 UI、Recorder、發布、接收及無連線
五個 Module。SDK、來源及建置目錄移開後，在不同工作目錄啟動搬移的 App。每輪獨立連接埠，
無訂閱和有訂閱各用全新 Chrome 159.0.8154.113，headless 暗色 1600 × 900。
一次 Debug 原生預跑後，Debug 1 輪、Release 3 輪，共 8 個瀏覽器工作階段。
5 次 App 均正常退出，逐一複核 871 個受管檔案未變，暫存目錄無遺留 Socket。

發布端登記 4,365 個 Lazy Topic，兩槽、每槽 4,096 bytes，全程未發布。
App 內的登記總時間為 Debug 820.9 ms、Release 三輪中位 259.6 ms。
無訂閱時 In Use 和 Subscribed 都保留 5 個 Module、0 條關係，All 有 4,365 條關係。
接收端訂閱字典序末 14 筆後，Topic Monitor 預設顯示這 14 筆。逐頁讀完 Topic API 4
的 All 共 273 頁，另核對 Graph API 6 每條登記。用原生 Context 逐筆比對查閱前後的
Publisher ID、訂閱數和配置。配置依序為 0 → 14（232,960 bytes）→ 退訂後 0。
查閱期間其餘 4,351 筆維持未配置。

有訂閱時，從操作至 Complete 後兩個動畫影格，含 Playwright、本機 HTTP 和跨程序查詢，
不含 App 與工作區啟動。Graph 請求含 Module 頁。當時另有回歸測試執行，耗時只作本機觀察。

| 操作 | Debug ms | Release 三次 ms | Release 中位 ms | 請求 | 節點／關係 | Graph 內 DOM |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| 首開 In Use | 250.8 | 242.7、253.1、268.4 | 253.1 | 2 | 19／28 | 241 |
| Subscribed | 99.0 | 112.2、96.2、114.6 | 112.2 | 2 | 19／28 | 241 |
| All | 3,804.0 | 3,320.6、3,304.9、3,805.8 | 3,320.6 | 138 | 4,370／4,379 | 172 |
| 搜尋與移動後刷新 All | 3,830.5 | 3,830.6、3,847.9、3,829.8 | 3,830.6 | 138 | 4,370／4,379 | 75 |
| 回 In Use | 96.9 | 95.0、81.1、97.5 | 95.0 | 2 | 19／28 | 242 |

畫布 1336 × 707。100% 時標籤為 15 px，首屏可辨識 Module 和 Topic。All 首屏只渲染
14 個節點，能搜尋孤立 Module 和尚未渲染的 `visibility/t4364`。從尾筆卡片中鍵平移
20 步，含按下、放開和兩個動畫影格，Debug 348.9 ms，Release 中位 346.4 ms。
卡片在圖內未移位，未見拖曳長任務（≥50 ms）。滾輪和 Ctrl+滾輪可縮放，刷新前後
視角一致。Fit 後 48 個 DOM，縮放約 3%，只適合總覽。

#### Chrome 受控 HTTP 回應

另用實際 UI 測試伺服器，只攔截 Graph 請求，由 Playwright 供應 API 6 分頁。
三個 Module 含一個孤立節點，14 個接收端均勻分布。每案獨立啟動 Chrome，
Debug 一輪、Release 三輪，16/16 通過。載入時間從開啟面板計至 Complete 後兩個動畫影格。
下表 DOM 是初次完成時 `.graph-panel` 的後代元素數量，時間單位為 ms。

| 畫面 | Debug 載入 | Release 載入中位 | 請求 | DOM | Release 中鍵 20 步中位 | 單步 p50／p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 14 All | 203.8 | 176.7 | 2 | 259 | 330.9 | 4.1／4.8 |
| 512 All | 193.6 | 197.5 | 18 | 157 | 330.5 | 2.4／2.8 |
| 4,365 All | 345.5 | 400.5 | 138 | 157 | 330.9 | 2.7／3.0 |
| 4,365 In Use | 149.2 | 164.9 | 2 | 259 | 331.7 | 4.0／5.0 |

中鍵從節點起拖，共平移 80 × 40 px。20 步含自動化往返，單步從 `mousemove`
至下一個已改變視角的動畫影格回呼，各列取 Release 60 筆，未測顯示器輸出延遲。
首輪預跑從 document 未收齊事件，改在 window 捕捉，確認每步都更新視角才納入統計。
載入與拖曳期間未記錄 ≥50 ms 長任務。

每輪由 100% 經滾輪放大到約 115%，8 次 4.5 px 細捲動回到約 109%，
Chrome 合成捏合後約 137%。搜尋、刷新保留視角及 Fit 後再次定位都通過。
這些結果涵蓋瀏覽器收到的手勢事件。Mac 實體觸控板仍[待驗](../../../TODO.md#message-bus-測試)。

#### 原生 Bus 成本對照

Release、FD 軟上限 32,768。停止其餘建置與測試後，以 `ca43441` 為 A、`58b3aa7` 為 B，
各一次先導不計，六個獨立程序依 AB、BA、AB 排序。兩個同程序 Session 經 loopback TCP
使用實際 Bus。與上方 App 同樣登記 4,365 筆、訂閱末 14 筆再退訂。A 全取後計數，
B 向中央要求 In Use。各階段計時後另查 All，逐筆核對身分、連線與配置，關閉後確認清空。
下表為中位數，摘要與連線含 Session 往返和逐列核對，未含 HTTP。

| 工作 | 每版樣本 | A | B |
| --- | ---: | ---: | ---: |
| 有訂閱時讀取摘要 | 3 輪 | 273 頁，15.731 ms | 1 頁，0.076 ms |
| 有訂閱時讀取連線 | 3 輪 | 137 頁，10.711 ms | 1 頁，0.059 ms |
| Lazy 登記／關閉 | 各 13,095 筆 | 58.667／58.500 µs | 52.750／53.750 µs |
| Eager 發布，無訂閱 | 96 批 | 677.6 ns | 661.1 ns |
| Eager 發布，一個訂閱 | 96 批 | 667.9 ns | 653.8 ns |

Eager 另送空 Frame，每批 4,096 筆，取各批平均每筆耗時的中位數。未設定 OS 通知目的地，
有訂閱時只在計時後讀末筆。六輪均無碰撞或讀取逾時。只有三對程序，結果不足以推論
穩定的效能差異、callback 延遲或跨 Host 成本。首輪外部量測程式缺 `<exception>`，
補齊該隔離程式後重建兩版，未修改受測程式或既有測試。
