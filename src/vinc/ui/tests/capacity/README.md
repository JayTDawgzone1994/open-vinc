# Capacity regressions / 容量回歸

Regression suite created in stage 1 for [Topic capacity](../../TOPIC_CAPACITY.md). The approved new
contract originally failed on baseline `6382371`; do not use `WILL_FAIL`, accept
arbitrary failures, or confuse this with a passing product acceptance suite.
This standalone target uses a test Context facade and is built separately; native Host tests remain in the normal suite.

第一階段先用新契約斷言舊程式，故有預期紅燈；每項仍真正回傳非零。
後續修復須讓相同情境通過，不以刪除案例／放寬斷言取代修正。
介面改為分頁後可更新呼叫接線，但必須保留全部 workload、完成性及錯誤語意斷言。

## What executes / 實際執行範圍

- UI: production `topic_monitor.cpp` and `graph.cpp`, with a test-only
  Context facade supplying bounded pages through production Bus codecs. No real
  Module runtime is linked; never mix this facade with the production Context.
- Unknown-schema preview uses an empty generated catalog. It verifies lookup and
  error semantics, not typed message deserialization or Reader correctness.
- Bus: real BusManager validation and OSAL-backed RingBuffer allocation/cleanup.
  The fixture fails a reservation and separately collides a payload name; it
  does not exhaust host RAM or model every allocation/mapping failure.
- Browser: executes the real Topic panel and TypeScript Graph validator in Node
  VM, with a minimal DOM and deferred HTTP replies. It is not visual/browser,
  network, authentication or Host/central integration acceptance.

## Run / 執行

Initialize the existing JSON submodule, or point to its existing include directory.
No downloads or global tool installation are performed by this fixture.

```powershell
cmake -S src/vinc/ui/tests/capacity -B build/capacity -G "Visual Studio 18 2026" -A x64
cmake --build build/capacity --config Debug --parallel 6
ctest --test-dir build/capacity -C Debug -V --output-junit results.xml
```

```sh
cmake -S src/vinc/ui/tests/capacity -B build/capacity -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/capacity -j 6
ctest --test-dir build/capacity -V --output-junit results.xml
```

`-DVINC_CAPACITY_JSON_INCLUDE=/existing/json/include` selects an existing copy.
Use the configured VS generator installed locally; this example is the tested one.
Frontend checks use the UI's existing TypeScript installation:

```sh
node --experimental-vm-modules src/vinc/ui/tests/capacity/browser.mjs src/vinc/ui/web/node_modules/typescript
```

The browser script prints each failure and exits 1 if any contract fails. Node's
experimental VM warning concerns this test harness, not shipped UI code.

## Related coverage / 相關驗證

Stage 2 completed the six Bus cases in this suite on Windows and WSL. Live budget
changes, rollback, fault injection, Param persistence and existing-traffic checks
also run in the normal Bus/Module tests; see the [report](../../TOPIC_CAPACITY_VALIDATION.md#stage-2).
Stage 3 uses the new paging APIs while retaining the original workloads and assertions.
It also checks new Publisher/schema baselines, removal, stop and stale Graph cursors.
Native query/cursor and real Host/browser evidence are separate in the report.
The [integration report](../../TOPIC_CAPACITY_VALIDATION.md#stage-4) separates
real processes, browser tests and costs. The browser harness also verifies that
list, diagnostics and preview share the same query slot, superseded work is
skipped and only cancellation handoff can retry a busy response once.

## Relocated App / 搬移版實測

Run from the repository root with an installed Release SDK, matching compiler,
Ninja, CMake and Python 3.11+. Use a fresh build and package directory.
On Windows run in the developer shell and append `.exe` to the executable below.

```sh
cmake -S src/vinc/ui/tests/capacity/cost -B build/cost -G Ninja -DCMAKE_BUILD_TYPE=Release -Dvinc_DIR=/path/to/sdk/lib/cmake/vinc
cmake --build build/cost --target TopicCost
cmake --install build/cost --prefix build/cost-package --component VincApp_TopicCost
python3 -B src/vinc/ui/tests/capacity/cost/verify.py build/cost-package/TopicCost/TopicCost
```

For Debug, use a matching Debug SDK, separate directories and
`-DCMAKE_BUILD_TYPE=Debug`. The verifier runs a temporary copy on ephemeral
HTTP and Shell ports. Run one
instance at a time. It uses the existing SDK test driver and Python standard
library. No performance threshold is part of this correctness check.

The initial 128 short, single-Publisher Topics fit 8 pages. After the budget
rejection and retry, 257 fit 17. Check each summary without any detail reads,
including identity, live counts, loss, collisions and the cold/idle Hz distinction.
Only this fixture assumes 16 rows fit. Larger records can shorten pages.

測試會把完整 App 再複製到暫存目錄，啟動 128 個 Publisher，縮減額度並確認
擴充被拒後仍能預覽。恢復預算後擴至 257 個 Topic，核對每頁摘要、Publisher
身分、Graph、搜尋、控制指令和正常退出。這組短名稱、單一來源資料才預期每頁
裝得下 16 筆。只改暫存副本的參數檔，不動使用者的 App。
