# Context scale probe / 跨程序負載驗收

This standalone SDK consumer exercises a writer and a reader in separate
Module processes. It is opt-in because thousands of mappings require a high
descriptor allowance. The installed App includes its usual System Modules.
Use the same SDK and toolchain configuration for every participant.

## Reproduction / 重跑

從專案根目錄執行。先依 [SDK 說明](../../../sdk/README.md)準備已建置的
`<producer>`。各組態使用不同空目錄。以下使用單組態 Ninja，Windows
請在已啟用編譯器的終端執行，並在最後一行補上 `.exe`。Linux 可用子 Shell
執行 `ulimit -Sn 32768`，前提是 hard limit 允許。記錄實際上限，勿修改系統設定。

```sh
cmake --install <producer> --config Release --component VincSDK --prefix <sdk>
cmake -S src/vinc/module_system/tests/context_scale -B <consumer> -G Ninja -DCMAKE_BUILD_TYPE=Release -Dvinc_DIR=<sdk>/lib/cmake/vinc
cmake --build <consumer> --target ScaleApp --parallel 3
cmake --install <consumer> --component VincApp_ScaleApp --prefix <moved>
python src/vinc/module_system/tests/context_scale/run.py <moved>/ScaleApp/ScaleApp <new-results> --topics 1024 4000 --workers 0 2
```

- Debug 煙霧測試換用 Debug SDK 與 `--topics 256`。每組獨立啟動一次 App，
  不同次執行請換結果目錄，避免沿用檔案同步點。App 名稱固定，同平台請循序測。
  Socket Shell 用動態埠，檢查 `app.log` 確認服務狀態並避免 UI 埠衝突。
- Tcl 等待兩個 Module 完成或收到失敗訊號，最長 300 秒。外層每組上限 320 秒。
  即使兩份 `.done` 已存在，`failed` 仍優先。失敗先保留 `app.log`、框架 Log、
  兩份 CSV 和已到達的同步點。讀取逾時時查核累計交付數、目標筆數及 pump 狀態。
- Reader 訂閱全部 Topic 後啟動 `pumpLoop`，等 500 ms，取樣 2 秒無 Publisher
  的閒置成本。再建立 10 個 Publisher，各暖身一次，每 20 ms 各發布一次，
  共 100 輪。其餘來源逐一建立並暖身，接著全體連發 4 輪，不限速。
  每個 Topic 一個 Publisher，Eager，8 格，每格上限 1,024 bytes。
  訊息欄位為三個 uint64，另含框架 metadata，沒有填滿整格。
- 檢查發布者、來源、遞增序號、每個 Topic 的筆數和總數。最後讓 Topic 0
  的 callback 停住，另發 256 筆到同一 Topic，再向 9 個低頻 Topic 各發一筆。
  8 格應留下最新 8 筆，合計遺失 248 筆。兩個 Worker 時，必須在解除阻塞前
  看到低頻回呼進展。序列模式則等阻塞解除後收完。兩端明確 `close()` 並等 ACK。

### Sparse traffic with all Publishers / 全部來源已就緒的稀疏傳送

重跑上方命令時，改用新的結果目錄並加上 `--warm-all front`、`--warm-all middle`、
`--warm-all tail` 或 `--warm-all spread` 其中一項。這四種模式會先建立全部來源，
等每個 Topic 的暖身訊息都已交付，才開始同樣的 100 輪稀疏發布。前十個 Topic 的
訂閱順序分別在開頭、中央、末尾或等距分散。發布順序、身分、訊息數、全量與過載斷言不變。
位置指註冊順序，不保證 Worker 執行順序。此時 `expand` 不再建立新來源，不能和預設
模式比較這段的配置時間。`idle` 仍在建立來源前量測。

Use a fresh output directory for each placement. With `--warm-all`, all sources
deliver one sample before the ten active Topics start periodic transmission.
Only subscription order varies between placements. Omit this option for the
ten-Publisher baseline. Run `--sample-stats` separately.

