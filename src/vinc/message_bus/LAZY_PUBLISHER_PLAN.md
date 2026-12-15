# Lazy Publisher acceptance / 按需配置驗收

[Publisher contract / 發布契約](LAZY_PUBLISHER.md) ·
[Recorder contract / 錄製契約](../bag/README.md#lazy-recording) ·
[Validation / 驗收紀錄](LAZY_PUBLISHER_VALIDATION.md)

六階段已執行。Windows 的原始回歸有失敗，隔離驗證與原設定重測分開記錄。
macOS 原生驗收及待追查問題見 [TODO](../../../TODO.md)。

| Stage | Scope and evidence / 驗收範圍 |
| --- | --- |
| 1 | [Eager baseline](LAZY_PUBLISHER_VALIDATION.md) · 既有配置、資源所有權與失敗回滾 |
| 2 | [Subscriber demand](LAZY_PUBLISHER_VALIDATION.md#stage-2) · 訂閱需求與查詢 |
| 3 | [Lazy lifecycle](LAZY_PUBLISHER_VALIDATION.md#stage-3) · 首次啟用、退役、借用與交接 |
| 4 | [Recorder](LAZY_PUBLISHER_VALIDATION.md#stage-4) · 指定錄製、全錄、資源受限與補訂 |
| 5 | [Clients](LAZY_PUBLISHER_VALIDATION.md#stage-5) · UI、Python、SDK 與範例 |
| 6 | [Scale and regression](LAZY_PUBLISHER_VALIDATION.md#stage-6) · 4,000 個真實 Topic、142 個啟用、兩輪退訂回收、成本及完整測試 |

<a id="recorder"></a>

Recorder uses the [ordinary Context scheduler](../module_system/CONTEXT_CAPACITY.md).
Rebuild the Host, Plugins, Python extension and SDK consumers together.
