# Context capacity validation / Context 大量訂閱驗收

2026-12-16 的 Apple Silicon 實測、工具鏈與仍待驗證的規模見 [macOS entry 30 驗收報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

<a id="stage-1"></a>

## Stage 1 — Before changes / 修正前基線 · 2026-12-14

**Reproduced in both the registry and the parallel dispatcher.** This records
the old failures. Passing these tests does not mean the limit has been lifted.
[交付契約](CONTEXT_CAPACITY.md) · [整合結果](#stage-4)

### 兩個不同的失敗點

兩者都回 `ModuleSystem / CapacityExceeded / Pump`（domain 3、code 9、operation 52）。
單看錯誤文字無法判斷發生在哪個階段，須檢查訂閱結果與中央端點。

| 測試 | 控制條件 | 實際結果 |
| --- | --- | --- |
| `module.context_capacity` | 分開登記一般 Frame 與 Recorder 使用的 image callback，每筆不同 Topic | 各自成功 256 筆。目標 1,024、4,000 都在第 257 筆被 Context 拒絕。 |
| 同一測試的對照 | 拒絕後查同名 Topic 的中央端點數，再用無 callback 訂閱、確認關閉 | 數量依序 0 → 1 → 0。原第 1、129、256 筆可接收且內容正確；逐一等待 close ACK，抽查三處皆已清除。 |
| `module.topic_scheduler` | 唯一 Worker 保留舊工作，255 個其他工作排隊，呼叫 prune 再提交 | 新名稱被拒，同名後續工作在放行後執行。保留部分 Worker 建立失敗回滾測試。 |
| `module.context_turnover` | 真實 Plugin、1 個 Topic Worker、256 筆。舊 callback 未返回，控制 hook 先確認退訂再重訂 | 同名成功。異名在中央已成功登記，平行 pump 卻返回上述錯誤。測試另行執行序列 pump，同一新訂閱即收到 1 筆，不需重訂。 |

**根因**：`Context::register_callback()` 在通知接線後檢查本地登記數；
`TopicScheduler::submit()` 卻計算排程器尚持有的不同 Topic。
`prune()` 不會刪掉進行中工作。異名替換時仍只有 256 筆有效訂閱，
排程器卻要同時容納舊工作、255 個其他工作和新名稱。保留舊工作的生命週期是必要的。
只移除登記端檢查仍會在派送時失敗。

[實際 Module 測試](tests/context_capacity.cpp)利用中央命令的批次邊界隔開重訂與放行。
只有舊 callback 已進入才能重訂，且提交完成時它仍未返回。排程失敗會先等待
Worker 結束，無法執行下一個放行命令，因此設 2 秒保底退出。判定依據是實際
pump 錯誤、中央查詢和交付結果，不能用等待逾時代替。序列復驗只存在於測試中。
後續改登記及排程時分別反轉對應的舊版斷言，保留同一負載及同步點。

### Cost samples / 實測成本

同一台 Ryzen 7 5700X3D，Windows x64 build 26300、MSVC 19.51.36257／MSVC STL、
CMake 4.3.2。WSL2 Ubuntu 24.04.5、kernel 6.18.58.1、GCC 13.3.0／libstdc++、
CMake 3.28.3，root，FD 軟限制 10,240。Ninja，工作樹基於 `6382371`，
包含尚未提交的 Lazy Publisher 等修改。比對兩平台 5 個測試／建置檔與 8 個
Context、排程、Bus、設定檔內容相同。兩套環境共用機器，部分測試同時執行。
以下計時僅作同規模重跑參考，不比較 OS 優劣。

四種組態各通過 9/9 項 CTest。每組另以 `--repeat until-fail:3` 重跑
`module.context_turnover`、`module.topic_scheduler`，均如期重現。未修改正式實作。
Mac、Python、乾淨 installed SDK 與搬移部署未在本階段重驗。

**只有訂閱、尚無來源**。每個組態每種路徑各三次，分別嘗試 256、1,024、
4,000 筆，實際全部僅登記 256 筆。登記時間截到第 256 筆成功，含跨程序通知
接線。退訂為 256 次逐筆 `close()` 等 ACK，不含事後本地清理。空 pump 為
100 次 `pumpOnce()` 平均。表中為三次中位數，最後附各次原始值。

| 組態 | 路徑 | 登記 ms | 退訂 ms | 空 pump µs/輪 |
| --- | --- | ---: | ---: | ---: |
| Windows Debug | typed | 299.08 | 138.14 | 1821.07 |
| Windows Debug | image | 290.50 | 132.61 | 1817.06 |
| WSL Debug | typed | 322.55 | 92.43 | 430.16 |
| WSL Debug | image | 294.89 | 93.28 | 430.93 |
| Windows Release | typed | 161.74 | 75.22 | 59.87 |
| Windows Release | image | 163.22 | 77.29 | 64.78 |
| WSL Release | typed | 234.10 | 68.51 | 26.04 |
| WSL Release | image | 233.87 | 70.23 | 26.56 |

**已映射 256 個來源**。獨立 `capacity-active` 模式在同一 Manual Plugin
建立收發雙方，中央在獨立程序。每個 Frame 使用 4 個 slot，每格上限 8,192 bytes，
僅設定 sequence，非滿載 payload。先映射再計時，每輪先發布後執行序列
`pumpOnce()`，每組 20 輪。表中前三欄為每輪平均，不含發布時間。
最後一欄為獨立排程器測試，1 個 Worker 被占用時提交 255 個其他工作的總時間。

| 組態 | 0 個發布 µs | 10 個發布 µs | 256 個發布 µs | 排程提交 µs |
| --- | ---: | ---: | ---: | ---: |
| Windows Debug | 3633.90 | 4348.25 | 17715.10 | 991 |
| WSL Debug | 942.25 | 1180.35 | 6919.75 | 736 |
| Windows Release | 202.70 | 245.60 | 924.80 | 82 |
| WSL Release | 95.55 | 116.00 | 682.45 | 69 |

每組核對各 Topic，三段各交付 0、200、5,120 筆。最後向同一來源連發 8 筆，
另一來源發布 1 筆，確認只遺失 4 筆、低頻來源收到 1 筆，該發布端碰撞為 0。
此案例驗證覆寫，沒有刻意占住 Reader。獨立模式需要同時保留大量映射，
不把高 FD 額度列成日常 CTest 的前置條件。

**未達成的負載**：1,024 和 4,000 都無法完成 callback 登記，因此沒有這兩種
規模下的空閒 CPU、記憶體、稀疏與全量吞吐、延遲分位數或跨程序 payload 成本。
256 筆的同程序量測不能替代這些數據，也不能用來決定逐 Topic 通知。
後續完整測量見[第四階段](#stage-4)。

### Reproduction / 重跑

從已啟用測試的建置樹執行，依組態替換路徑。獨立模式沿用 `ctest -V`
列出的 `module.context_capacity` 執行檔及 Plugin 絕對路徑，最後參數改成
`capacity-active`。測試內的父程序等待上限為 90 秒。

```text
cmake --build <build> --config <config> --parallel 5 --target module_context_tests module_topic_scheduler_tests module_context_wait_tests module_parallel_tests module_parallel_stop_tests
ctest --test-dir <build> -C <config> --no-tests=error --timeout 200 -V --output-on-failure -R "^module[.](context|context_wait|context_capacity|context_turnover|topic_scheduler|parallel|parallel_images|parallel_stop|parallel_image_stop)$"
ctest --test-dir <build> -C <config> -V --no-tests=error --repeat until-fail:3 -R "^module[.](context_turnover|topic_scheduler)$"
<module_context_tests> <absolute-path-to-module_context_helper> capacity-active
```

初次獨立執行的指令有誤。Windows 將未加引號的相對路徑解析成 `build.bat`
參數，WSL 把工作目錄重複接到 Plugin 絕對路徑，得到 LoadPlugin。
修正路徑後兩平台皆通過，首次結果不計入成本。
本機紀錄在 `build/lazy-one/`，初次失敗為 `ctx1-final-d-*-active.log`，
最終為 `ctx1-{d,r}-{win,lin}-{tests,active}.log` 及 `ctx1-repeat-*-tests.log`。

### Raw timings / 原始時間（µs）

每行依目標 256／1,024／4,000 列出三組「登記、關閉、100 輪空 pump 總時間」。
mapped 行為 0／10／256 個來源發布時，各 20 輪 pump 總時間。

```text
Windows Debug typed (299805, 138143, 182107) (281351, 132734, 174078) (299082, 141402, 224791)
Windows Debug image (290496, 132612, 181706) (282946, 123696, 174568) (317165, 140318, 207161)
Windows Debug mapped 72678 86965 354302
WSL Debug typed (337833, 89300, 43016) (293141, 92427, 42237) (322547, 106633, 107534)
WSL Debug image (300174, 93038, 50025) (294890, 95090, 43093) (287963, 93283, 40924)
WSL Debug mapped 18845 23607 138395
Windows Release typed (161744, 75219, 6152) (158535, 79457, 5987) (165460, 75225, 5939)
Windows Release image (156387, 74135, 7053) (167506, 78137, 5984) (163218, 77293, 6478)
Windows Release mapped 4054 4912 18496
WSL Release typed (260133, 68615, 2844) (230300, 67609, 2604) (234101, 68511, 2580)
WSL Release image (232171, 67137, 2593) (233871, 70228, 2663) (233912, 72198, 2656)
WSL Release mapped 1911 2320 13649
```

<a id="stage-2"></a>

## Stage 2 — Registration and serial dispatch / 登記與序列派送 · 2026-12-14

**Windows and WSL, Debug and Release, 14/14 per configuration.** Typed and
image subscriptions independently reached 4,000. Parallel scheduling still
has its original limit. Rebuild Host and Plugins together for entry 26.

沿用第一階段環境與基線工作樹，兩邊另比對 Plugin 入口，共 14 份相關原始碼、
設定及測試檔一致。Bus v8 未改。每組合併計算 10 項 Module 和 4 項 Bus 測試。
這輪未重驗 macOS、Python、installed SDK、搬移部署或 Recorder 全程錄製。

- 一般與映像訂閱分開執行。每筆不同 Topic，分別登記 256、1,024、4,000 筆。
  末筆另加同名無 callback 訂閱，中央端點數由 1 增為 2，關閉後回到 1。
  在首、中、末三處逐一發布並驗證內容，逐筆等待退訂 ACK 後抽查相同位置為 0。
- 中央已有端點後，測試刻意讓本地 callback 捕獲失敗，後續查詢確認端點已撤回。
  保留一筆有效訂閱，另外連續訂閱與關閉 512 次，全程不 pump，四組最多各留
  2 份已關閉的捕獲。析構中重新訂閱與關閉成功，批次清除 64 個映像訂閱後，
  下一輪 pump 正常交付原訂閱，受追蹤的捕獲已全部釋放。此數值只對應該情境。
- `module.plugin` 涵蓋舊入口版號拒絕。平行排程的兩項基線仍按**已知限制**
  驗收，異名替換仍可觸發 `CapacityExceeded`，須待第三階段反轉斷言。

### Timing samples / 序列成本

每格依序為 **登記總耗時 / 逐筆退訂總耗時 / 100 次空 pump 總耗時**，單位 µs。
每種規模各一次，空 pump 時沒有 Publisher。登記與退訂含跨程序控制成本。
不代表 4,000 個來源同時發布時的延遲，也不從單次結果推算加速比。

| 組態 | 路徑 | 256 | 1,024 | 4,000 |
| --- | --- | ---: | ---: | ---: |
| Windows Debug | typed | 309287 / 138514 / 178885 | 1368316 / 640458 / 721834 | 7230975 / 5140199 / 3455467 |
| Windows Debug | image | 319972 / 141112 / 190734 | 1403105 / 633176 / 888483 | 8306564 / 5047191 / 3537100 |
| WSL Debug | typed | 320103 / 95064 / 42264 | 1272645 / 392020 / 168198 | 5246482 / 1929342 / 706719 |
| WSL Debug | image | 294868 / 94543 / 40692 | 1259905 / 415336 / 178317 | 5091713 / 2280050 / 694529 |
| Windows Release | typed | 172725 / 77822 / 5918 | 671738 / 323916 / 32367 | 3005382 / 1483939 / 132148 |
| Windows Release | image | 163886 / 78736 / 6100 | 666704 / 339180 / 32266 | 2971668 / 1493972 / 128892 |
| WSL Release | typed | 262182 / 65045 / 2503 | 959935 / 295552 / 13637 | 3909333 / 1187582 / 57230 |
| WSL Release | image | 227945 / 68386 / 2633 | 989848 / 304430 / 14478 | 3836166 / 1340849 / 63185 |

### Reproduction / 重跑

在已啟用測試且符合相同組態的建置目錄執行。以下將分次跑的測試合併為同一組。

```sh
cmake --build <build> --config <config> --parallel 5 --target module_context_tests module_topic_scheduler_tests module_context_wait_tests module_parallel_tests module_parallel_stop_tests module_plugin_tests message_bus_cleanup_tests
ctest --test-dir <build> -C <config> --no-tests=error --timeout 200 -V -R "^module[.](plugin|context|context_wait|context_capacity|context_turnover|topic_scheduler|parallel|parallel_images|parallel_stop|parallel_image_stop)$|^message_bus[.](cleanup|images|notification_snapshots|subscriber_demand)$"
```

<a id="stage-3"></a>

## Stage 3 — Parallel scheduling / 平行排程 · 2026-12-14

**Windows and WSL, Debug and Release, 14/14 per configuration.** Both
replacement cases delivered once on the parallel loop. No serial retry was
used. The 4,000-job stress test exercises the scheduler directly.

沿用第一階段的 Windows x64／WSL2 Ubuntu 24.04.5、CPU、工具鏈與工作樹，
兩平台比對第二階段所列 14 個相關檔案一致。使用 Plugin entry 26、Bus v8。
先跑第二階段相同的 14 項 CTest，再補強排程器測試，重建並重跑下列項目。
表內重跑次數不含首輪。

| 平台與組態 | 首輪 | `module.topic_scheduler` | `module.context_turnover` | `module.parallel` | `module.parallel_images` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows Debug | 14/14 | 10/10 | 3/3 | 3/3 | 3/3 |
| WSL Debug | 14/14 | 10/10 | 3/3 | 3/3 | 3/3 |
| Windows Release | 14/14 | 10/10 | 3/3 | 3/3 | 3/3 |
| WSL Release | 14/14 | 10/10 | 3/3 | 3/3 | 3/3 |

### What changed / 驗收判準

- **真實 Plugin 交接**。沿用 256 筆有效訂閱及 1 個 Worker 的基線。舊 callback
  未返回時，由控制命令關閉原端點並同名或異名重訂。兩種情境都在放行後由平行
  pump 交付一次正確內容並正常停止，沒有再呼叫序列 pump。另以 2 個 Worker
  驗證同名多訂閱保持序列、不同 Topic 重疊、控制工作、獨立游標、停止與 RPC 防護。
- **受控排隊**。1 個 Worker 保留舊工作，加入 4,000 個不同名稱，另插入再移除
  隊首、隊中和隊尾的 3 個待取工作。補查 10 次後仍為 4,000 筆待取、1 筆執行中，
  該執行者只有 1 次後續檢查。撤銷舊需求、加入異名及同名替代工作後，待取 4,001 筆，
  舊工作仍獨佔名稱。放行後核對 FIFO 順序、同名交接與舊批次未續跑。
  停止後索引、待取、執行中、後續檢查及 Worker 均為 0。
- **公平性與補查**。熱門工作連續 20 回合，冷門工作在第一回合結束後取得執行權。
  同名持有者尚在執行時提交 1,000 次替代工作，只派送最後一份。
  中途讓位與完成前的補查會合併，未完成的批次先繼續。另以 2 個 Worker 做 512 輪
  完成與補查競爭，每輪只有一次執行。此壓力測試不保證窮舉所有時序。
- **故障與生命週期**。第 2 個 Worker 建立失敗時回收第 1 個。兩個執行者先後故障時，
  只喚醒協調端一次，保留首個故障，拒絕新提交且不執行等候中的工作。
  最後一份捕獲物件析構時可重新查詢排程器。原有停止與逾時測試保持通過。

本階段的 4,000 筆排程工作不經 Bus。第二階段的 4,000 筆真實訂閱使用序列派送。
兩者都不能代替 [第四階段](#stage-4) 的實際高負載平行收發、
成本測量、Python、乾淨 SDK 與搬移部署。macOS 原生仍列在 [TODO](../../../TODO.md)。

### Reproduction / 重跑

使用第二階段的建置目標和 14 項測試，再追加以下兩組。每次使用相同組態的測試程式及 Plugin。

```sh
ctest --test-dir <build> -C <config> --no-tests=error --repeat until-fail:10 -V -R "^module[.]topic_scheduler$"
ctest --test-dir <build> -C <config> --no-tests=error --repeat until-fail:3 -V -R "^module[.](context_turnover|parallel|parallel_images)$"
```

<a id="stage-4"></a>

## Stage 4 — Integration and scale / 整合與成本 · 2026-12-14

**Windows and WSL, Plugin entry 26.** Independent C++ writer and reader
processes used the installed SDK. The Python deployment checks use their own
fixture. Native macOS and end-to-end Recorder coverage remain separate.

[測試與量測定義](tests/context_scale/README.md) · [登記原始值](tests/context_scale/registration.csv) · [收發和獨立計數](tests/context_scale/results.csv) · [Mac 交接](../../../TODO.md)

### Integration / 整合

同第一階段 CPU、OS、工具鏈與工作樹。CPython 分別為 3.13.12 和 3.12.3。
比對兩邊 `src`、`apps`、`examples`、`tools`、`tests`、`vinc_messages` 中的 804 份
原始碼、測試與設定檔 SHA-256 一致，排除 Markdown、CSV 與第三方目錄。
以下是**相關子集**，以各組態的 CTest 結果與三項 SDK 重跑合計，未執行全專案 CTest。

| 每個組態 | 首輪通過 | 重新配置後重跑 | 合計通過 |
| --- | ---: | ---: | ---: |
| Windows Debug、Release | 45/48 | 3/3 | 48/48 |
| WSL Debug、Release | 48/51 | 3/3 | 51/51 |

```sh
ctest --test-dir <build> -C <config> --no-tests=error -V --output-on-failure -R "^(sdk[.](installed_python|installed_consumer|installed_application|python_module_registration|python_selection)|module[.](plugin|context|context_wait|context_capacity|context_turnover|topic_scheduler|parallel|parallel_images|parallel_stop|parallel_image_stop)|message_bus[.].*)$"
ctest --test-dir <build> -C <config> --no-tests=error -V --output-on-failure -R "^sdk[.]installed_(consumer|python|application)$"
```

- 包含 Plugin、Context、排程與同名／異名交接、映像、停止與異常退出。
  Bus 含拓樸、Lazy、Reader 保護、預算不足、映射失敗、清理和重試。
  WSL 另有 3 項刻意耗盡 FD 的測試，OS 資源限制仍有效。
- SDK 涵蓋 consumer、application、Python，安裝至新目錄、搬移、
  自訂訊息、C++／Python 收發、平行回呼、RPC、Param、ABI 拒絕和清理。
  另測 Python 選擇和 Module 註冊。來源 App 未啟用 Python，未跑來源版
  `module.python_*`，4,000 筆數據來自 C++。
- **首輪 SDK 失敗保留**。四組皆在安裝後的 `find_package` 被擋下。
  Release 抽查原始和 installed `config.hpp` 雜湊相同（`53fa6ae4…`），
  `vincConfig.cmake` 仍保存 `386a3c72…`。先用 `cmake -S src -B <build>`
  重新配置並重建，再用新安裝目錄重跑。沒有關閉檢查或修改 SDK 實作。
  [增量相依待修](../sdk/README.md)。本機首輪與重跑 Log 分別為
  `build/lazy-one/ctx4-{win,lin}-{debug,release}-{tests,repeat}.log`。
- **WSL Debug 一次未解的收尾失敗**。序列 256 筆已通過全量、刻意覆寫及低頻驗證，
  Reader 發出 drained 後立即回報 `gate failed: closed`。Writer 約 176 ms 後
  才完成關閉，中央最後確認程序皆退出。原斷言混合 pump 結束、停止、失敗及逾時，
  未留下第一原因。加入分項診斷後同條件 16/16 通過，雙 Worker 亦通過。
  原始 `/home/jay/vinc-ctx4/dbgrun/t256-w0` 保留，不能據此宣稱已修復。
  另有啟動早於檔案安裝完成、結果目錄重用及試跑 UI 埠衝突，
  換獨立目錄、等待安裝完成並為測試副本指定 39742／39743 後重跑。
  不把上述試跑列入正式效能樣本。

### Matched workloads / 同規模參考

序列 256 筆 typed 空 pump 每輪平均（µs），第一階段三次中位數 → 本輪一次，
Windows Debug 1,821 → 1,854、Release 59.87 → 59.60，WSL Debug 430 → 426、
Release 26.04 → 25.14。兩邊的 typed／image 皆依序完成 256、1,024、4,000
筆登記、100 輪空 pump、首中末實收與關閉抽查。4,000 筆 typed 的 Release
登記／退訂總時間 Windows 2.86／1.47 秒，WSL 4.24／1.33 秒。
該子集與其他工作有重疊，不能直接換算加速比。

沿用第一階段 `capacity-active` 的 256 個已映射來源，單一 Manual Plugin，
20 輪平均 µs，對應總筆數 0／200／5,120。各組 burst 均為 8 筆、lost 4、cold 1、
collisions 0。最後一欄另用獨立測試副本，從 `held_topic_turnover` 保留一個
Worker 卡在同步點，連續 submit 255 個不同名稱、確認 ready=255 後放行並收完。
只計提交迴圈總 µs，與舊版同規模，但工作物件與測試程式不同。

| 組態 | 0 發布 | 10 發布 | 256 發布 | 255 筆排程提交 |
| --- | ---: | ---: | ---: | ---: |
| Windows Debug | 3659.20 | 4286.80 | 17743.15 | 493 |
| Windows Release | 218.95 | 241.30 | 942.30 | 47 |
| WSL Debug | 994.25 | 1209.75 | 6645.60 | 196 |
| WSL Release | 89.80 | 113.40 | 567.35 | 42 |

### Two processes / 真實跨程序收發

Debug 搬移 App 以 256 筆驗功能。下表為 Release，編譯及 SDK 測試結束後各平台
循序執行，每格一組，不綁核心。每次先閒置 2 秒，10 個活躍來源合計 1,000 筆
（目標每秒 500 筆），再讓所有來源連發 4 輪（4,096 或 16,000 筆）。
每個來源都核對身分、序號與數量，正常階段全部收到。全量吞吐是短批次首筆發布到
末筆進入 callback 的筆數除以秒數，**不能當成可持續速率**。

| 平台 | Topic | Worker | 稀疏 p50 / p95 / p99 ms | 全量 p50 / p95 / p99 ms | 全量筆/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows | 1024 | 0 | 0.489 / 0.783 / 0.832 | 3.915 / 9.017 / 9.103 | 202,180 |
| Windows | 1024 | 2 | 0.081 / 0.497 / 0.634 | 7.074 / 9.143 / 9.982 | 201,811 |
| Windows | 4000 | 0 | 0.738 / 1.092 / 2.017 | 13.757 / 22.512 / 22.799 | 263,011 |
| Windows | 4000 | 2 | 0.159 / 0.330 / 0.378 | 29.089 / 41.079 / 42.767 | 191,188 |
| WSL | 1024 | 0 | 0.091 / 0.128 / 0.243 | 0.791 / 1.405 / 1.643 | 300,765 |
| WSL | 1024 | 2 | 0.310 / 0.522 / 0.575 | 9.689 / 12.523 / 13.200 | 240,099 |
| WSL | 4000 | 0 | 0.325 / 0.378 / 0.465 | 2.838 / 4.422 / 5.378 | 275,855 |
| WSL | 4000 | 2 | 1.669 / 1.918 / 2.005 | 44.926 / 56.041 / 58.304 | 213,693 |

每組再故意讓一個 callback 停住，向同一個 8 格 RingBuffer 連發 256 筆，
都留下最新 8 筆、累計遺失 248 筆，9 個低頻來源全數收到。雙 Worker 在阻塞解除前
已有其他來源進展，序列模式在解除後處理。兩端 close 成功，中央確認程序退出。
發布端累計 Reader 保護碰撞為 0。等待發生在 callback 取走副本之後，
覆寫與 Reader 複製時的等待是不同事件。

### Resource cost / 資源成本

接收程序的 CPU 欄為閒置／稀疏兩段各約 2 秒的程序 CPU 毫秒。
記憶體與 Handle／FD 依序為啟動／已訂閱但無發布端／全量／退訂 500 ms 後。
這是工作集或 RSS 快照，包含共享映射、測試與 Host 成本，不能當成私有配置或記憶體上限。

| 平台 | Topic | Worker | CPU ms | 記憶體 MiB | Handle 或 FD |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows | 4000 | 0 | 0 / 500 | 10.0 / 16.6 / 69.8 / 11.6 | 107 / 108 / 8108 / 108 |
| Windows | 4000 | 2 | 0 / 46.875 | 10.0 / 18.1 / 71.5 / 13.1 | 107 / 110 / 8110 / 110 |
| WSL | 4000 | 0 | 133.911 / 267.314 | 6.3 / 9.8 / 94.2 / 16.1 | 12 / 12 / 8012 / 12 |
| WSL | 4000 | 2 | 675.916 / 714.693 | 6.3 / 11.3 / 95.7 / 18.0 | 12 / 12 / 8012 / 12 |

- WSL 零 Worker 的閒置時間折合約 6.7% 單核心，兩個約 33.8%。
  兩組退訂後 FD 都回到起始數。RSS 尚未完全回落，單次快照無法判定洩漏。
- Windows 的 `GetProcessTimes` 短窗讀值不穩定，**0 不代表沒有工作**。
  另以 Release Plugin 副本在 `usage()` 加上
  `QueryProcessCycleTime(GetCurrentProcess(), &cycles)`，取區段差值。
  0／2 Worker 閒置 2,004.97／2,009.05 ms 分別為 587,465,100／1,367,904,900
  cycles，同次 CPU 時間為 312.5／1,343.75 ms。稀疏段為
  1,422,218,700／1,503,539,700 cycles。沒有用時脈換算 CPU 百分比。
- Writer 從 107 增至 16,107 個 Handle，WSL 從 12 增至 **16,012 個 FD**，
  關閉後均回到原數。WSL 原本 soft limit 10,240 不足以完成這個配置，
  僅在測試 Shell 提至 32,768。沒有修改系統預設，也未驗證 10,240 下的確切失敗筆數。
  解除 callback 筆數門檻無法消除每個端點的實際成本。

### Work volume / 獨立探針

下列為另一次 Release 量測。等待返回含 timeout，不等於收到幾次 OS 通知。
序列計完整 `pump_batch()`，平行只計協調端整理及提交，未計 Worker 運行時間，
兩欄不能直接比較快慢。計數器可能跨過窗口端點。詳見[插入點](tests/context_scale/README.md)。

| 平台 | Topic | Worker | 階段 | 等待返回 | 輪數 | 檢查筆數 | Worker 輪次 | 協調端 ms |
| --- | ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| Windows | 4000 | 0 | idle | 119 | 119 | 476000 | 0 | 236.2 |
| Windows | 4000 | 0 | sparse | 229 | 332 | 1332000 | 0 | 455.8 |
| Windows | 4000 | 2 | idle | 129 | 130 | 520000 | 520000 | 10.9 |
| Windows | 4000 | 2 | sparse | 247 | 247 | 514278 | 515278 | 26.2 |
| WSL | 4000 | 0 | idle | 186 | 186 | 744000 | 0 | 128.9 |
| WSL | 4000 | 0 | sparse | 299 | 400 | 1600000 | 0 | 261.9 |
| WSL | 4000 | 2 | idle | 197 | 197 | 788000 | 788000 | 15.2 |
| WSL | 4000 | 2 | sparse | 301 | 301 | 801423 | 802423 | 22.7 |

**建議**。維持序列預設。慢 callback 確實可由其他 Worker 分擔，但本次輕量
callback 的全量 p99 在兩平台均升高。沒有 Publisher 時仍有大量空檢查。
值得另案量測依 Topic 標記就緒的收益，尤其是 4,000 筆中只有 10 個活躍的情況。
需對照發布端負擔、合併通知、退訂重訂與漏通知補查。只加快速通知、保留相同
頻率的全量掃描，無法處理這次測到的閒置成本。本輪沒有更動通知協定、補查間隔或 Worker 預設。