### Statistics / 統計

每個 Topic 在自己的最後一筆預期 callback 內擷取遺失數。以完成計數同步後，
Reader 主執行緒驗證每個快照都在才加總。這個取樣時點沿用原始驗收設定。
若要驗證[統計與派送並行](../../../message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#stage-4)，
在上方 `run.py` 命令加上 `--sample-stats`。Reader 主執行緒在等待交付時額外掃描全部訂閱，
每次核對單一來源分項及累計。Writer 退場前，再與各 callback 留下的最終數字逐筆比對。
掃描結束後才從同一執行緒呼叫 `close()`。在 `app.log` 查看 `subscriber_scans`，
它包含最後一次核對。取樣會增加負載，不宜直接比較不同設定的延遲。
兩端仍逐筆確認退訂，另見[收尾競爭紀錄](../../INSTANCE_JOURNAL_VALIDATION.md#stage-4)。

## Sparse delivery diagnostics / 稀疏傳送診斷

每個活躍 Topic 須收到暖身 1 筆和定期發布 100 筆。逾時仍判失敗，即使交付數加遺失數剛好
等於 101。先看 `app.log` 的第一個錯誤，再用 `topic`（`scale/N` 的 N）和 `sequence` 對照兩端。

| File | 內容 |
| --- | --- |
| `sparse_summary.csv` | 逐 Topic 發布、交付、最後收到的序號、遺失筆數、覆蓋事件數、超大訊息及來源數。時間統計排除暖身。 |
| `sparse_writer.csv` | 每筆成功發布的 `sent_ns` 和 `returned_ns`，分別在呼叫 `push()` 前及確認成功後取樣。 |
| `sparse_reader.csv` | 訊息攜帶的 `sent_ns` 與 callback 入口的 `arrived_ns`。缺號可回查 Writer 是否已送出。 |
| `sparse_stats.csv` | Reader 在稀疏階段完成或等待中斷時逐筆擷取的統計。各列 `snapshot_ns` 可能不同。 |

時間為同機單調時鐘奈秒。發布間隔取相鄰的 `sent_ns` 差，callback 間隔取相鄰的
`arrived_ns` 差，延遲則取同一筆的 `arrived_ns - sent_ns`。若序號 N 消失，檢查 N+8
何時成功返回。同一格再次使用時，舊訊息可能已經在等候很久，無須一次停滿八個週期才會遺失。
見[實測對照](../../../message_bus/SUBSCRIBER_CONCURRENCY_VALIDATION.md#sparse-trace)。

Both processes keep bounded traces and write them during shutdown. The reader joins its
pump before reading callback data. Its earlier Bus snapshot can precede late deliveries.
The summary includes warm-up in counts only. A callback gap includes time between
publications and any missing samples. It does not measure worker suspension directly.
If a process cannot finish shutdown, keep the original error and any partial files.

## Reading the CSV / 讀值

`wall_ms` 包含檔案同步、接收端每 10 ms 的進度檢查及收集統計。
`span_ms` 從第一筆送出前的時間戳到最後一筆 callback 入口，用於計算
`samples × 1000 / span_ms`。分位數為同一台機器的 steady clock 差值，
nearest rank，單位 µs，含傳送、排程、接收及複製。暖身、登記與收尾另計。
`lost` 在 Reader overload 列、`collisions` 在 Writer close 列填入整次累計，
其餘列的 0 是未填欄位。每列 RSS／工作集與 FD／Handle 為程序當下值，非尖峰。
`settled` 是退訂後 500 ms、pump 尚在執行的快照。`cpu_ms` 包含該程序所有執行緒，
Windows 短窗會受計時粒度影響，0 不代表沒有工作。

### Separate instrumentation / 獨立探針

The extra counters in profile rows came from a disposable copy, never the timed
App. To reproduce, copy the two runtime translation units from
[`src/runtime`](../../src/runtime) into a separate copy of this fixture and add
`target_sources(context_scale PRIVATE context.cpp context_parallel.cpp)`.
Use shared inline atomic counters in the Plugin, take differences across each
reader window and stop both roles after the sparse phase. Check its 1,000
deliveries and normal shutdown separately. Do not apply the full-run assertions
to this shortened profile.

| Counter | Measurement points |
| --- | --- |
| wait_returns | Count returns from `runtime_->wait(Deadline::max())`, including timeouts. This is not an OS wakeup count. |
| rounds / coordinator_ms | Count and time each serial `pump_batch()` including dispatch. In parallel measure registry work from the retired list declaration to the point before control work. Exclude Worker time. |
| scans | Add serial `pending.size()` before freezing sources. In parallel increment on entry to the uncaptured batch branch. One subscription per Topic here. |
| worker_turns | Count parallel Topic turns including continuations. |

Counters can straddle a window boundary. The probe adds atomic operations and
measures different work on the two paths. Use it to explain work volume, not
to calculate a speedup. See [results and limitations](../../CONTEXT_CAPACITY_VALIDATION.md#stage-4).

## Demand and retirement / 按需配置與回收

Run the separate probe on a clean, relocated Release App built above.
Use a short, new output directory on the native filesystem. On Windows use
the executable with its `.exe` suffix. The runner copies the App, writes
test-only settings there and isolates the journal through HOME or TEMP.
It selects an available UI port and rejects startup failures. Run one case
at a time with no competing builds for timing comparisons.

```sh
python3 -B src/vinc/module_system/tests/context_scale/demand.py <moved>/ScaleApp/ScaleApp <output>
```

| Case | Contract |
| --- | --- |
| Eager × 142 | Calibrate the shared budget from the live catalog with eight 1,024-byte slots per Publisher. |
| Lazy × 142 | Use the same capacity, reader order and traffic to compare first delivery and steady pushes. |
| Lazy × 4,000 | Apply the calibrated budget, activate 142 and require an additional subscription to fail with Bus ResourceExhausted / Subscribe. Repeat after confirmed close. |

每組使用一個中央、獨立發布及接收程序。讀者逐筆以 `NewOnly` 訂閱，量測註冊開始到第一次
callback 的時間。發布者為了量測首筆而短暫輪查需求並讓出執行緒，這會產生 CPU 成本。
讀者用 `pumpOnce()` 與 `waitForWork()`。每輪接著發送 4 × 142 筆，核對來源、序號、
Topic 計數、內容、schema、發布統計與遺失。每組兩輪共 1,420 筆，最後確認全部關閉。

- `scaleWriter.csv` and `scaleReader.csv` use the existing columns. `coldN` measures
  subscription to first callback. `pushN` measures individual steady sends and
  `deliveryN` measures pre-push timestamp to callback, all in microseconds.
  The wall time of `pushN` includes preparing samples and recording timings.
  No periodic sleep sets the send rate. File barriers are outside sample timing.
- `central.csv` records full catalog counts, active Bus bytes (including one
  eight-byte counter per active Topic here), page count and additional resource
  reservations. The runner follows the current App journal and checks its
  permanent owner marker. It opens live names read-only, verifies retirement
  and requires an empty journal after all Hosts exit, including notifications.
  No other registration changes during these observations. CPU is cumulative,
  including the diagnostic scans. Windows reports working set and handles,
  Linux reports RSS and FDs. macOS needs separate central process measurements.
- 量測期間核對同一個 App 的世代與所有權，結束時確認記憶體與通知登記全部退役。
  見 [App 復原驗收](../../INSTANCE_JOURNAL_VALIDATION.md#stage-3)。
- 登記仍會用到程序記憶體。共享物件的邏輯大小、程序常駐量與物件數各自解讀。
  詳見[第六階段結果](../../../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6)。
