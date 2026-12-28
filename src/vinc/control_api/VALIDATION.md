# Control API 1.0 驗收紀錄

2026-12-27 至 28，基準 `8ee36dd`，驗收對象為 `feat/control-api` 工作樹。範圍依[交付契約](DELIVERY.md)。
[操作方法](README.md#methods)和[重現指令](tests/README.md)分別維護。以下保留首輪、修復後複驗與限制。

## 結論

- 已在 Windows 和 WSL 驗證獨立管理工具連入執行中的 App，涵蓋 18 個方法。無須讀取 Shell 輸出或業務內容。一般 App 預設沒有管理端點。
- 四組主要 CTest 套件都取得各項通過紀錄。Windows Debug／Release 各 254 項，WSL Debug 265 項、Release 273 項。只有 WSL Release 是一次完整通過。下表分開列出首輪與複驗。
- 4,360 個 Lazy Publisher 的目錄查詢未增加業務訂閱或配置。Control Host 重啟後仍可找回中央的操作結果。
- 原版[同名啟動容量問題](#rejected-starts)及後續回歸另有紀錄。Windows 首輪受測試環境及共用連接埠影響。後續 [Control API 1.1 macOS 驗收](../sdk/MACOS_ENTRY34_VALIDATION.md#control)另含 1.0 與 1.1 交叉連線、AF_UNIX 邊界及四組成本。
- 本輪依受信任本機契約驗收。未驗證登入、分權或遠端管理。Ready 不能判定業務資料是否到達。

## 環境與執行範圍

| 平台 | 環境 |
| --- | --- |
| Windows x64 | Windows 11 Pro 10.0.26300，Ryzen 7 5700X3D，8 核 16 緒，32 GiB。MSVC 19.51.36257、MSVC STL 14.51.36231、SDK 10.0.26100、CMake 4.3.2、Ninja 1.13.2、Python 3.13.12、Node 24.19.0。 |
| WSL2 x86_64 | 同一台主機，Ubuntu 24.04.5、6.18.58.1-microsoft-standard-WSL2、16 GiB、glibc 2.39、GCC／libstdc++ 13.3.0、CMake 3.28.3、CPython 3.12.3、Node 24.22.2、FD 軟上限 32,768。 |

使用獨立的 Ninja 建置樹。Windows 在 x64 VS 開發環境設定 UTF-8，Debug 使用 `/Z7` 避免高併行下的 PDB 寫入失敗。
WSL Release 完整回歸在隔離來源的 App 設定啟用 System Python，其餘主測試用預設設定。
兩端先建置再跑 CTest。不同組態包含的選配測試數不同。

```sh
cmake -S src -B BUILD -G Ninja -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DCMAKE_BUILD_TYPE=Release
cmake --build BUILD
ctest --test-dir BUILD -C Release --output-on-failure
ctest --test-dir BUILD -C Release --output-on-failure -R '^(module\.(management|command_reply)|control_api\..*|app\.control.*|message_bus\.(topic_queries|lazy|network))$'
```

切換 Debug 時使用另一個 BUILD 並同時改組態。上列最後一行僅重跑 11 項相關測試。
完整執行期間有修正測試替身及補強斷言，只有受影響的項目另行重建及複測。

| 平台 | 首輪與分組測試 | 後續證據 |
| --- | --- | --- |
| Windows Debug | 全套 238/254，898.84 秒 | 修復組 9/11，後續 SDK 及 Common 8/8（1,855.76 秒），含 installed_application 390.26 秒及 external_consumer 717.91 秒。16 個初次失敗項均取得複測通過證據。另跑相關 11/11（39.67 秒）。 |
| Windows Release | 分開跑耗時的 6 個 SDK 案。其餘 247/248，431.83 秒，只有 `ui.shell` 失敗 | SDK 6/6（1,813.45 秒），含 installed_application 424.54 秒及 external_consumer 716.40 秒。原埠複測 ui.shell 通過。 |
| WSL Debug | 263/265，1,617.77 秒 | 更新 Ready 替身後，兩個失敗項目連同相關 11 項合計 13/13，46.22 秒。 |
| WSL Release | 完整 273/273，1,301.39 秒 | 含 Python、搬移 SDK、Control 整合、Shell、Recorder、UI 與 Network。 |

### 首輪異常與處理

1. `module.process` 使用的 `silent_helper` 仍傳舊版 Ready，導致等待條件錯誤。改用正式 `encode_ready` 後，Windows Debug 的該案與 WSL Debug 的 `module.process`、`app.process` 通過。
2. Windows Debug 首次啟動 CTest 的環境缺少 `rc.exe`／`mt.exe`，11 個巢狀 CMake 測試失敗。改在 VS 開發環境執行，
   `common.runtime_policy`、`sdk.app_selection`、`sdk.license_deployment` 恢復。兩個 Common 案另需隔離初次配置失敗形成的殘缺快取。
   `sdk.configuration` 首輪超過 60 秒，原期限複測 33.06 秒通過。
3. 同輪另見 `shell.faults` 的短等待斷言、`app.process` 啟動分類及 `app.message_bus` 命令逾時（結果未知）。複跑分別為 0.85、16.19、13.80 秒通過。原始輸出不足以判定三案同因，未放寬斷言或 timeout。
4. Windows Release `ui.shell` 找不到 `UI running=1 port=`，預設 31411 已由其他 App 使用。保留原程序。隔離副本只改 `ui.port=0`，用原腳本及原判準，Debug、Release 分別在 8166、8150 通過。待預設埠自然釋出後，從原 Release 的 `intermediate/vinc/ui-tests` 重跑 CTest `^ui[.]shell$`，0.55 秒通過，回報 `UI running=1 port=31411 configured_port=31411 enabled=1`。
5. Windows 早期獨立 SDK Release 的 `sdk.installed_application` 在建置階段超過 180 秒，續建時部署一項即耗 247.159 秒。見 [SDK](../sdk/README.md#validation-and-limits--驗證方式與限制)。後續按原期限複驗，另做獨立部署測試。多個建置與 CTest 同機執行，請勿將耗時直接視為單機空載成本。
6. Windows Python 獨立 Debug 子集 11/12，含 8 個 Module Python 測試與 `rpc.python`。同樣受預設 UI 埠影響的 `examples.user_module` 在隔離副本改用動態埠後，8 次啟動通過。未加跑 Windows Release 的 WinRT 環境組合。

## 功能驗收

| 編號 | 觀察與界線 |
| --- | --- |
| C01、C02 | `app.control_api`、`app.control_lifecycle` 驗證 CLI 不暗存設定、Param 持久啟用、停用、兩個 App 分離、重啟及舊目標拒絕。啟動操作取得非終態後只中止 Control Host，重新探索時端點和 MID 已變，中央 ID 和原操作仍可查。無法指定程序被終止瞬間的排程順序。 |
| C03 | `control_api.endpoint`、`control_api.ownership`、`control_api.client` 和實際連線驗證拆包、格式、角色及回覆配對。16 個客戶端合計 120 筆請求，Windows Debug／Release 分別 88／87 筆 Busy，WSL 各 88 筆。第 17 個客戶端被拒。半行逾時局限於該連線。Busy 數量受排程影響。 |
| C04、C05 | `module.command_reply`、兩種 RunMode、Shell／Tcl 及實際 Control。未列出的命令仍可用。WSL Release 另載入 Python Module，缺少必須的實例名時回報啟動錯誤，帶名後可讀取範圍上限 500、取得巢狀資料及十進位的 UINT64_MAX。驗證空物件與無資料不同、回傳碼 -9 保留 busy 原因。循環結構不能編碼，回覆為結果未知，其後的 status 與 stop 成功。 |
| C06 | 兩個連線共用操作 ID 只發布一次。異內容遭拒。單元測試將中央操作表填至 256 筆，確認新操作遭拒、保留結果仍可讀，受控推進到期後回報未知。此表與 Manager 的 Module 紀錄分開。 |
| C07、C08 | `app.control_replies` 驗證短命 Manual、阻塞停止、遲回、超長結果與冒用管理角色。已送出的超時操作維持未知，遲回不覆寫、不自動重送。WSL 首輪只接受中央終止旗標，但 Host watchdog 也可能先以 73 退出。改為核對該 MID 的退出證據和兩種合法終止來源，複測通過。 |
| C09、C10 | `message_bus.topic_queries` 在真實 Bus worker 逐頁掃描 4,360 個 Lazy Publisher，兩輪需求為 0 → 14 → 0 → 14 → 0。各階段核對 15 個精確名稱與配置紀錄，包含未被訂閱的對照。另驗 257 個純訂閱條目、空頁續查、多發布、專線及端點分頁。與 `message_bus.lazy`、`message_bus.network` 的換代及遠端測試一起判讀。大量目錄測在 Bus 層，沒有透過 JSON 讀取 4,360 份正文。 |
| C11 | `module.management` 核對 12 種型別、負零、同 ID 衝突、版本和錯誤。實際 App 驗證查詢、提交、重啟提示、保存和重啟。以暫存檔路徑上的同名目錄製造儲存失敗，已提交的即時值仍在，原檔保持不變。 |
| C12 | 啟動腳本成功、失敗、取消及後續 `srun`。後續腳本不覆寫原啟動結果。 |
| C13 | 見下方交叉載入、SDK 和 CLI 的獨立測試。未另啟用選配的 `sdk.installed_python` 或 `sdk.multi_app`。 |
| C14 | 四組短測和 600 次連線循環見[成本及限制](#cost)。建置時間沒有同負載、同順序的乾淨 A/B，不能推斷編譯增幅。 |

### 混版與獨立部署

- Windows 舊版 Plugin entry 32 與新版 33 各自同版通過。兩組交叉載入均在 Ready 前以 `IncompatiblePlugin` 拒絕（52、LoadPlugin 48）。Python bootstrap 16 與 17 雙向混用均於 Bootstrap 31 被拒（30）。同版對照到達刻意缺少報告的下一步（47）。混版驗證不代表任意工具鏈 ABI 相容。
- WSL 兩組態 `sdk.installed_application` 通過。Windows 另以搬移的 Release SDK 建立 875 檔 App，隱藏 SDK 和 consumer 後，僅用安裝版管理套件和傳輸庫核對 PID、System 目錄、參數預設值、啟動 AppSender、loan、停止、關機及公告清理。另驗 `sdk.system_apps`。Windows Python Module 註冊有一項符號連結建立因 WinError 1314 無法驗證，WSL 13/13。
- 管理套件單元測試 Windows 3.13.12、WSL 3.12.3 各 22/22。Windows 另從搬移後的 SDK 離線建置 `vinc_control-1.0.0-py3-none-win_amd64.whl`（110,109 B）。只將安裝目錄提供給 Python，關閉 site 與 DLL 覆寫，`test_client.py --installed` 22/22，`app_control.py --installed` 再驗 18 個方法及兩代 App。較早的 WSL wheel 與 Windows 3.14.4 對照跑的是當時 18 項。
- Windows 另驗證傳輸 DLL 的短讀、期限和 EOF。Windows 和 WSL 的 CLI 皆跑過 list、start、describe、status、失敗命令、stop，失敗命令結束碼為 1。首次 WSL 對照使用缺少退出 MID 的舊 App，更新後複驗通過。

<a id="rejected-starts"></a>

### 同名啟動與 Manager 容量

WSL Release，啟用 Control 的標準 App，UI、Recorder、Control 加一個 `userExampleModule --name controlDemo --topic control/frames` 共四筆。
連續另外送 252 次相同名稱的 `module.start`，每次給不同的操作 ID 並等終態。全部為 `module_name_exists`。
`app.info` 顯示 4 個運行中、共 256 筆，含 252 筆無名稱的 Failed 紀錄。改用新名稱和其他 Topic 仍遭
`-32011 capacity_exceeded` 拒絕，原因是 ModuleSystem domain 3、code 9、operation 5。原 MID 仍可執行 status 並正常收尾。

同一工作重連應查原操作，確定同名衝突時停止重試。操作表到期不會釋放 Manager 的紀錄。
以上為修復前原始紀錄。後續已分離啟動結果及歷史快照，見[跨入口複驗](../module_system/MODULE_LIFECYCLE_VALIDATION.md)。

<a id="cost"></a>

## 成本及限制

同一主機、Release、相同預設範例，四組依序執行。Windows 使用主測試樹的 App，WSL 另建關閉 Python 的對照 App。
[原始短測](COST.jsonl)的 `acceptance` 組使用 `control_cost.py --seconds 5 --samples 200`。
`preliminary` 是早期兩秒探測，WSL 當時尚未更新退出診斷，不與正式組合併。每組先預熱 10 筆。
CPU 在五秒觀察窗內計算，100% 表示一顆邏輯核心。查詢組用一條連線連續取得 App 資訊、Module 清單及單一 Topic 統計，未加等待。
取樣時仍有 SDK 回歸工作，數據只描述該次觀察。

| 平台／模式 | 啟動／停止 ms | 中央／Control CPU % | 中央／Control Handle 或 FD | 命令 p50／p99 µs | push 加 last p50／p99 µs |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows 原版 | 475.17／212.91 | 1.87／— | 216／— | 192／345 | 414／656 |
| Windows 關閉 | 475.28／213.41 | 2.19／— | 216／— | 205／312 | 438／730 |
| Windows 啟用閒置 | 635.14／199.34 | 0.94／0.00 | 234／149 | 223／408 | 481／657 |
| Windows 連續查詢 | 635.12／221.04 | 8.75／7.50 | 234／158 | 232／349 | 502／806 |
| WSL 原版 | 121.17／113.75 | 2.80／— | 48／— | 301／480 | 643／870 |
| WSL 關閉 | 121.11／113.74 | 2.80／— | 48／— | 290／423 | 628／875 |
| WSL 啟用閒置 | 151.03／113.68 | 2.40／0.00 | 54／15 | 283／432 | 609／834 |
| WSL 連續查詢 | 181.47／113.81 | 68.79／42.99 | 54／16 | 316／498 | 671／903 |

四組均核對每筆序號。單命令為 Tcl 呼叫 Publisher stats。最後一欄包含兩個跨程序命令、格式化及取值。
三查詢一輪的 p50／p99 為 Windows 2.902／45.041 ms（共 1,497 次請求）、WSL 1.779／2.277 ms（8,673 次）。
迴圈一直跑到量測收尾，兩平台請求速率不同。不能從這一輪推導等量查詢的 CPU 差異。
Windows 兩次短測的管理端 p99 都超過 38 ms，尚未分離 OS 排程、傳輸及處理時間。一般面板應按需求查詢，避免無間隔輪詢。

### Windows 管理查詢補查

只替換隔離部署中 Control Plugin 的 `service.cpp`，變更 `pump_interval`。每組暖身 10 輪後以同一連線跑 500 輪。
每輪依序呼叫 `control.discover`、`app.info`、`module.list`、`topic.stats`，所以不可直接對照前面三查詢的總時間。

| 間隔 ms | discover p50／p99 ms | 四查詢合計 p50／p99 ms |
| --- | ---: | ---: |
| 25 原版 | 0.865／23.488 | 3.619／32.541 |
| 5 | 0.922／23.949 | 3.869／42.879 |
| 50 | 4.896／29.959 | 22.068／72.271 |
| 25 回原版 | 4.826／30.407 | 19.797／74.085 |

`control.discover` 直接在 Host 讀快取即可回應，仍出現長尾。降至 5 ms 後仍可觀察到超過 20 ms 的等待。
原版前後結果也大幅變動，沒有證據支持只調小輪詢間隔。保留正式值，後續應固定主機負載及請求率，再量測客戶端傳輸、OSAL 等待和派送。

### 獨立的 callback 量測

額外使用同版本、同編譯和連結選項的 `messageBusExample` 副本。只替換隔離部署中的 Plugin。
Subscriber callback 入口先取 `vinc::osal::monotonic_nanoseconds()`，減去 `message->get_message_monotonic_timestamp()`，
再列印序號和時間差。其餘載荷及 Tcl 流程同上，觀察窗一秒。剔除 10 筆預熱後依序號核對 1 到 200，
八組各收齊 200 筆且沒有重複。此區間從 Publisher 設定時間戳到 callback 入口，包含接收端排程和資料複製。

| 平台 | 原版 | 關閉 | 啟用閒置 | 連續查詢 |
| --- | ---: | ---: | ---: | ---: |
| Windows p50／p99 µs | 22.50／82.80 | 21.20／64.00 | 21.50／53.00 | 24.20／98.00 |
| WSL p50／p99 µs | 46.87／88.51 | 47.97／105.80 | 49.11／80.19 | 38.75／65.61 |

查詢組同期 Windows 360、WSL 1,920 次請求。每組只有 200 筆，p99 對個別樣本敏感，未設定效能保證。

### 體積、建置及回收

- 以部署清單量測，兩端皆由 875 檔變為 876 檔。Windows 14,683,171 → 15,534,496 B（+851,325 B），中央 +237,568 B。
  WSL 23,181,626 → 25,366,795 B（+2,185,169 B），中央 +482,760 B。未啟用也包含 Control Plugin。啟用閒置時額外的 Control 程序 Windows 工作集約 12.0 MiB、WSL RSS 約 6.6 MiB。
- Ninja 記錄的原版／新版連結完成時間約為 Windows 207／299 秒、WSL 394／191 秒。後續另有增量重建。
  期間有其他建置、Windows 兩次測試選項不同，不能以此估算單獨新增 Control 的編譯成本。
- 另以同一監看連線檢查中央 ID 和 Control MID，反覆新建 600 個客戶端、握手、取 App 資訊、讀取 `vinc.control_enabled` 再關閉。
  每 100 次等 300 ms 取樣，Windows 六次中央／Control Handle 皆為 199／158，首末工作集差 +8,192／+4,096 B。
  WSL 六次 FD 皆為 37／16，RSS 維持 10,448,896／7,032,832 B。該組沒有另外啟動收發範例，故基數與四組短測不同。
  本次未觀察到每次連線持續增加資源的現象。長時間負載仍需獨立量測。
