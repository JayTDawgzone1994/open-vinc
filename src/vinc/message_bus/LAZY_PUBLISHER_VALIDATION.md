# Lazy Publisher validation / 按需配置驗收紀錄

2026-12-16 的 Apple Silicon 實測、工具鏈與仍待驗證的規模見 [macOS entry 30 驗收報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

## Stage 1 — Eager registration and storage, 2026-12-14

**Scope.** The Bus still creates the ring at registration. This stage isolates
ownership and checks the existing Eager path. The [Lazy API](LAZY_PUBLISHER.md)
and remaining stages were pending at this baseline. See [final measurements](#stage-6).

| Owner | Responsibility / 責任 |
| --- | --- |
| BusManager | Publisher ID、擁有者、名稱與解析後容量留在登記。關閉時先保留拓樸快照、退役 RingBuffer、結算讀者統計與預算，再移除登記。送出 Detach 變更期間仍持有中央映射。 |
| Host / Loan | Host 保存端點 ID 供回收。借用固定原 RingBuffer，提交時核對身分，回滾使用原映射。 |
| Topic | 同 Topic 共用計數。只剩 Subscriber 時仍保留計數器，最後端點離開才釋放。 |

`TopicCounter::release_after_quiescence()` requires all writers to be quiescent.
Only the isolated test invokes it. Eager does not infer quiescence from subscriber
count or heartbeat. This stage does not change the public SDK, wire protocol or
shared memory layout.

### Checks / 驗證

- `message_bus.counter_registration` 先訂閱，接收第一個 Publisher 的序號 1，
  關閉後確認預留只剩原計數器，再次發布得到 2。最後退訂後預留歸零。
  另在兩個寫入映射都已釋放後，保存計數、釋放舊名稱，注入一次重新映射失敗，
  成功重試後以新名稱接續到 3。
- `message_bus.budget_mapping_failure` 逐一對 counter、control、payload
  製造建立衝突及映射失敗。核對 Bus 操作、OSAL 原因、外部物件仍可用、
  自有名稱與預留回到原狀。在剛好能容納兩個 Topic 的預算下，原 Topic
  的歷史及 Loan 發布正常，第二個 Topic 可重試並回收。
- `message_bus.module` and the other selected tests cover multi-Publisher history,
  outstanding loans, defaults, budget changes, release acknowledgements, process
  exit and re-registration. This is a focused regression run.

| CTest selection | Debug | Release |
| --- | ---: | ---: |
| Windows x64 | 40/40 | 40/40 |
| WSL2 Ubuntu 24.04 | 43/43 | 43/43 |

Linux includes three additional descriptor exhaustion cases for Topic, control
and payload registration. The focused runs cover all `message_bus.*` tests
plus the Module, UI, Bag and App cases listed below.

**Environment.** Same Ryzen 7 5700X3D host, Windows x64 build 26300 with
MSVC 19.51.36257 and its STL, CMake 4.3.2. WSL2 Ubuntu 24.04.5, kernel
6.18.58.1, GCC 13.3.0 and libstdc++, CMake 3.28.3. Ninja, existing test builds.
WSL ran as root. Native macOS was exercised later on [entry 30](../sdk/MACOS_ENTRY30_VALIDATION.md).
The baseline includes the preceding Topic capacity changes on the working branch,
not an unmodified release tag.

### Reproduce / 重跑

Use a test-enabled build directory per configuration. Substitute its path and
configuration below. Run the cost command from the build tree (append `.exe`
on Windows).

```sh
cmake --build <build> --config <config> --parallel 4
ctest --test-dir <build> -C <config> --no-tests=error --timeout 200 --output-on-failure -R '^(message_bus[.]|module[.](context|publisher_defaults|parallel_stop|parallel_image_stop)$|ui[.](topics|module)$|bag[.](module|loop)$|app[.]message_bus$)'
<release-build>/framework/message_bus/tests/message_bus_cleanup_tests eager-cost
```

### Release cost / 成本對照

One local Manager and client over the fixture's loopback socket. Register and
confirmed close include async dispatch and control round trips. Each round reuses
one default `Frame` for 4,096 copied pushes with no subscribers, two slots,
1,024 bytes per slot and a 128-reader limit. Check the published count every
round. Exclude four warm-up rounds per invocation. Push cost is batch duration
divided by 4,096, not individual message latency or end-to-end delivery time.

The first baseline ran before production edits. For the paired comparison,
rerun the saved pre-change binary (A) and rebuilt binary (B) in ABBA order
twice per platform, with no concurrent build or CTest job. Each binary yields
128 measured rounds per platform. Values are median / nearest-rank p95.
The initial 32 rounds are shown separately and excluded from paired statistics.

| Release | 登記 µs | 平均每次 push ns | 確認關閉 µs |
| --- | ---: | ---: | ---: |
| Windows 初次基線 | 351.80 / 421.60 | 1591.35 / 2770.90 | 272.20 / 348.60 |
| Windows A | 350.80 / 407.40 | 1590.17 / 1691.31 | 273.00 / 316.50 |
| Windows B | 348.60 / 408.20 | 1598.51 / 1703.10 | 268.95 / 325.60 |
| WSL 初次基線 | 399.40 / 503.74 | 782.57 / 810.26 | 363.99 / 426.37 |
| WSL A | 395.09 / 451.63 | 780.40 / 824.01 | 374.85 / 425.94 |
| WSL B | 398.80 / 443.05 | 753.07 / 794.14 | 371.96 / 421.78 |

每輪 RingBuffer 均為 10,496 bytes，另計 Topic 共用的 8 bytes。這是邏輯配置量，
沒有量測程序 RSS。交替對照的每筆發布成本中位數在 Windows 約增加 0.5%，
WSL 約減少 3.5%。兩平台沒有一致的退化趨勢。單機短測不能推論高扇出、
跨程序延遲或數千個 Lazy Publisher 的實際節省量。

<a id="stage-2"></a>

## Stage 2 — C++ subscriber demand, 2026-12-14

The [C++ queries](README.md#subscriber-demand) are available with Bus v7 and
Plugin entry 24. The Host and Plugin share the client state. Rebuild them and
the Python extension together. Python query bindings, Lazy allocation and
For the later Recorder checks, see [stage 4](#stage-4).

### Evidence / 驗收

- **本地查詢**。`message_bus.subscriber_demand` 暫停 Host 收件，累積 66 個
  純讀取端點。先套用第一筆，再透過完整快照補齊。重送舊頁後仍為 66。
  兩個本地查詢的 send 計數增量為零。確認讀者退出後歸零。
  這條路徑只推進控制收件與 ACK，沒有呼叫使用者 pump。
- **指定 Topic**。同一 MID 在目標和相近名稱的另一個 Topic 各訂閱 65 次。
  目標查詢共三頁，每頁只走 `ListSubscribers`。第一頁之後的新登記不加入本輪。
  核對端點 ID、名稱和 MID。第二頁逾時後不交付第一頁的資料，舊回覆不影響新查詢。
  程式檢查確認中央以 `topics.find`、`subscribers.upper_bound` 定位，
  查詢不觸發全域空 Topic 清理。
- **程序**。`message_bus.module` 用真實 Host 驗證先訂閱再發布、同一 MID 同時持有
  callback 與純讀取端點、退訂、確認讀者異常退出，以及替代程序以新 MID 登記。
  `message_bus.images` 涵蓋框架映像訂閱。啟用通知不重複計數。
- **協定**。`message_bus.error_protocol` 拒絕 v6、非法 MID、重複或越界的 ID、
  被修改的分頁上界、截斷和多餘資料。兩份控制面成本分析器也以合成 v7 trace
  核對操作碼，未因此重做效能基準。

| Focused CTest | Debug | Release |
| --- | ---: | ---: |
| Windows x64 | 46/46 (169.21 s) | 46/46 (117.12 s) |
| WSL2 Ubuntu 24.04 | 49/49 (123.31 s) | 49/49 (92.48 s) |

The same environments as Stage 1 were used. The 15 changed implementation,
test, build and analysis files matched byte for byte in the WSL source copy.
These are focused regressions. Later native macOS results are recorded for [entry 30](../sdk/MACOS_ENTRY30_VALIDATION.md).
Run the following selection against each test-enabled Debug and Release build.

```sh
cmake --build <build> --config <config> --parallel 5
ctest --test-dir <build> -C <config> --no-tests=error --timeout 200 --output-on-failure -R '^(message_bus[.]|module[.](context|publisher_defaults|parallel|parallel_images|parallel_stop|parallel_image_stop|plugin)$|ui[.](topics|module|graph)$|bag[.](module|loop)$|app[.](message_bus|plugin)$)'
```

### Initial failures / 初次失敗

- MSVC 報 C2137，因編輯工具在 Topic 驗證的字元常數中寫入實際 NUL。修正為
  C++ 的 `'\0'` 並重建。
- 第一輪 WSL 的 cleanup、budget_mapping_failure、topic_queries 失敗。
  測試製造的 Advertise 回覆缺少新欄位，且部分測試在等待回覆時沒有處理先到的
  訂閱數頁面。補上欄位並透過真實 dispatcher 處理與確認頁面。
- 第二輪兩平台均有 12/13 通過。cleanup 原本假定一頁只有一筆變更。
  最後一個 callback 離開時，同頁含計數與通知路由。改為逐筆核對順序和內容，
  再跑 cleanup 與 subscriber_demand，兩平台均 2/2 通過。

<a id="stage-3"></a>

## Stage 3 — C++ Lazy Publisher, 2026-12-14

Bus v8, RingBuffer v4 and Plugin entry 25 must be rebuilt together. The C++
[handoff contract](LAZY_PUBLISHER.md) is now exercised both at controlled
boundaries and through independent Module processes. Eager remains the default.
The Stage 1 and 2 tables describe their original revisions.

### 行為驗收

- `message_bus.lazy` 使用真實控制 Session、中央 worker 與共享映射。以手動交付
  控制頁面及僅限測試的同步點控制先後順序。Idle 未建立共享名稱，略過時沒有
  新計數和通知，空 Loan 不占名額。非法解參考在隔離子程序驗證。
- 兩個訂閱請求同時在途時只建立一組 control、payload、counter。多來源額度差
  1 byte 時在取得名稱前整批拒絕。第二個 payload 預留故障時撤回整批，重試復原。
  另驗先訂閱再發布、混合 Eager／Lazy、降額後增加讀者與確認程序退出。
- 暫停在讀者保護區內，核對最後退訂等複製結束才回收。另暫停在舊世代計數
  CAS 前，讓中央封存、退役及重新啟用。舊提交回 `InvalidLoan`，不占用新世代名額。
  驗證移動、空 Loan、丟棄真正借用、持有中關閉、舊映射仍可安全編輯及新樣本的
  Publisher ID 與 Topic 計數。強制快照補查後能寫入。
- 首次映射故障可重試，不用重新登記。另跑八輪首次映射前就退訂，確認延後
  `CheckSource` 不會復活舊世代。兩平台 Release 各另跑 `message_bus.lazy` 15 次。
- `message_bus.module` 的真實 Lazy 案例先驗證無人時的兩種略過結果。
  讀者收到第一筆後，發布者借用下一筆，此時讀者異常退出。替代讀者加入後，
  原發布者提交舊借用被拒，新讀者看不到舊資料。原發布者再次借用並提交，
  新讀者收到 Topic 計數 2。
- `message_bus.error_protocol` 拒絕舊操作碼。兩份控制成本分析器以合成 Bus v8
  事件核對筆數。選配 benchmark 的 Module 經 Ribosome 生成訊息及 MSVC
  `/Zs` 語法檢查，未執行效能測量。

### Reproduction and coverage

Same environments and focused build/CTest commands as [Stage 2](#stage-2).
The 24 source, header, test, build and analysis files selected for comparison
matched byte for byte in the WSL copy. Later native macOS results are recorded for [entry 30](../sdk/MACOS_ENTRY30_VALIDATION.md).
No claim of a full project, deployment, Python Lazy API or cost run.

| Focused CTest | Debug | Release |
| --- | ---: | ---: |
| Windows x64 | 47/47 (143.06 s) | 47/47 (122.79 s, rerun) |
| WSL2 Ubuntu 24.04 | 50/50 (100.20 s, rerun) | 50/50 (95.39 s) |

The Release selections preceded the final addition to the process fixture.
After rebuilding that fixture, both Release trees passed the five checks below
and `message_bus.release_routes`. WSL also repeated the three FD exhaustion cases.
These are overlapping checks, not extra unique tests.

```sh
cmake --build <build> --config <config> --target message_bus_module_tests
ctest --test-dir <build> -C <config> --output-on-failure -R '^message_bus[.](module|app_restart_isolation|topic_limit_param|defaults_process|lazy)$'
ctest --test-dir <build> -C Release --output-on-failure --repeat until-fail:15 -R '^message_bus[.]lazy$'
```

### Initial failures and limits / 初次失敗與限制

- 新的 `push()` 回傳型別使時間戳測試及 C++ 範例無法編譯。修正原先依賴
  `Result<void>` 的呼叫端。早期 Windows Debug 45/46、WSL Debug 7/8，
  `message_bus.cleanup` 的非法尺寸回覆已在 dispatcher 遭拒。測試改為明確
  驗證接收端的 `Protocol` 錯誤，保留呼叫端及清理斷言。
- Windows Release 首輪 46/47。`module.parallel_images` 回報
  `ModuleSystem / NotRunning / Command`，同次有 Log shutdown native 10054。
  該測試使用 Eager。原版單獨重跑 30/30，整組重跑通過。沒有首個故障證據，
  [後續診斷](../module_system/README.md)仍待追查，未修改該測試、期限或 Runtime。
- 新增跨程序案例期間，Windows Release 一次連結 helper 遇到 LNK1104，
  其後舊產物的結果不採計。重新連結 DLL 與測試執行檔後再驗。
  WSL Debug 首輪 49/50，`idle publication` 失敗。建置期間同步測試原始碼，
  造成 driver 已含 `lazy-pub`，舊 helper 尚無此字串。比對產物與原始碼時間、
  確認重建後兩側皆有該模式，再跑同一選集。

<a id="stage-4"></a>

## Stage 4 — Recorder, 2026-12-14

[Recording contract / 錄製契約](../bag/README.md#lazy-recording) ·
[macOS follow-up / 原生補驗](../sdk/MACOS_ENTRY30_VALIDATION.md)

Same Ryzen 7 5700X3D and Ninja environments as above. Windows x64 build 26300,
MSVC 19.51.36257 with MSVC STL and CMake 4.3.2. WSL2 Ubuntu 24.04.5,
GCC 13.3 with libstdc++ and CMake 3.28.3. The WSL copy matched SHA-256 for
the ten Recorder implementation, build and test files checked and `config.hpp`.
For the large run and subsequent CTest, only the WSL test shell set
`ulimit -Sn 32768`. This is test headroom, not an App requirement.

| Focused CTest | Debug | Release | Separate 1,025-Topic run |
| --- | ---: | ---: | --- |
| Windows | 14/14 (56.51 s) | 14/14 (59.74 s) | Both passed |
| WSL2 | 14/14 (44.15 s) | 14/14 (45.62 s) | Both passed |

The four additional `bag.loop` reruns after adding nested error classification
checks all passed. An allocation I/O error during Subscribe allows a later retry.
Request I/O, protocol faults and unrelated native errors do not qualify.

### Results / 實測

- `bag.catalog` 使用真正的 Manager、Host、Lazy Publisher Plugin、Recorder 與 SQLite。
  一般 CTest 用 65 個不同名稱跨越多頁，另以 1,025 個名稱測試原本的登記門檻。
  兩種規模都由一個發布 Module 建立，不代表同時執行上千個程序。
- 四次大規模測試均得到 `catalog=1025 selected=2 all=1027 gaps=1 recovered=1 lost=6`。
  指定錄製只啟用兩個來源。全錄時另一個 Module 先占住 `catalog/0` 的唯一訂閱名額，
  其餘 1,024 筆先寫入。狀態列出缺口名稱與原因，釋放後自動補訂，累計缺口仍為 1，
  未涵蓋數回到 0。接著新增一個 Topic，撤下後同名重新登記。停止後核對無訂閱需求、
  完成旗標、1,026 個 Topic、1,027 個來源與 1,027 筆正文，逐筆解碼驗證，
  並從重啟的 Recorder 執行 `info`。這次全錄三類遺失均為 0。
- `lost=6` 是另外一份受控覆寫測試。測試 Plugin 在首筆訊息已複製、Reader 保護解除後
  暫停 callback，讓兩格 RingBuffer 再收到八筆。確認 Bus 覆寫六筆及對應警告。
  此暫停點不編入正式 Plugin。`bag.loop` 使用指定時間檢查警告限頻、增量與最後補報。
- `bag.storage` 暫停寫入，塞滿 4,096 筆待寫 metadata，確認新項目被拒、
  已登記 Topic 仍可送入資料，排空後再登記成功。讀回 4,098 個名稱與兩筆正文，
  `queue_dropped=0`。另以 SQLite 測試資料建立 65,537 組來源，核對每批至多 128 行
  及彙整筆數。這只驗證讀回，不代表同時建立這麼多個 Publisher。
- 既有案例包含訊息佇列容量與 DropNewest、過大訊息、交易回滾、資料庫容量、
  寫入故障與下一次錄製。以上是功能測試，沒有測量持續高頻全錄的最大吞吐量。

### Reproduce / 重跑

Build the test-enabled source tree with the same Host and Plugins. Use
`ctest --test-dir <build> -C <config> --output-on-failure --no-tests=error -R`
with the following selection.

```text
^(bag[.].*|app[.]system_services|module[.](context_turnover|parallel_images|parallel_image_stop)|message_bus[.](lazy|images|cleanup|shared_budget|subscriber_demand))$
```

For the separate scale run, take the command from
`ctest --test-dir <build> -C <config> -N -V -R "^bag[.]catalog$"`.
Keep the three resolved Plugin paths, change the final count from 65 to 1025
and run with a 180-second timeout. Record available descriptors and the actual
count if the host cannot reach this scale. This is a focused source validation.
UI, Python, installed SDK and deployment coverage belong to the following stages.

<a id="stage-5"></a>

## Stage 5 — UI, Python and installed SDK, 2026-12-14

**Windows／WSL Release。** 瀏覽清單、診斷與 Graph 不會啟用 Lazy。預覽使用一般訂閱，
停止要求預覽後沿用 5 秒閒置回收。重新啟用時不能跨世代計算 Hz。
C++ 與 Python 預設仍為 Eager。macOS 原生和大規模回歸見 [TODO](../../../TODO.md)
與[第六階段](#stage-6)。

Same Ryzen 7 5700X3D, OS, C++ toolchains and Ninja as stage 4. CPython
3.13.12 on Windows and 3.12.3 on WSL Ubuntu 24.04, Node 24.19.0.
SHA-256 matched across the two source trees for all 27 implementation,
fixture and example files checked. Rebuild Host, Plugins, Python extension
and SDK consumers together for Plugin entry 27 and query version 2.
The Bus envelope remains v8. Stored message images are unchanged.

| Release check | Windows | WSL |
| --- | --- | --- |
| Bus, Context, Plugin and UI | 14/14 (75.36 s) | 14/14 (58.26 s) |
| Python Host, services and parallel pump | 3/3 (35.23 s) | 3/3 (15.19 s) |
| TypeScript and browser boundary tests | pass, 8/8 | pass, 8/8 |
| C++ and Python example App | 1/1 (20.15 s) | 1/1 (6.07 s) |
| Installed consumer | 1/1 (61.25 s, retry) | 1/1 (24.85 s) |
| Installed Publisher defaults | 1/1 (127.47 s) | 1/1 (73.97 s) |
| Installed Python (solo retry) | 1/1 (647.59 s) | 1/1 (578.85 s) |
| Chrome workspace | 11/11 | not run |

### Evidence and limitations / 證據與限制

- The first native runs failed `ui.module` on both platforms (13/14).
  Eager descriptors use zero internally. Interpreting that value as idle
  hid live traffic. The central diagnostic now reports a stable nonzero
  epoch for an active Eager ring and the current generation for Lazy.
  The final runs above include this fix.
- The real UI fixture checked registered idle sources without Readers,
  preview activation, decoded data and return to idle with the same
  Publisher ID. Page changes and cancellation discard obsolete replies.
  Cancellation does not promise immediate removal of a shared preview.
  History tests cover generation changes even when counts increase.
- Python service tests checked a skipped push and unavailable loan,
  rejected invalid access, released an expired owner loan and invalidated
  its views, then reused the Publisher. Initial isolated source copies
  lacked dependency checkout metadata and frontend packages. Restoring
  pinned dependency checkouts and local packages enabled the runs above.
- An installed C++ App with a custom message ran after moving the App
  and hiding the SDK and build tree. It checked the default capacity
  path and a separate Lazy Publisher with no Readers, no committed sample
  and no available loan. The Windows consumer first reported
  `OpenInstance` (code 53) during the example run. The same consumer
  passed after the other central exited. Run one test tree at a time
  on a host when Apps share an instance name.
- The first installed Python tests hit 900 s during repeated builds
  (Windows 900.19 s, WSL 900.05 s). Both had reached the revision 42
  exchange and normal shutdown. Windows recorded the resource update,
  WSL also recorded the addition. Other builds were running concurrently.
  These attempts did not establish final deployment cleanup.
  Both complete fixtures passed when run separately with the original
  900 s limit. This covers relocation, custom messages, RPC, Param, ABI
  rejection, repair, declared file changes and cleanup with user files
  preserved. The retries do not isolate a single cause for the slow builds.

### Reproduce / 重跑

Use matching sources, populated dependencies and separate Ninja Release
trees. Configure with `cmake -S src -B <tree> -G Ninja -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release`
and run `cmake --build <tree>`. Use the default App for the first two
selections. In a separate source copy enable `CONFIG_VINC_APP_PYTHON=y`
in `apps/vinc/vinc.conf` with a compatible interpreter first on PATH for
the third. Run each selection via
`ctest --test-dir <tree> -C Release --no-tests=error -V -R "<selection>"`.

```text
^(message_bus[.](error_protocol|lazy|cleanup|images|subscriber_demand)|module[.](plugin|plugin_initialize|context)|app[.]plugin|ui[.].*)$
^sdk[.]installed_(publisher_defaults|python|consumer)$
^(module[.]python(_services|_parallel)?|examples[.]user_module)$
```

After installing the locked web dependencies, use these commands from
the repository root. For the Chrome test set `VINC_UI_BUILD` to the
absolute default build path and `VINC_UI_BROWSER_CHANNEL=chrome`.

```text
npm --prefix src/vinc/ui/web run typecheck
node --experimental-vm-modules src/vinc/ui/tests/capacity/browser.mjs src/vinc/ui/web/node_modules/typescript
npm --prefix src/vinc/ui/web test
```

<a id="stage-6"></a>
## Stage 6 — Release scale and regression / 規模與回歸，2026-12-14 至 12-15

**4,000 個真實 Lazy Topic 可探索，無訂閱時沒有逐 Topic 的共享配置。**
Windows 與 WSL 各以搬移後的 installed SDK App 啟動中央、Publisher 及 Subscriber
三個獨立程序。兩輪都只啟用所訂閱的 142 個來源。最後退訂後，4,000 筆發布登記
仍在，這批共享名稱、預留紀錄和配置額度則都能回收。這是本次負載的結果，
不代表任意機器可承載同樣規模。

**本次容量換算。** 每個啟用的 Topic 實測平均 17,032 bytes。142 個合計
2.31 MiB。若以相同布局推算 4,000 個全啟用約需 64.97 MiB，相差約
96.45%。全啟用數字是推算值，並未建立 4,000 個 Eager 來源。
這個比例只適用於 Bus 的邏輯共享配置，實際 RAM 還包含登記與其他成本。

### Correctness / 驗收條件

- 每個 Publisher 使用 8 個 1,024-byte slot。先用 142 個 Eager 登記量得
  2,418,544 bytes，再將這個數字設為 4,000 個 Lazy 的共享上限。
  每輪第 143 筆訂閱都必須收到 Bus `ResourceExhausted / Subscribe`，
  既有的 142 筆繼續傳輸。重新訂閱成功驗證可再使用同一份預算。
- 每個檢查點讀完所有分頁，核對排序、Topic、schema、發布身分、訂閱數、
  epoch 是否有效及發布統計。對照本次執行的 journal，實際開啟現存共享名稱，
  檢查退役名稱已無法開啟。兩輪的額外物件數均為 0 → 426 → 0，
  每個啟用的 Topic 有 counter、control 和 payload 各一。
- 每組每輪 142 筆首發加 568 筆後續資料。兩輪共 1,420 筆，核對每筆
  Publisher、資料與序號。Eager 保留歷史，兩種模式都用 `NewOnly` 比較新資料。
  無訂閱時 Lazy 的 `push()` 回傳 `NoSubscribers`。關閉全部端點後重新檢查，
  等待程序正常離開與 journal 清理。
- 較早的探針曾把 Eager 第二輪的保留歷史當作新資料，且 Linux 計入了
  journal 的 owner 標記。已改用相同起點並以啟動後基線計算新增紀錄。
  Windows 有一次初測 UI 綁定失敗，該次資料未採用。規模測試會在獨立部署
  設定另一個可用 UI 埠，啟動出現失敗即中止。WSL 在原生檔案系統執行。

### Release results / 實測

Same CPU, OS, standard libraries, compilers, CMake and Python as stages 4–5.
WSL ran as root with a process-local soft FD limit of 32,768. Measurements
below ran separately after the build and CTest jobs. Windows and WSL share
the same physical machine. Other desktop activity was not controlled.

**4,000 Lazy.** 中央與 Writer 依序列出基線、登記、啟用、退訂、再啟用、再退訂、
關閉。Reader 列出基線與兩輪傳送、退訂。Windows 使用 process handles 與
working set，Linux 使用 FD 與 RSS。這些是階段取樣，包含程序本身及共享映射，
不能把各程序常駐量直接相加當成實體成本。

| Process | Handles or FDs | Resident MiB |
| --- | --- | --- |
| Windows Central | 193 → 193 → 619 → 193 → 619 → 193 → 193 | 13.39 → 16.36 → 18.82 → 16.60 → 18.82 → 16.60 → 13.98 |
| Windows Writer | 107 → 107 → 675 → 107 → 675 → 107 → 107 | 10.18 → 14.46 → 16.95 → 14.73 → 16.95 → 14.80 → 11.06 |
| Windows Reader | 107 → 391 → 107 → 391 → 107 | 9.97 → 12.41 → 10.69 → 12.40 → 10.67 |
| WSL Central | 45 → 45 → 471 → 45 → 471 → 45 → 45 | 9.74 → 11.74 → 13.99 → 11.87 → 13.99 → 11.99 → 11.99 |
| WSL Writer | 12 → 12 → 580 → 12 → 580 → 12 → 12 | 7.14 → 10.41 → 14.00 → 10.67 → 14.01 → 10.68 → 10.68 |
| WSL Reader | 12 → 296 → 12 → 296 → 12 | 6.65 → 10.22 → 7.45 → 10.22 → 7.45 |

Registration includes the Lazy no-reader check on every Publisher. Writer time
is wall / process CPU in ms. Central CPU includes the registration catalog sweep.
Resident delta is the Writer's registered snapshot minus baseline.

| Case | Register ms | Close ms | Writer Δ MiB | Central CPU ms |
| --- | ---: | ---: | ---: | ---: |
| Windows eager-142 | 137.4 / 15.6 | 102.7 / 15.6 | 0.88 | 171.9 |
| Windows lazy-142 | 33.7 / 15.6 | 27.2 / 15.6 | 0.23 | 46.9 |
| Windows lazy-4000 | 939.5 / 328.1 | 923.6 / 453.1 | 4.28 | 1500.0 |
| WSL eager-142 | 320.1 / 27.0 | 76.6 / 27.9 | 2.12 | 270.0 |
| WSL lazy-142 | 54.5 / 19.2 | 46.7 / 19.0 | 0.26 | 70.0 |
| WSL lazy-4000 | 1480.8 / 532.1 | 1357.2 / 505.7 | 3.27 | 2080.0 |

Each latency cell is nearest-rank p50 / p95 / p99 in µs. First delivery
includes sequential subscription, waiting for the local demand hint and first
publish. The probe yields while waiting for the hint, which costs CPU.
Delivery runs from the Writer timestamp to the Reader callback. Rate is
568 sends divided by Writer batch time, including sample preparation.

| Case · cycle | First µs | Push µs | Delivery µs | k sends/s |
| --- | ---: | ---: | ---: | ---: |
| Windows eager-142 · 1 | 519.0 / 729.2 / 881.2 | 2.4 / 6.0 / 6.8 | 1249.6 / 1778.2 / 1847.8 | 303.4 |
| Windows eager-142 · 2 | 531.0 / 711.5 / 857.2 | 3.8 / 7.1 / 41.5 | 293.0 / 471.2 / 589.4 | 198.1 |
| Windows lazy-142 · 1 | 1222.9 / 1553.9 / 1928.3 | 3.1 / 6.0 / 7.7 | 384.6 / 645.8 / 649.5 | 297.2 |
| Windows lazy-142 · 2 | 1195.0 / 1506.1 / 1968.8 | 3.0 / 6.0 / 7.4 | 534.4 / 1137.5 / 1180.3 | 294.2 |
| Windows lazy-4000 · 1 | 1262.1 / 1563.3 / 1882.8 | 2.9 / 4.4 / 6.9 | 504.0 / 789.1 / 799.7 | 319.7 |
| Windows lazy-4000 · 2 | 1265.3 / 1560.8 / 1809.5 | 2.7 / 4.6 / 5.4 | 494.8 / 887.2 / 902.0 | 329.0 |
| WSL eager-142 · 1 | 640.7 / 841.3 / 17683.1 | 4.1 / 13.5 / 25.0 | 198.0 / 311.7 / 420.9 | 158.4 |
| WSL eager-142 · 2 | 662.2 / 795.4 / 1141.2 | 2.6 / 3.2 / 3.6 | 191.5 / 325.2 / 336.1 | 367.6 |
| WSL lazy-142 · 1 | 2120.8 / 3234.7 / 16410.4 | 4.1 / 10.7 / 25.7 | 188.7 / 297.5 / 324.9 | 170.5 |
| WSL lazy-142 · 2 | 2149.7 / 2535.7 / 2879.6 | 3.5 / 9.5 / 46.9 | 104.1 / 210.2 / 243.7 | 195.0 |
| WSL lazy-4000 · 1 | 2113.9 / 3622.6 / 23426.7 | 3.2 / 7.5 / 12.2 | 88.3 / 157.0 / 168.8 | 254.3 |
| WSL lazy-4000 · 2 | 2043.7 / 2499.0 / 2953.4 | 4.6 / 10.9 / 26.9 | 242.6 / 505.1 / 600.0 | 172.4 |

**First-delivery p99 by run, ms.** 上表保留第一次測量。另用相同部署開兩組新程序，
下表每格依序為第一次啟用及退訂後重新啟用。每輪 142 筆的 p99 是第二大的值。
WSL 的首輪長尾在 Eager 也可見。尚無分段計時可以歸因於共享配置或通知。

| Case | Run 1 | Run 2 | Run 3 |
| --- | ---: | ---: | ---: |
| Windows eager-142 | 0.88 / 0.86 | 0.82 / 0.84 | 0.91 / 1.03 |
| Windows lazy-142 | 1.93 / 1.97 | 1.99 / 1.64 | 1.95 / 1.88 |
| Windows lazy-4000 | 1.88 / 1.81 | 2.00 / 2.05 | 2.14 / 2.19 |
| WSL eager-142 | 17.68 / 1.14 | 23.18 / 0.85 | 21.56 / 0.94 |
| WSL lazy-142 | 16.41 / 2.88 | 29.35 / 2.41 | 24.77 / 2.51 |
| WSL lazy-4000 | 23.43 / 2.95 | 27.55 / 2.46 | 30.12 / 2.79 |

### Eager before and after / 預設路徑

Repeat stage 1's `eager-cost` method with the saved pre-change binary A
and the stage 6 binary B, in ABBA order twice per platform. Each row uses
128 rounds. Registration and close include control round trips. Push is a
batch average across 4,096 calls per round, with no subscribers. Rate uses
total pushes divided by total measured batch time. CPU is the median of
four last-observed process times, RSS the largest observed resident sample,
including warm-up. Sampling every 5 ms can miss the end or a peak.

| Build | Register µs p50/95/99 | Push ns p50/95/99 | k pushes/s | Close µs p50/95/99 | CPU ms | MiB |
| --- | --- | --- | ---: | --- | ---: | ---: |
| Windows A | 488.90 / 640.60 / 846.50 | 1919.80 / 2423.10 / 2687.99 | 505.6 | 367.20 / 526.80 / 621.70 | 343.8 | 7.47 |
| Windows B | 481.40 / 664.80 / 912.10 | 1891.87 / 2467.58 / 2763.35 | 509.8 | 363.30 / 497.60 / 630.50 | 335.9 | 7.58 |
| WSL A | 494.21 / 629.88 / 715.37 | 930.57 / 1440.15 / 1532.02 | 994.8 | 445.74 / 602.99 / 665.62 | 170.0 | 5.30 |
| WSL B | 480.33 / 605.15 / 807.55 | 923.32 / 1307.74 / 1536.47 | 1007.8 | 443.67 / 580.95 / 757.28 | 165.0 | 5.50 |

預設 Eager 的平均吞吐在這次配對中相近。Windows 和 WSL 的登記 p99 都較高，
WSL 的關閉 p99 也較高。這份資料不足以保證尾端延遲不變。Lazy 在訂閱時增加
配置與通知成本，較適合大部分 Topic 閒置的情境。

### Control traffic / 控制流量

`message_bus_cleanup_tests demand-wire` uses two real loopback Bus sessions
in a single fixture with 142 Topics, five publications each and confirmed
close. Count both directions including frame headers. Exclude heartbeats,
OS transport overhead and shared data. Topology coalescing can change totals.
This is a separate workload from the 4,000-Topic process run.

| Case | Register B | Subscribe B | Traffic B | Unsubscribe B | Close B | Total B | Frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows eager | 34112 | 53308 | 0 | 28968 | 9656 | 126044 | 1702 |
| Windows lazy | 26018 | 73304 | 0 | 28968 | 9656 | 137946 | 1704 |
| WSL eager | 34112 | 40060 | 0 | 28968 | 9656 | 112796 | 1424 |
| WSL lazy | 26018 | 67620 | 0 | 28968 | 9656 | 132262 | 1606 |

### Regression / 完整測試與重驗

| Platform | Full CTest, first run | Capacity | Browser | Follow-up |
| --- | ---: | ---: | ---: | --- |
| Windows Debug | 186/190 | 16/16 | 11/11 | 4/4 with isolated ports |
| Windows Release | 185/190 | 16/16 | 11/11 | 4/4 with isolated ports, 1/1 original Recorder rerun |
| WSL Debug | 202/202 | 16/16 | 11/11 | No retries |
| WSL Release | 202/202 | 16/16 | 11/11 | No retries |

Both platforms passed the TypeScript check and all eight browser boundary
cases. Windows used Chrome. WSL used headless Chromium with its extra shared
libraries extracted in the test directory. The capacity fixture now gives
allocated synthetic rings a nonzero epoch and checks the active count. A
zero epoch describes an idle Publisher. No production code changed in this step.

Full CTest included Bus activation and rollback, multiple Publishers, host
turnover, delayed topology, Recorder and installed consumers with Python and
custom messages. The original 256-Topic Context smoke tests passed with
serial dispatch and two workers on each platform.

- **Windows UI.** `sdk.system_apps`, `sdk.multi_app`, `sdk.installed_application`
  and `ui.shell` failed in both original runs. The UI remained in restart wait,
  registration of the HTTP listener failed or a preview got HTTP 400.
  A different running App was observed listening on 127.0.0.1:31411.
  The individual HTTP responses were not traced to a PID.
  Copies of the SDK tests used a separate port for the service, clients,
  expected live setting and intentional bind conflict. The Shell smoke test
  used an isolated deployment with port 0. Default metadata remained 31411.
  **這是隔離對照。Windows 原設定整套仍有失敗，未宣稱全綠。**
  See [SDK isolation](../sdk/README.md#待處理事項).
- **Windows Release Recorder.** `sdk.installed_recorder` failed before recording.
  One App reported `CleanInstance` with native error 32. An unchanged standalone
  CTest rerun passed. With the same relocated binaries, a private state directory
  and automatic UI ports, 8/8 concurrent starts passed including database and
  typed payload checks. Keeping the previous owner's marker open without delete
  sharing reproduced the error. Releasing it allowed startup and recording.
  The original holder is unknown. See the [subsequent per-App recovery tests](../module_system/INSTANCE_JOURNAL_VALIDATION.md#stage-3).
- **macOS** 已實測 Eager 142、Lazy 142、Lazy 4,000 選 142 及搬移後的 SDK。各輪啟用、資源退役與首次交付延遲見 [Apple Silicon 驗收](../sdk/MACOS_ENTRY30_VALIDATION.md)。

### Reproduce / 重跑

Use fresh test-enabled Debug and Release trees as in stage 5. Run
`cmake --build <tree> --config <config> --parallel 4` and
`ctest --test-dir <tree> -C <config> --no-tests=error --timeout 300 --output-on-failure`
for each tree and the standalone [capacity tests](../ui/tests/capacity/README.md).
Keep the default UI port available for the official SDK suite. Retain the
first logs before a targeted `-R "^sdk[.]installed_recorder$"` rerun.
Use the stage 5 web commands for each App build. Use the
[Context scale instructions](../module_system/tests/context_scale/README.md)
to install a fresh Release SDK and build and move ScaleApp. Set the WSL FD
limit before launch. Use a fresh output directory for each run.

```text
python -B src/vinc/module_system/tests/context_scale/demand.py <moved>/ScaleApp/ScaleApp <output>
<release-build>/framework/message_bus/tests/message_bus_cleanup_tests demand-wire
<release-build>/framework/message_bus/tests/message_bus_cleanup_tests eager-cost
```

Use `python3` on Linux and append `.exe` on Windows. Save the CSV output
of both Bus commands. To compare Eager with the pre-change working tree,
the original saved binary is required. A release tag alone cannot reproduce A.
