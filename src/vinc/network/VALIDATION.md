# VINC to VINC 驗收紀錄

2026-12-21 的 [macOS 原生驗收](#macos-discovery)涵蓋拆分群播收發端點後的版本。
以下 Windows／WSL 結果保留原始版本範圍。

2026-12-17，基準 `9f41940`，分支 `feat/vinc-to-vinc`。本輪包含本機 Bus v11、
RingBuffer v5、Plugin entry 31、網路協定 v1。兩端使用同一版來源建置，詳見[功能契約](../VINC_TO_VINC.md)。

## 測試環境

| 主機 | 建置工具 | Python |
| --- | --- | --- |
| Windows x64，10.0.26300 | MSVC 19.51.36257、MSVC STL、CMake 4.3.2、Ninja 1.13.2 | CPython 3.13.12 |
| WSL2 Ubuntu 24.04 x86-64，6.18.58.1-microsoft-standard-WSL2 | GCC 13.3、libstdc++、glibc 2.39、CMake 3.28.3、Ninja 1.11.1 | CPython 3.12.3 |

兩個系統共用一台 AMD Ryzen 7 5700X3D 主機。跨系統驗證走 WSL NAT 虛擬網卡。
本機測試使用 IPv4 loopback。沒有修改防火牆或主機的全域網路設定。

## 回歸結果

Debug 配置啟用 `BUILD_TESTING`，Release 另啟用 `VINC_INSTALL_SDK`。
下表分開記錄整套回歸與後續補驗，避免把不同時間的執行合為一次。

| 平台 | 組態 | CTest 實際記錄 |
| --- | --- | --- |
| Windows | Debug | 修正測試互斥後重跑 229/229。`sdk.external_consumer` 沿用首輪通過紀錄 |
| Windows | Release | 完整回歸 233/235，修復兩個失效的測試建置目錄後獨立重跑 2/2 通過 |
| WSL | Debug | 修正測試互斥後重跑 241/241。`sdk.external_consumer` 沿用首輪通過紀錄 |
| WSL | Release | 同次完整回歸 247/247 |

大型回歸期間另補上來源公告合併、讀取期限與超大訊息統計。
最後一版網路元件重新連結後，WSL Debug／Release 各通過 `message_bus.network`、
`network.*`、`app.system_services` 及 `app.network_service` 共 7/7。
Windows Debug 同七項通過，Release 的 `network.*` 重新連結後另跑 4/4 通過，
兩項 App 測試於重新連結後在完整回歸內通過。
Windows 與 WSL 均重新安裝 Release SDK，在新目錄以 `find_package(vinc)`
建置三個 App 與自訂訊息。各自搬移後驗證通過，包含保存手動端點、
同名不同 VID 衝突及既有連線繼續傳送。沒有用先前版本的完整回歸替代這些補驗。

## 證據範圍

| 案例 | 驗證內容 |
| --- | --- |
| `osal.socket`、`network.transport` | 同機共用群播埠、傳輸拆包與黏包、連線上限、部分幀逾時、對端不讀與其他連線的進度 |
| `network.protocol`、`network.pressure` | 版本、截斷、錯誤長度、溢位、分段順序、共享映像只計一次、快慢佇列隔離及部分傳送保護 |
| `network.reports` | 4,097 條需求的分批摘要、控制優先、更新順序與過期、取消與重連、未知型別、隱藏本機目錄游標、整批來源公告 |
| `message_bus.network` | 限定網路角色、空需求不固定 schema、遠端位址與分頁、匯入及退訂世代、不相容欄位隔離 |
| `app.network_service` | 關閉時不啟動服務、儲存與重啟、TCP 埠占用後恢復、拒絕一般啟停、Host 重啟沿用 VID、中央重啟換 VID、正常退出 |
| [三 App](tests/peers/verify.py) | 來源尚未上線先訂閱、schema 不符再更換、重複訂閱共用網路資料流、同名 Topic、兩個 Publisher、來源識別、Lazy 回收、重新訂閱、網路 Host 異常退出後恢復 |
| [Python](tests/peers/PYTHON.md) | 各自建置並搬移的兩個 App，Windows、WSL 及跨系統雙向通訊。每種組合各測純探索與手動加探索，含 9 與 77,058 bytes 正文 |

Python 在更新報表格式後，以全新安裝的 SDK 重跑 6/6 通過。12 個接收端看到的
`peer send` 統計代次與對方的 `send` 相同，`peer receive` 也對應到對方的 `receive`。
`bus_lost` 與 `bus_oversized` 均為零。非零計數用受控測試驗證，未在 Python 配置超過 128 MiB 的實體訊息。

### 首輪異常與複驗

- Windows 跑第一次 Release CTest 時未載入完整開發者環境，SDK 和編譯測試找不到 RC／MT 等工具，222/233。
  補正環境後，兩個 Common fixture 殘留 CMakeCache 卻沒有 build.ninja。重新配置這兩個測試目錄後再驗。
- Debug 以 `ctest -j3` 同時啟動三個使用相同 App 的 Shell 測試，Windows 228/230、WSL 238/240。
  `message_bus.shell` 與 `bag.shell` 被同名排他保護拒絕。三個測試共用 CTest 資源鎖後重新驗證，正式排他規則不變。
- 開發期間 WSL 的網路 Plugin 出現未解析符號，檢查後重新連結並用 `ldd -r` 驗證。
  Linux 的官方網路 Plugin 增加 `-z defs`，缺少連結相依時由 linker 提早拒絕。
- Windows 在非阻塞連線尚未完成時設定 `TCP_NODELAY`，實測 20/20 次收到 10022。
  改為確認連線成功後設定，複測 20/20 成功。重新安裝、搬移後的兩端也通過 Python 雙向收送。
- 8 條訂閱各有 32 個 Publisher 時，初始公告需 264 幀，超出 256 格控制佇列。
  改成每條需求合併變更、可寫時分批產生，受控測試逐幀核對所有來源、退場與中途取消。
- 來源端點與需求的定期查詢改用 250 ms 補查間隔作為讀取期限，同一輪最多 32 筆來源查詢共用期限。
  目錄查詢也使用可逾時的分頁 API。建立與回收端點仍遵守 Bus 的原有期限。
- 以固定單調時鐘驗證最近 580 筆完成、20 筆丟棄為 3.33%，累計 359,820 筆完成、180 筆丟棄為 0.05%。
  無樣本、全丟、資料落出時間窗、重複與截斷摘要均獨立驗證。來源超大與覆蓋計數不加入壓力丟棄率。

<a id="cost"></a>

## 成本與資料缺口

每組在來源 App 登記 4,000 個 Lazy Publisher，只有 `load/0` 和 `load/3999` 有需求。
每筆上限 1,024 bytes，64 格。發送和本機接收分屬不同程序。
關閉、啟用閒置、第二個 App 訂閱兩個 Topic，各跑三次並輪換順序。
每次先閒置兩秒，再以 10 ms 目標週期各送 300 筆，同時發送 15 次 `help --verbose`。
每輪 p99 採實際收到樣本的 nearest rank，表中取三輪 p99 的中位數。
CPU 為來源 App 各程序 CPU 時間增量合計，100% 代表一個邏輯核心。
記憶體為 working set／RSS 的總和，可能重複計入共享頁面，不含第二個 App。

初版 Windows 送端與匯入端皆完成 1,800 筆，接收 callback 卻只有 1,791 筆。
另一次重現為 591/600，兩個 Subscriber 分別回報 4 和 5 筆遭覆蓋。
固定兩格容不下短時間抵達的多筆小訊息。調整為[有界的匯入深度](README.md)後，
兩個平台各收到 5,400/5,400 本機及 1,800/1,800 跨 App 回呼，無壓力丟棄或讀者覆蓋。
這些是特定負載的結果，不保證零遺失。

有其他建置並行時，Windows 跨 App p99 中位數為 16.723 ms，WSL 為 10.245 ms。
Windows 從開始發布到匯入 Bus 的三輪 p99 約 16.7 ms，從匯入到 callback 則為 0.137–0.270 ms。
兩段百分位不可相加。當時 Windows 關閉網路的本機 p99 在 0.060–91.101 ms 間，
因此這組數據只用於確認漏收位置，不用於估算啟用成本。

### 低負載複測

最終安裝版在編譯結束後依序複測兩個平台。WSL 前幾輪仍有 Windows App 測試，未固定 CPU 核心。18 輪都正常關閉。
每平台本機 5,400/5,400、遠端 1,800/1,800。雙端各記錄完成 1,800 筆，壓力丟棄、
來源覆蓋、超大訊息及接收端 Subscriber 覆蓋皆為 0。

| 平台／網路狀態 | 發布 p99 µs | 本機回呼 p99 µs | 遠端回呼 p50／p99 ms | 發送期間 CPU | 記憶體 MiB | help p50 ms | 關閉 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows 關閉 | 45.8 | 100.2 | — | 0.51% | 61.82 | 21.42 | 199 |
| Windows 閒置 | 49.7 | 84.3 | — | 2.05% | 71.92 | 21.57 | 198 |
| Windows 遠端訂閱兩個 | 66.5 | 110.3 | 0.592／16.757 | 1.03% | 72.17 | 21.66 | 243 |
| WSL 關閉 | 38.53 | 64.28 | — | 2.33% | 43.40 | 20.24 | 164 |
| WSL 閒置 | 36.78 | 66.32 | — | 2.00% | 50.19 | 20.25 | 164 |
| WSL 遠端訂閱兩個 | 37.59 | 65.39 | 0.654／1.242 | 3.99% | 50.53 | 20.25 | 114 |

`help` 取各組 45 次中位數。Windows 的全關閉組也出現過單輪本機回呼 p99 13.332 ms。
Windows 遠端從匯入 Bus 到 callback 的 p99 中位數為 43.9 µs，較長尾端發生在此前，
尚未拆分來源排程、Socket 等待與接收端處理。這不是網路線路本身的延遲量測。
兩秒靜止期內 WSL 三組 CPU 依序為 1.0%、2.0%、3.5%。Windows 三組中位數皆為 0，
短時間取樣無法可靠分辨這個量級的差異。不可從三次量測推論啟用後一定更快或更慢。

### 網路關閉時的本機對照

另用 Windows Release 比較 v0.3.0 與本版 SDK。採用[本機 Context 測試](../module_system/tests/context_scale/README.md)
的臨時副本，將腳本和 Module 的稀疏 Topic 數一起從 10 改為 2，執行 `--topics 4000 --workers 0`。
單執行緒 pump 先接收兩個 Publisher 每隔 20 ms 各發布一筆，共 100 輪，再擴至 4,000 個
Publisher 全量發布四輪。兩版各跑六次，每組交換先後順序。下表是各輪 p99 的中位數及範圍。

| Windows 本機傳送 | v0.3.0，ms | 本版關閉網路，ms |
| --- | --- | --- |
| 稀疏，200 筆 | 0.647（0.381–0.709） | 0.494（0.300–1.004） |
| 全量，16,000 筆 | 13.351（11.506–13.902） | 12.178（9.213–16.766） |

兩版每輪稀疏及全量都收齊。刻意暫停讀取時，256 筆寫入 8 格，每輪均回報 248 筆遭覆蓋。
讀者程序的 handle 數從閒置的 108 升到全量時的 8,108，退訂後回到 108，發布端關閉後回到 107。
另一次背景仍在編譯時，本版全量 p99 為 32.671 ms，未計入上表。前三組本版全量 p99
中位數較高，後三組未重現相同趨勢。這批結果不足以判定固定的效能退化或提升。

<a id="macos-discovery"></a>

## macOS 群播探索與搬移驗收 · 2026-12-21

Apple M1 Pro，macOS 26.7.3 arm64、Apple Clang 21.0.0、libc++ 210106。
實測僅使用 `lo0` 的 `127.0.0.1`。各輪提交、完整回歸、原始失敗和工具版本見
[entry 31 驗收](../sdk/MACOS_ENTRY31_VALIDATION.md)。

在原版 `77ebb0c`，同一個 UDP Socket 綁定群組後兼送公告，Debug、Release
各 20/20 次送出失敗，回報 `SendSocket`、OSAL 16、Darwin 49（`EADDRNOTAVAIL`）。
三 App 的 West 經手動端點收到 101 和 102，僅靠探索的 North 等不到 103，
狀態為 `discovery=1 connections=0`。Release 的 Python 雙 App 純探索也找不到對端。
獨立送端或外部公告的診斷對照均未計入正式通過數。

### 修正後的契約測試

[分開收發](README.md#multicast-discovery--群播探索)後，兩組態分別通過
`network.*` 6/6 與 `osal.socket`、`message_bus.network`、`app.network_service`、
`shell.network_params` 4/4。另以單路執行 10/10，群播與故障兩案各連跑三次通過。

| 測試 | 觀察結果 |
| --- | --- |
| `network.transport` | 三個同埠接收者輪流送 1,200 bytes，每端含自己均收到，來源 IP 正確。拒絕空與 1,201 bytes 的公告。外部超長資料報未以截斷內容交付，後續合法公告可讀。暖身後 20 輪，兩組 FD 皆 3 → 3。 |
| `network.transport.tcp` | 獨立驗證雙向傳送、連線上限、拒連、重連、拆黏包、非法與截斷幀、部分讀取與阻塞寫入逾時。 |
| `network.discovery_failures` | 接收端、送端與登記失敗後仍可手動雙向 TCP。單次送出失敗可查到診斷，下一週期由真實 Service 自行送出 Beacon。接收失敗先釋放兩個 UDP Socket，既有 TCP 繼續傳輸。暖身後 10 輪，兩組 FD 皆 3 → 3。 |

故障測試只在專屬目標以關閉的端點觸發指定操作失敗，未耗盡系統 FD。編譯命令中的
`VINC_NETWORK_DISCOVERY_TESTING` 只出現在該目標的兩個單元，已安裝靜態庫無注入符號。
安裝時 `ranlib` 更新了索引時間，兩組封存庫各有 3 bytes 不同，內含七個物件逐一相同。

### 搬移後的實際通訊

兩組態各安裝並搬移 SDK，再用搬移後的套件建置下游。三 App 均通過，未注入外部公告。
North 沒有手動端點，先核對 East 的 VID、IP 與公告 TCP 埠，再確認收到 103。
另通過兩個 Publisher、同名 Topic、退訂、Lazy 退場、Host 重啟重建需求及同名衝突。
另測斷線後雙端保留各自的累計數與世代，同址新 VID 重新連線後更換世代。

被動觀察器第一次誤要求跨 Host 重啟保留 UDP 來源埠，兩個組態都在三 App 通過後觸發此額外斷言。
改為逐代核對實際候選端點。West 重啟前後，Debug 的 UDP 來源埠為 51802、61637，
公告 TCP 埠維持 54195。Release 的 UDP 來源埠為 65212、52425，TCP 埠維持 54427。

[Python 雙 App](tests/peers/PYTHON.md)各自安裝並搬移後，兩種模式皆收到 9 與
77,058 bytes 正文，通過 callback、`get_last()`、非法位址、統計世代與正常退出檢查。
各端在連線建立前即開始每 50 ms 發布，合計各 360 次。下表只列已建立資料流的完成筆數。
各方向收送累計一致，`dropped`、`bus_lost`、`bus_oversized` 均為零。

| 模式 | Debug East → West／West → East | Release East → West／West → East |
| --- | ---: | ---: |
| 純探索 | 357／353 | 353／356 |
| 探索加手動端點 | 357／357 | 356／356 |

## 重跑

在有完整編譯器環境的終端機中執行。Windows 使用 x64 開發者環境，Linux 需有足夠的 FD 配額。
先依 [SDK 安裝條件](../sdk/INSTALL.md) 準備工具和相依。請使用空白的建置與安裝目錄。

```sh
cmake -S src -B build/peer-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON
cmake --build build/peer-release
ctest --test-dir build/peer-release -C Release --output-on-failure
cmake --install build/peer-release --component VincSDK --prefix /absolute/path/to/sdk
cmake -E rename /absolute/path/to/sdk /absolute/path/to/moved-sdk
cmake -S src/vinc/network/tests/peers -B build/peers -G Ninja -DCMAKE_BUILD_TYPE=Release -Dvinc_DIR=/absolute/path/to/moved-sdk/lib/cmake/vinc
cmake --build build/peers
python3 -B src/vinc/network/tests/peers/verify.py build/peers/output Release
```

Windows 最後一行可用 `py -3 -B`。驗收程式把三個 App 複製到臨時目錄，指定 loopback 和不同 TCP 埠。
它只終止自行建立的網路 Host，以觀察中央重新啟動該 Host 並恢復原有需求。第三個 App 最後暫時改為同一網路名稱，確認顯示衝突且既有 VID 仍收得到資料。
Debug 使用獨立建置目錄，改用 `Debug` 組態。單獨重跑可在 CTest 加
`-R "^(osal\.socket|message_bus\.network|network\..*|app\.network_service|shell\.network_params)$"`。

## 待驗證

收發分離後的 Windows、Linux／WSL 複驗仍待執行。
不同實體主機、跨實體介面隔離、拔線再連線、長時間飽和與實際頻寬尚未驗證。
控制幀及傳輸佇列的受控測試不等同於 4,000 個 Topic 同時滿載傳輸。
跨機單調時鐘不能直接相減。見 [TODO](../../../TODO.md#vinc-to-vinc)。
