# Module 生命週期驗收 · 2026-12-28

適用於本輪 [Manager 契約](MODULE_LIFECYCLE.md)及[五階段驗收](MODULE_LIFECYCLE_PLAN.md)。基準為 `feat/control-api` 工作樹，包含當時尚未提交的 Control API。單獨取出 Git HEAD 不含這些變更。

## 結論

Windows 和 WSL 各自啟動真實 App，開啟 Control，三個 System Module 加一個 `controlDemo`。透過獨立操作 ID 連續送出 252 次同名啟動，兩邊都取得 252 次 `module_name_exists`。當時 `app.info` 回報 4 個 Running、256 筆紀錄。接著以新名稱 `different` 和 Topic `other/frames` 啟動，兩邊都取得 MID 257 和 Ready。原 MID 的 `status` 指令仍成功，App 正常退出。原版在這裡回報容量不足，見[原始 Control 證據](../control_api/VALIDATION.md#rejected-starts)。

另一組測試透過 Manager 逐一啟動 **260 個原生 Host**。同時確認 260 筆 Running 皆有 PID，逐一按 MID 傳送命令並核對 260 筆回覆，關閉後確認活躍清單為空。這個規模用來跨過原本的 256 筆界線，不能推算任意機器的安全承載量。

## 測試範圍

| 項目 | Windows x64 | Ubuntu 24.04 x86_64，WSL2 |
| --- | --- | --- |
| 舊版受控重現 | 3 項皆抓到原問題 | 3 項皆抓到原問題 |
| Debug 指定 CTest | 23/23 | 23/23 |
| Release 指定 CTest | 35/35 | 140/140 |
| Release 搬移 SDK consumer 與 App | 2/2 | 2/2 |
| Chrome 工作區 | 12/12 | 未另跑 |
| 真實同名拒絕後新啟動、260 個並行 Host | 通過 | 通過 |
| 10,000 次受控配置失敗 | 通過 | 通過 |

Windows 11 build 26300、Ryzen 7 5700X3D、MSVC 19.51.36257.0、MSVC STL 145 更新 202604、Windows SDK 10.0.26100.0、CMake 4.3.2、Python 3.13.12、Node 24.19。Debug 建置使用 `/Z7` 產生物件內偵錯資訊。WSL2 使用同一主機，核心 6.18.58.1、GCC 13.3.0、libstdc++ 20240904、CMake 3.28.3、Python 3.12.3、Node 24.22.2、FD 軟上限 32768。兩邊使用 Ninja 與專案相依版本。

這些是範圍回歸。Debug 聚焦 Manager、控制排程、OSAL、輸出、Log、Shell。Release 另含 Context、Control API 用戶端與實際 App、UI。WSL 擴大到 OSAL、Module、Log、Shell、UI 等測試群。當輪未跑完整專案 CTest、原生 Linux 或 macOS。後續 [macOS 原生驗收](../sdk/MACOS_ENTRY34_VALIDATION.md#lifecycle)記錄兩組態的同名拒絕、歷史淘汰、260 個 Host 以及回收證據。

## 可重複的檢查

使用測試組態建置 `module_manager_fault_tests` 與相依 Host、Plugin，執行下列 CTest 篩選。SDK 驗收另需 `VINC_INSTALL_SDK=ON` 且完整建置 SDK 產物。Windows 在對應的 Developer Command Prompt 指定正確組態。

```sh
ctest --test-dir <build> -C Release -R "^module\.lifecycle_" --output-on-failure
ctest --test-dir <build> -C Release -R "^sdk\.installed_(consumer|application)$" --output-on-failure
```

[測試入口](tests/manager_fault_tests.cpp)可另外以兩種模式執行。到建置樹的 `framework/module_system/tests`，以同一組態的 helper 動態庫作為第一個參數。Windows 使用 `module_process_helper.dll`，Linux 使用 `libmodule_process_helper.so`。macOS 依實際 target 輸出路徑傳入。

```sh
./module_manager_fault_tests ./libmodule_process_helper.so churn
./module_manager_fault_tests ./libmodule_process_helper.so scale
```

- `name_exit` 在取得核名請求後結束 Host，確認退出。舊版仍嘗試派送核名，測試在危險存取前攔截。修正後回 `ProcessExited`、保有退出證據、名稱可以再用。
- `replacement` 舊版讓同名新實例蓋掉舊 MID。修正後可查兩代、按名稱找到最新一代。停止舊 MID 不影響新實例，已受理的停止仍可在 forget 後取得原退出證據。
- `history` 保持四個原生 Module 運作，逐次核對拒絕及回收。舊版在 252 次後的新名稱回 `ModuleSystem / CapacityExceeded / Start`。修正後再跑至 260 次拒絕，最早歷史已淘汰，先前取得的啟動回執仍回原本的 `NameExists`。
- `churn` 保留四個真實 Module，每批 20 次，在啟動資源預留後、建立程序前注入配置失敗。10,000 次均驗證 `ResourceExhausted`，每千次取樣都是 4 個活躍及 256 筆歷史，新啟動和原 Module 指令仍成功。這項測試沒有建立一萬個程序。
- `scale` 需有足夠程序、FD、Handle 及記憶體。失敗時保留第一個錯誤、MID、原生診斷和當時資源數。管理端另有獨立的操作表上限，這項測試直接使用 Manager。

## 成本與觀察限制

Release，260 個 Host，逐筆同步命令，以 260 個樣本排序。父程序每約 200 ms 取樣，資源欄只列父程序觀測到的最高值，不含子程序，也不能由此證明沒有資源洩漏。

| 情境 | 命令 p50 | 命令 p99 | Handle 或 FD | 工作集或 RSS |
| --- | ---: | ---: | ---: | ---: |
| Windows，同時有其他建置及測試 | 2.411 ms | 78.560 ms | 2,996 | 18,956,288 B |
| Windows，本輪建置結束後單獨複測 | 1.345 ms | 1.781 ms | 2,995 | 19,451,904 B |
| WSL2 | 0.860 ms | 1.370 ms | 1,573 | 14,266,368 B |

兩次 Windows 執行的負載環境不同，不能只由差距判定延遲根因。沒有同規模的舊版基準，舊版無法啟動第 257 個 Host。`churn` 注入段耗時 Windows 22.382 秒、WSL 6.685 秒。兩邊分別觀測到最高 323 個 Handle、99 個 FD。

## 驗收中另外抓到的問題

- Windows 最初在第 5,000 筆注入後短暫看到 261 筆和 4 個活躍。終態曾先於索引移交對外可見。改成同一個臨界區提交，再次執行每千次皆為 260 筆。
- Windows 首輪 `app.control_replies` 在舊頁面 MID 4–12 後讀到新 MID 13。修正游標上界後通過。頁面仍可看見狀態變化。
- Windows `log.unit` 一度因檔案檢查追蹤 AF_UNIX 端點而失敗。修正端點檢查後原測試通過。舊版強制終止核名案例另有 Log 收尾 10054，不能據此推斷最後一筆已送達，[原追蹤](../log/README.md#待處理事項)保留。

<a id="sdk"></a>

## SDK 增量建置與搬移

Windows 首次只建了部分目標，安裝缺少 `vinc_concurrency_python_runtime.lib`。補建 SDK 所需靜態庫及生成工具後兩項通過。WSL 首輪在搬移後發現 `config.hpp` 與套件雜湊不符，與[之前的增量建置問題](CONTEXT_CAPACITY_VALIDATION.md#stage-4)一致。

[SDK 配置](../sdk/cmake/InstallSdk.cmake)現追蹤標頭變化。兩邊均確認 Ninja 的 CMake 重新生成相依包含該檔案。Windows、WSL 皆通過安裝、搬移、獨立客戶端與 App 驗收。另在 WSL 拋棄式來源副本僅追加註解，執行 `cmake --build <build> --target vinc_common`，確認自動重新配置，套件與 profile 的 SHA-256 由 `c3140428…` 變成 `994bc5fd…`。再跑 `sdk.installed_consumer` 通過，包含刻意替換標頭後應拒絕載入的反例。此次單目標只驗證相依觸發。實際變更布局時，仍須重建所有使用者再安裝至新目錄。
