# Context capacity / 大量訂閱驗收索引

[交付契約](CONTEXT_CAPACITY.md) · [Windows／WSL 整合結果](CONTEXT_CAPACITY_VALIDATION.md#stage-4) · [原生 Mac 待驗](../../../TODO.md)

登記與平行排程在 Plugin entry 26 一併交付。現行版本見[相容性說明](../message_bus/README.md)。舊版限制的
[重現紀錄](CONTEXT_CAPACITY_VALIDATION.md#stage-1)、
[typed／image 登記](CONTEXT_CAPACITY_VALIDATION.md#stage-2)及
[FIFO 與交接驗證](CONTEXT_CAPACITY_VALIDATION.md#stage-3)分開保存。

<a id="acceptance"></a>

## Native macOS handoff / 原生 Mac 交接

使用同一份原始碼重建中央、Host、Plugins 與 Python 擴充。記錄硬體、系統、
工具鏈、組態、FD 上限和測試結果，勿沿用舊排程器的驗收數字。

1. Debug 和 Release 依[整合報告](CONTEXT_CAPACITY_VALIDATION.md#stage-4)
   跑 Context、排程、平行收尾、Bus 和 SDK。記錄實際測試數，POSIX 案例依平台而異。
   檢查同名／異名重訂、停止與異常退出，資源不足時保留既有通訊，回收後可重試。
2. 安裝至空目錄，用搬移後的 SDK 與 App 驗證 C++／Python，依
   [跨程序負載說明](tests/context_scale/README.md)重跑 256、1,024、4,000。
   請核對原生時鐘、FD 取樣及實際達成規模。若受 OS 限額影響，記錄第一個錯誤。
3. 分開保留 0／2 Worker 的閒置、10 個活躍來源、全部發布與熱點過載數據。
   報告延遲、吞吐、覆寫、碰撞、低頻進度、CPU、排程、記憶體與 FD 回落。
   記錄兩端關閉及中央回收結果，不將一次重跑成功當成先前失敗已修復。

指定錄製、全錄與 SQLite 讀回另見 [Recorder 第四階段驗收](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-4)。
