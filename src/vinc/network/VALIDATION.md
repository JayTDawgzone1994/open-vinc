# VINC to VINC 驗收紀錄

[Windows 入站複查](#tcp-inbound)記錄跨系統連線的環境對照。
[TCP 診斷回歸](#tcp-diagnostics)與[三平台複驗](#tcp-refusal)記錄錯誤顯示及拒連測試修正。
[OSAL 群播端點驗收](#multicast-endpoint)記錄最新的收發路徑和回收測試。
其中 [macOS 原生複驗](#macos-multicast-endpoint)使用合併 #50 後的版本。
2026-12-21 的 [macOS 原生驗收](#macos-discovery)涵蓋拆分群播收發端點後的版本。
2026-12-22 的 [Windows／WSL 對照](#windows-wsl-discovery)另列同機回送、跨介面探索及單向主動連線。
各輪紀錄只代表當時受測版本。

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

Transport 分別建立接收與發送 Socket 後，兩組態分別通過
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

<a id="windows-wsl-discovery"></a>

## Windows 與 WSL 群播探索對照 · 2026-12-22

基準 `81d2185`，Windows 11 x64 26300、MSVC 19.51、CPython 3.13 與 WSL2 Ubuntu 24.04 x64、
GCC 13.3、libstdc++ 14、CPython 3.12。兩端各自的 Debug／Release 搬移 SDK 在 loopback
通過 C++ 三 App 及 Python 雙 App。以下為同機兩個系統透過 NAT 虛擬介面的 Release 對照，
範圍不含新 OSAL 端點。

首輪 Python 雙 App 純探索傳輸 0/4，Windows 看不到 WSL，WSL 找到 Windows 但連線逾時。
雙方都加手動端點後 3/3 成功。另做 18 組診斷，固定部署位置、介面與 WSL 版本，
只在 Windows 暫存部署替換網路模組，結束後還原。診斷建置關閉 `BUILD_TESTING`。

| 對照 | 結果 |
| --- | --- |
| 原版無訂閱、無手動端點 | 各查詢 14 次。Windows 0 次、WSL 14 次看到對端本輪 VID、IP 和服務埠。這是狀態取樣次數。 |
| 原版純探索後雙向訂閱 | 3 次均逾時。 |
| Windows 兩個 Socket 都保留，僅切換實際送出公告的 Socket | 獨立送端仍失敗。改由接收端送出後兩方能互相發現，資料交換 3/3 成功。換回原版再次失敗。 |
| 原版無訂閱，僅一端設定手動連線 | Windows 主動連到 WSL 2/2 成功，WSL 主動連到 Windows 0/2。 |
| 改由接收端送出，兩端都看到公告，僅 WSL 主動連線 | Windows 正在監聽，WSL 停在 `SYN-SENT`，最後 `ConnectSocket` 逾時。 |

成功交換資料的實驗組由 Windows 建立 TCP。一條連線可雙向傳輸，無法據此確認 Windows 接受入站。
本輪未改動防火牆或 WSL 設定，沒有規則命中的直接證據，TCP 逾時原因未定。
實驗組只用於選擇後端做法，不能計入新端點驗收。

<a id="multicast-endpoint"></a>

## OSAL 群播端點 · 2026-12-22

在 `81d2185` 上套用本輪變更，兩個系統共用一台 Ryzen 7 5700X3D 主機。
兩端變更的 19 份程式、測試與建置檔已逐檔核對。使用正式的
[MulticastSocket](../osal/SOCKET.md#multicast-socket) 和 [Transport](transport.cpp)，未替換部署中的網路模組。

| 環境 | 工具鏈 | 其他工具 |
| --- | --- | --- |
| Windows 11 x64 26300 | MSVC 19.51.36257、MSVC STL 14.51、SDK 10.0.26100 | CMake 4.3.2、Ninja 1.13.2、CPython 3.13.12、Node 24.19.0 |
| WSL2 Ubuntu 24.04.5 x64，核心 6.18.58.1 | GCC 13.3、libstdc++ 14.2、glibc 2.39、FD 32,768 | CMake 3.28.3、Ninja 1.11.1、CPython 3.12.3、Node 24.22.2 |

### 建置與回歸

使用 Ninja、`BUILD_TESTING=ON` 與 `VINC_INSTALL_SDK=ON`。完整 CTest 使用 `-j 3`。
下表的群播整合包含 OSAL Socket 與端點、Network、Bus、Shell 及 App 服務。
重複組只跑端點、監看、故障、傳輸和 Windows 的 Winsock 生命週期，每項連續三次。

| 環境 | 完整 CTest | 群播整合 | 重複組每輪 |
| --- | --- | --- | --- |
| Windows Debug | 242/242 | 14/14 | 6/6 |
| Windows Release | 242/242 | 14/14 | 6/6 |
| WSL Debug | 253/253 | 13/13 | 5/5 |
| WSL Release | 253/253 | 13/13 | 5/5 |

最初的預建早於新標頭完成，兩端都因缺檔中止。另有一次 WSL 來源副本漏帶 `tests/support`，
補齊後重建。Windows Debug 首次檢查發現 31411 已占用，當次未啟動 CTest。確認埠空出後再執行。
兩端 Release 首輪也全數通過。顯式關閉修正和 SDK 便利標頭更新後，重新建置並完整重跑兩端 Release。
表內採最終結果，四組均無跳過項目。兩平台另從各自搬移後的 SDK 驗證 Python，未另開選配的 `sdk.multi_app`。

### 資源與故障

- 獨立 OSAL 的 Socket、群播、監看和故障測試各連跑三輪，每輪兩平台均為 4/4。
  測試刻意保留一個 Socket，確認計數器能辨認多出的資源。故障替身在 Windows 逐一中斷
  7 個建立步驟，在 Linux 中斷 9 個，另驗證關閉失敗仍釋放其他資源。
- Windows 首次驗證顯式關閉時，Handle 前後均為 81，但已關閉、尚未析構的端點仍持有
  Winsock 參考。修正後保留該物件，直接呼叫原生 `socket()` 得到預期的 `WSANOTINITIALISED`。
  另測保留其他使用者時仍可收發。Debug 反覆啟停曾量到 67 → 68 → 67 個 Handle，
  分別是開始、立即取樣、收尾後取樣。最終計數不得超過基準。
- Transport 每輪重建 20 次，三方同埠交換 1,200 bytes，拒收空資料報與 1,201 bytes 的截斷資料。
  故障測試每輪重複 10 次，核對建立、登記及接收失敗後的資源數與相同 TCP 連線基準一致。
  手動 TCP 仍可用。單次公告發送失敗後，Service 在下一個週期重試。
- 使用來源埠為 31412 和動態埠的兩種公告，分別宣告另一個 TCP 埠。
  實際握手選取來源 IP 與宣告的埠，同名衝突不取代已連線的 VID。

### 搬移與同機通訊

Windows 和 WSL 的 Debug／Release 均從空目錄安裝並搬移 SDK。
四組皆通過兩個外部程式，第一個只連結 `vinc::osal` 實際收發並監看，第二個由
`<vinc/vinc.hpp>` 和 `vinc::sdk` 建立並關閉端點。逐份檢查安裝標頭、編譯命令和
Network 靜態庫符號，確認探索故障注入只用於專用測試。

- C++ 三 App 四組皆通過自動探索、手動端點、衝突、重新啟動和正常退出。
  另在收發兩側檢查斷線後保留本機統計，對端更換 VID 後以新統計代次恢復原訂閱。
- [Python 雙 App](tests/peers/PYTHON.md)四組各跑純探索與手動連線，兩端核對發布者、序號、
  兩種正文、`get_last()` 及退出。WSL Debug 首次已通過通訊，但跨檔案系統保存紀錄時
  複製權限失敗。改為只複製紀錄內容並比對後，四項搬移檢查重跑成功。

### Windows ↔ WSL 私有 NAT

Release 搬移後的 Python App 使用 Windows 的 WSL 介面和 Ubuntu 的 `eth0`。
每個案例重啟兩端，確認 VID 更新。兩端均監聽本輪指定的 TCP 埠，無持久化手動端點。
沒有變更防火牆、路由或 WSL 設定。

| 單次對照 | 實測結果 |
| --- | --- |
| 無訂閱、無手動端點 | 各查 14 次狀態。Windows 有 12 次、WSL 有 14 次看到對端當輪 VID、來源 IP 及公告的 TCP 埠。未建立 TCP。這是狀態取樣，無法推算封包遺失率。 |
| 純探索、雙向訂閱 | 由 Windows 發起的 TCP 連線雙向傳輸成功。兩端均核對 9 與 77,058 bytes 正文、遞增序號、發布者與統計代次。WSL 自己的連入嘗試仍有逾時診斷。 |
| 僅 Windows 指定 WSL，無訂閱 | Windows 主動連線成功，兩端核對對方 VID。 |
| 僅 WSL 指定 Windows，無訂閱 | **失敗**。Windows 有監聽，WSL 觀察到 `SYN-SENT`，最後回報 `ConnectSocket` 逾時。 |

各輪兩端正常退出，未殘留本輪 TCP 連線、監聽或 UDP 31412 綁定。新端點修正了這個環境的
雙向探索。反向 TCP 未建立的原因仍未定位，無證據歸因於特定防火牆規則。此對照未涵蓋實體區網。

<a id="macos-multicast-endpoint"></a>

### macOS 原生群播端點 · 2026-12-22

受測提交 `645edd9f9e437436f7b0d9a9b08b2f4f4b011928`（#50）。Apple M1 Pro、8 核心、16 GiB，
macOS 26.7.3（25G342）arm64、Apple Clang 21.0.0（2100.1.1.101）、libc++ 210106、
macOS SDK 26.5、CMake 4.4.4、Ninja 1.13.2、CPython 3.12.16、Node 24.22.0。
測試程序的 FD 軟上限為 32,768。使用 `lo0` 的 `127.0.0.1`，未調整全機限制、防火牆或路由。

#### 回歸與資源回收

Debug、Release 各用空目錄建置，開啟 `BUILD_TESTING` 及 `VINC_INSTALL_SDK`。
完整 CTest 使用 `-j 3`，另以 `-j 1` 跑群播整合及重複組。表內各組分開計算。

| 組態 | 完整 CTest 首輪 | 群播整合 | 群播重跑 | 獨立 OSAL 重跑 |
| --- | --- | --- | --- | --- |
| Debug | 253/253，650.43 秒 | 13/13 | 5/5 × 3 | 4/4 × 3 |
| Release | 253/253，618.81 秒 | 13/13 | 5/5 × 3 | 4/4 × 3 |

另以 `network.transport.tcp` 連跑三次，兩組態皆通過雙向傳送、重連、拒連、幀邊界和讀寫逾時。
對照註冊清單、JUnit 與逐次輸出，本輪無失敗、跳過或停用，未另啟用選配的 `sdk.multi_app`。
建置仍有欄位初始化、棄用 API 及重複連結警告。

- **三方共埠輪流收發**時，另一群組未收到資料，未重現[舊版的 `EADDRNOTAVAIL`](#macos-discovery)。
  移動端點保留登記。每次 Poller 測試帶著未讀資料關閉端點，實際重用相同 FD 12 次，
  交替先等待或先登記，只有新 ID 與標籤收到新資料，修改或移除舊 ID 均回報 `NotFound`。
- OSAL 能區分空資料報、截斷與 EOF。Transport 三方各送 **1,200 bytes**，
  三端含自己都收到正確內容。拒發空公告及 1,201 bytes 公告。另從外部注入兩者，
  未交付空資料或截斷前綴，後續合法公告仍可讀。
- OSAL 先保留一個 Socket 確認 **FD 計數**確實增加，20 輪建立與關閉前後均為 4 → 4。
  故障替身涵蓋 8 個取得步驟及關閉失敗，未耗盡系統 FD。Transport 重建 20 輪、
  探索故障 10 輪均為 3 → 3，兩組態三次重跑一致。
- **探索建立或登記失敗**後，手動 TCP 可雙向傳輸。接收失敗停用探索後，
  既有 TCP 仍可雙向傳輸，關閉前的 FD 數與相同 TCP 連線基準一致。單次公告發送失敗
  留下診斷，Service 在下一個 2 秒公告週期自行重試成功。
- 每次以 **UDP 來源埠 31412 和動態埠**各送一份受控公告。兩者都由來源 IP
  加公告 TCP 埠完成握手。首輪重跑的 UDP → TCP 分別為 Debug 31412 → 64706、53884 → 64709，
  Release 31412 → 50700、62907 → 50703。連線 VID 為 51，同名 VID 52 出現後仍保留 51。

#### 搬移 SDK 與實際 App

兩組態分別安裝 `VincSDK` 到空目錄，搬走整個前綴後才建置下游。核對 `vinc_DIR`、
編譯及連結命令，並比對安裝前後的四份標頭。Network 和 OSAL 靜態庫扣除封存索引時間欄後
內容相同。`VINC_NETWORK_DISCOVERY_TESTING` 僅用於故障測試的兩個編譯單元，安裝庫無注入符號。

- 每組態兩個外部程式均通過。僅連結 `vinc::osal` 的程式以 Poller 核對 ID、標籤、來源與
  1,200 bytes 正文。另一個由 `<vinc/vinc.hpp>` 和 `vinc::sdk` 建立端點。兩者都驗證重複關閉。
- [C++ 三 App](tests/peers/verify.py)分別通過。未設定手動端點的 North 核對 East 的 VID、
  IP 與公告 TCP 埠，收到探針 103。West 另驗證保存的端點與 `network connect`。
  兩個 Publisher、最後退訂、Lazy 退場、網路 Host 異常退出後恢復需求、同名衝突保留原連線、
  三 App 正常退出均通過。
- 另以原 App 各跑純探索及保存手動端點兩案。接收端先訂閱，再啟動 East。確認收到資料後
  結束 East，確認連線歸零且斷線統計的代次和累計完成數保持不變。East 以同名同埠重啟後
  VID 與接收統計代次均更新，原訂閱自行恢復。純探索的 North 在兩組態都依序收到
  701、702。最後關閉接收端，發送端也保留斷線統計，下一次探針回報 `sent=0`。

[Python 雙 App](tests/peers/PYTHON.md)安裝後再次搬移。兩種模式分開啟動，兩端 VID 都更新。
各端啟動 PyLink 後送出 360 次發布命令，每次呼叫後等待 50 ms。下表只計建立資料流後的完成筆數。

| 模式 | Debug East → West／West → East | Release East → West／West → East |
| --- | ---: | ---: |
| 純探索 | 352／357 | 354／356 |
| 探索加手動端點 | 357／356 | 357／357 |

四案均核對 9 與 77,058 bytes 正文、發布者、遞增序號、`get_last()`、非法訂閱拒絕及正常退出。
各方向收送完成數相同，對端回報的代次與本機相符，`dropped`、`bus_lost`、`bus_oversized` 均為零。
收尾時以 `lsof` 確認 TCP 31411、31412 無監聽，UDP 31412 無綁定。

<a id="tcp-inbound"></a>

## WSL 主動連入 Windows · 2026-12-23

**原埠重跑 3/3 成功。** 現有證據最支持 Windows 依接收程式路徑套用的入站規則。
當時沒有 WFP 逐封包命中紀錄，無法追認是哪一條規則丟棄原始 SYN。
本次調查未變更防火牆、路由或 WSL 設定。保留 [12 月 22 日的失敗](#multicast-endpoint)。

12 月 22 日台灣時間 19:17:29，Windows Defender 防火牆事件 2097 在測試用
`PyEast.exe` 的部署路徑建立 TCP 入站封鎖規則，適用於私人與公用設定檔。
19:18:30–19:18:50，Windows 在 `172.25.224.1:8682` 監聽，WSL 端持續出現
`SYN-SENT`。22:35:31 的事件 2099 顯示同一規則已改為允許。

以下是**修改診斷前**的 Release 對照。以 `6d49d77e` 重建搬移後的 Python 雙 App，
核對原測試的 19 份程式、測試及建置檔均一致。Windows 重建產物的雜湊有差異，
未將它當作原二進位檔。兩端工具鏈與 [群播驗收](#multicast-endpoint)相同。

| 對照 | 實測 |
| --- | --- |
| 同一 Windows 位址與埠，換成有入站封鎖規則的 CPython 監聽 | App 測試前後各跑兩次。Windows 自連 4/4，WSL 連入 0/4，每次可見 SYN 重傳。純 TCP 即能重現。 |
| 換回原部署路徑的 PyEast | WSL 原生 TCP 3/3 連入並讀到 v1 Hello。建立連線耗時 1.101–1.566 ms，未做雙端身分核對。 |
| 原埠 Windows 8682、WSL 43715，僅 WSL 指定 Windows | 重啟雙 App 三次，3/3 由 WSL 主動建立連線。核對兩端 TCP 位址、埠和本輪 VID。 |
| 原驗收腳本重新選埠 | 無訂閱、純探索雙向訂閱及兩個單向指定端點案例共 4/4。純探索這輪由 WSL 建連，雙向核對 9 和 77,058 bytes 正文，`dropped`、`bus_lost`、`bus_oversized` 均為零。 |

第一次原生對照在 App 退出後查詢 `ss` 超過 8 秒。另一次控制組腳本因縮排錯誤未執行，
排除後重跑。後續確認兩端退出，未殘留本輪監聽、連線或 UDP 31412 綁定。

<a id="tcp-diagnostics"></a>

## TCP 連線診斷 · 2026-12-23

### 初次驗收（#52）

基準 `c128341b` 加上本輪修改。Windows 11 x64 26300、MSVC 19.51 和
WSL2 Ubuntu 24.04 x64、GCC 13.3 沿用[群播驗收環境](#multicast-endpoint)。
修改前兩端都在新測試的第一個案例失敗，只有 `Timed out (code=6) [operation=ConnectSocket:20]`
及 OSAL domain，無方向、名稱或目的端點。

[診斷案例](tests/tcp_diagnostics_tests.cpp)在 loopback 連線尚未完成處理時更新同名端點，
延後 poll 直到原期限到達，確認診斷保留原埠。這只控制事件處理順序。
另驗連線名額用盡時的立即失敗、拒連、雙向等待 Hello 逾時、對端名稱不符、
入站端提早結束寫入。只有主動建連逾時提示檢查監聽、路由及入站規則。
拒連保留 Winsock 10061 或 Linux errno 111。

| 測試範圍 | Windows | WSL |
| --- | --- | --- |
| Release 相關回歸 | 12/12 | 11/11 |
| Release 另行連跑 `network.tcp_diagnostics` | 3/3 | 3/3 |
| Debug `network.tcp_diagnostics`、`network.transport.tcp` | 2/2 | 2/2 |

Release 包含全部 `network.*`（Windows 多一項 Winsock 生命週期）、`osal.socket`、
`message_bus.network`、`shell.network_params` 和 `app.network_service`。
這是相關項目回歸，未重跑整個框架。診斷的 CTest 命令見[重跑步驟](#重跑)。

另用新版 WSL Release App，將網路介面指定為私有 NAT 的 `eth0` 位址。
Windows CPython 在同一 NAT 介面的原埠監聽，自連成功。WSL Shell 執行
`network connect test-win 172.25.224.1 8682` 後，`ss` 顯示 `SYN-SENT`。
兩次分別在約 5.18 秒、5.08 秒後讀到下列 `network status` 輸出。兩端均正常關閉。

```text
last network diagnostic: TCP outbound peer=test-win remote=172.25.224.1:8682 OSAL (domain=1): Timed out (code=6) [operation=ConnectSocket:20] Check the peer listener, route and inbound firewall rules for the receiving app.
```

Windows Release App 另連到 loopback 上只綁定、未監聽的埠。兩次 Shell 均顯示
`Connection refused`、目的埠及原生碼 10061，沒有防火牆提示。
上述案例驗證真實故障如何傳到 Shell。上節的雙 App 正文重跑使用修改前的版本。

首次兩端依 `network_service.py` 複製執行檔與 Tcl，未附 UI 資源，Web UI 初始化失敗，
Network 正常啟動。Windows 另有一次在退出時出現 [Log 通道 10054](../log/README.md#待處理事項)。
將本次建置的 UI 資源複製到測試 App 的 `vinc_data/open-vinc/ui` 再跑，兩端 UI 均就緒，
TCP 結果一致，未再觀察到 Log 診斷。無法據此推定 Log 斷線原因。

<a id="tcp-refusal"></a>

### 拒連測試修正與三平台複驗（#53）

macOS 在 `e08a948` 的 Debug、Release 各跑 4 次，8 次都停在第三案 `refusal()`。
測試保留已綁定但未監聽的 Socket 時，Darwin 可能丟棄 SYN。這 8 次收到的都是
`ConnectSocket` 逾時，沒有原生拒連碼，後四案也未執行。
[修正後的測試](tests/tcp_diagnostics_tests.cpp)取得動態埠並確認關閉成功後立即連線。
關閉至連線之間仍有短暫的埠重用空窗。沒有加入重試或放寬斷言、期限，正式程式未變。

[macOS 原生結果](https://github.com/JayTDawgzone1994/open-vinc/pull/53)來自 `b7b6262` 的修正內容。
Windows 與 WSL 測試合併提交 `33a4518`，兩個提交的 Git 檔案樹相同。

| 環境 | Debug 首輪 | Release 首輪 | TCP 診斷合計 | 拒連原生碼 |
| --- | ---: | ---: | ---: | --- |
| macOS 26.7.3 arm64，M1 Pro，Apple Clang 21.0.0，libc++ 210106 | 3/3 | 3/3 | 8/8 | Darwin 61 |
| Windows 11 x64 26300，MSVC 19.51.36257，MSVC STL | 4/4 | 4/4 | 8/8 | Winsock 10061 |
| WSL2 Ubuntu 24.04.5 x86-64，GCC 13.3，libstdc++ 14.2 | 4/4 | 4/4 | 8/8 | Linux 111 |

三平台首輪都執行 `network.tcp_diagnostics`、`network.transport.tcp` 和 `app.network_service`。
Windows、WSL 加測 `osal.socket`。每個組態另跑 3 次診斷，合計已含首輪。
三平台共 24 次診斷均完成七案，保留連線方向、當次端點與原生拒連碼。
只有主動建連逾時顯示入站防火牆提示，雙向 Hello 逾時、拒連及其他故障均未誤提示。
本輪限各平台的 loopback，未重跑跨系統 NAT、實體區網或全專案 CTest。

**App 故障復原。** macOS 的測試副本缺少 UI 資源，Network 生命週期測試通過。
Windows、WSL 另補齊 UI 資源，每個平台的 Debug、Release 各啟停 4 次。
16 次均確認 UI 就緒、程序退出及 Bus 清理完成。刻意終止 Network Host 時，
舊、新 Host 的狀態輸出之間分別出現 Windows `10054` 與 Linux `Control session closed`。
Host 的 MID 由 4 換成 5，VID 保持，Recorder 仍可用。重啟整個 App 後 VID 更新。
macOS 故障注入時也記錄到 Log 通道斷線。最後在途 Log 的交付狀態仍未知，
不能以故障注入解釋 #52 的[退出診斷](../log/README.md#待處理事項)。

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
`-R "^(osal[.](socket|multicast.*)|message_bus[.]network|network[.].*|app[.]network_service|shell[.]network_params)$"`。

只複驗 [TCP 診斷](#tcp-refusal)時，先跑三平台共用的三項，再連跑三次診斷。
Windows 和 WSL 將第一行篩選式的 `^(` 改成 `^(osal[.]socket|` 即可一併驗證 OSAL。

```sh
ctest --test-dir build/peer-release -C Release -j 1 --no-tests=error -R '^(network[.](tcp_diagnostics|transport[.]tcp)|app[.]network_service)$' -V
ctest --test-dir build/peer-release -C Release -j 1 --no-tests=error -R '^network[.]tcp_diagnostics$' --repeat until-fail:3 -V
```

macOS 在同一建置目錄依序執行下列重跑，保留每次 FD 取樣與選埠結果。Debug 使用對應目錄和組態。

```sh
ctest --test-dir build/peer-release -C Release -j 1 -R '^(osal[.]multicast.*|network[.](transport|discovery_failures))$' --repeat until-fail:3 -V
ctest --test-dir build/peer-release -C Release -j 1 -R '^network[.]transport[.]tcp$' --repeat until-fail:3 -V
```

另依[獨立 OSAL 步驟](../osal/SOCKET.md#multicast-socket)建置，將 Socket 與群播四項加上
`--repeat until-fail:3 -V`。Python 依[雙 App 步驟](tests/peers/PYTHON.md)重跑。

## 待驗證

TCP Listener 獨占與位址重用政策另案檢視。
不同實體主機、跨實體介面隔離、拔線再連線、長時間飽和與實際頻寬尚未驗證。
控制幀及傳輸佇列的受控測試不等同於 4,000 個 Topic 同時滿載傳輸。
跨機單調時鐘不能直接相減。見 [TODO](../../../TODO.md#vinc-to-vinc)。
