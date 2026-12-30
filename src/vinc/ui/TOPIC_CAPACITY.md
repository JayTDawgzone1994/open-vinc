# Topic browsing and shared-memory budget / Topic 瀏覽與共享記憶體預算

## What the App controls / App 可調整的限制

| Setting | Meaning / 用途 |
| --- | --- |
| `vinc.message_bus_max_topics` | Number of distinct Topics registered in one App. / 單一 App 登記的不同 Topic 數。 |
| `vinc.message_bus_max_shared_bytes` | Bytes admitted for active Bus counters and Publisher rings. / Bus 活躍計數區及 Publisher RingBuffer 的共享位元組預算。 |

Both default to **0**. Each zero disables only that quota. Reducing a budget
retains existing traffic. Layout, arithmetic, endpoint and OS resource checks
still apply. See [Bus accounting and cleanup](../message_bus/SHARED_BUDGET.md)
and [Param persistence](../param/README.md).

兩者預設都為 **0**，各自停用該項總額限制。調低額度不撤銷既有通訊。
共享區預算不代表程序 RAM，也不保證作業系統一定能配置。修改後需 `param save` 才會保存。

## What the UI does / UI 如何查閱

- **Topic Monitor** uses backend search and ordered pages. A page can be empty
  with more records to scan. Follow `next` until complete. Only visible and
  selected Topics need diagnostics. New Publisher samples start as Measuring.
- **Preview** looks up a Topic by its exact name. It uses an ordinary protected
  Reader and a known schema. Missing, empty, unknown and failed reads are distinct.
- **Module Graph** pages through Modules and connections on open, mode change or manual refresh.
  Partial results remain marked incomplete. Browser memory and layout cost grow
  with the graph.
- **Consistency** is per request. Restart a scan after changing filters or service
  generation. A refresh finds additions before the cursor. A stable registry can
  be traversed without omissions or duplicates.

UI 沒有獨立的 Topic 總數參數。搜尋涵蓋尚未載入的資料，空頁仍可能有下一頁。
預覽可跨頁保留選取，閒置後釋放 Reader。換頁、隱藏或關閉時不採用過期回覆。
Graph 只在開啟、切換顯示模式與手動刷新時載入，分頁期間的變動可能需要再次刷新。
單筆工作、等待及回覆大小仍有界限，無法查詢時要顯示錯誤。

Deploy the server and official plugins together. See [HTTP versions and query
lifecycle](README.md#paged-browsing), [Bus wire format](../message_bus/DESIGN.md#topic-query-protocol),
[capacity validation](TOPIC_CAPACITY_VALIDATION.md#stage-4) and
[batch diagnostics validation](TOPIC_CAPACITY_VALIDATION.md#batch-integration).

伺服器和官方 Plugin 必須一起更新。驗證報告保留原始失敗、重測結果及平台限制。
