# Module 生命週期的五階段交付與驗收

以下順序可用於新平台驗收或後續重構。行為以[交付契約](MODULE_LIFECYCLE.md)為準，實測範圍見[驗收紀錄](MODULE_LIFECYCLE_VALIDATION.md)。

1. **先固定重現方式。** 以 `module.lifecycle_name_exit`、`module.lifecycle_replacement`、`module.lifecycle_history` 分別檢查核名時退出、同名替換及 4 個運行加 252 次拒絕後的新啟動。確定舊版能抓到原始問題。
2. **拆分資料所有權。** 活躍紀錄、每代啟動結果、終態快照分離。驗證移交、淘汰、forget、退出證據、異常、同名重用、System Module 保護與自動重啟。
3. **解除 Manager 固定上限。** 依 MID 與名稱查找，分批監督並保留啟動背壓。確認連續啟動時，既有 Module 仍可回應。檢查命令、心跳、分頁上界及關閉。
4. **打通相依元件。** 檢查 ProcessService、PipeService、OutputHub、Control Channel、Log 等容量。驗證成長、固定模式、失敗回滾與回收，區別並行數與工作量預算。
5. **整合交付。** Shell、UI、Control API、Context、SDK 同步。Windows 與 WSL 執行回歸、重複啟停／失敗、超過 256 個並行 Module、成本與清理檢查，記錄實機與受控案例的差異。原生平台待驗項目見 [TODO](../../../TODO.md)。
