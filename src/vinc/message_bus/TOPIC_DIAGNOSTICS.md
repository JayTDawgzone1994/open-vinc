# Batched Topic diagnostics / Topic 批次診斷

## Contract / 設計契約

`Context::query_topic_diagnostics(TopicQuery, Deadline)` returns
`Result<message_bus::TopicSummaryPage>` through the existing authenticated Host
client. One call requests one page. No new privilege, worker, Param, shared
layout or message subscription is needed. Keep `query_topics` for lightweight
discovery and `inspect_topic` for details. Summary and discovery calls use
the same [visibility and paging rules](README.md#topic-browsing).

- **Central** owns ordered lookup and counter reads. Each row includes name,
  schema, subscriber count, lost and oversized totals, plus each registered
  Publisher's ID, ring epoch, published count, collisions and current wait time.
  Epoch zero marks an idle Publisher. Only consecutive observations of the
  same active ID and epoch can contribute to a rate.
  No names of owners, ring configuration or message payloads are collected.
- **UI Module** owns rate history, warning thresholds and health. A Publisher
  without a baseline still measures. Details and page data must not advance
  the same sample twice. Preview remains an independent protected read.
- **Browser** requests one visible page per refresh. An off-page selection
  may require a separate exact lookup. Obsolete responses must not overwrite
  a newer search, page or selection. Failed queries mark data unavailable.
  Unmeasured counts must not appear as measured zeroes.

中央依完整 Topic 名稱排序及過濾，傳送計數與 Publisher 身分。UI Module 負責
Hz、燈號與歷史取樣。只在選取時讀取詳細資訊。一般 Module 也能使用相同的唯讀
C++ 介面。摘要與 Graph 共用登記篩選規則，精確查詢不依賴顯示模式。

## Paging and failure / 分頁與失敗

Reuse the [Topic query contract](DESIGN.md#topic-query-protocol). A page
examines at most 128 names, returns at most 16 matches and stays within
12 KiB including its cursor. Rows are atomic for pagination. The normal
per-page work target is 4096 Publisher × Subscriber pairs (the cost of one
Publisher with the maximum reader count). A larger first matching Topic runs
alone, bounded by the existing per-Topic maxima. Preflight before reading
counters. A row that does not fit remains the first candidate of the next page.
A filtered-out name advances the scan. Empty pages may still have a continuation.

Only empty `next` means completion. Cursors bind filters and central generation.
Stable registries traverse without duplicates or gaps. Removing a previously
returned key is allowed. A fresh scan is needed for insertions behind the cursor.
Counters are independent samples. The page is not a transaction over time.
Malformed replies fail as a whole. An expired read does not tear down the Session.
The transport uses the caller's original deadline and retires late replies.

回覆最多 16 筆，不保證滿頁。單筆不拆分，額度不足的下一筆保留給下頁。
即使當頁沒有匹配，仍須依 next 續查。超過一般讀取預算的單筆獨占一頁，
不讓後續 Topic 永遠讀不到。無 Publisher 的 Topic 仍可列出。預算不是新的
App Topic 上限，也不保證固定回應時間。

## Validation and limits / 驗證與限制

The [Bus](README.md#summary-validation) and [official panel](../ui/TOPIC_CAPACITY_VALIDATION.md#batch-ui)
use the same bounded query. The [HTTP contract](../ui/README.md#paged-browsing)
covers selection, error states and rate sampling.

See the [integration report](../ui/TOPIC_CAPACITY_VALIDATION.md#batch-integration)
for SDK relocation, the 257-Topic App, controlled 4,001-entry traversal and
request counts. A full-page p50 under 50 ms is a measurement goal for the
128-Topic workload only. The query has no general latency guarantee.

Windows 與 WSL 已驗證 Debug／Release 安裝與搬移。頁面成本依發布者及讀者數量
而變，50 ms 是指定負載的目標。macOS 原生驗收見 [TODO](../../../TODO.md)。
