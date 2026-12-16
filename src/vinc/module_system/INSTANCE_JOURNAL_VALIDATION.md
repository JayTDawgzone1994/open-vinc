# App 資源復原驗證紀錄

2026-12-16 的 Apple Silicon 實測、工具鏈與仍待驗證的規模見 [macOS entry 30 驗收報告](../sdk/MACOS_ENTRY30_VALIDATION.md)。

[契約](INSTANCE_JOURNAL.md) · [完整回歸與成本對照](#stage-4)

## 2026-12-14 至 15 日，修復前

[Recorder 首次失敗紀錄](../message_bus/LAZY_PUBLISHER_VALIDATION.md#stage-6) 的 Windows Release
案例在 Module 啟動前回報 `InstanceStorageFailed / CleanInstance`、Win32 32。原案沒有記下
持有人與路徑。原執行檔正常並行重跑 8/8 通過，不能據此判定競爭消失。

獨立狀態目錄下的 Windows 受控偵錯紀錄如下。這些是另行重現的程序，不能回推原案持有人。

| 順序 | 觀察 |
| --- | --- |
| B 開檔 → A 刪除 | RecorderOther PID 8500 讀取 `71c29bfc859e/owner`，分享模式 0x3 不含刪除。RecorderApp PID 35192 要求 DELETE 失敗，Win32 32，ModuleSystem 54 / CleanInstance 58。B 關檔仍存活時 A 即可重試成功。 |
| A 檢查 → B 刪除 → A 開檔 | RecorderApp PID 1936 檢查 `4afab03e19ee/owner` 後，RecorderOther PID 39196 先完成清理。A 開檔得到 Win32 2，ifstream 失敗分支只回報 54 / 58，原生診斷遺失。 |

本機原始追蹤在 `build/lz6-admission-trace/{hold,gap}/Recorder*.gdb.log`，不隨原始碼交付。

## 第一階段，2026-12-15

### 環境與隔離

同一台 Ryzen 7 5700X3D，工作樹基於 `6382371`，包含未提交的 Lazy Publisher 與本階段改動。
Windows 11 x64 10.0.26300.9974，MSVC 19.51.36257、MSVC STL 工具集 14.51.36231、
CMake 4.3.2、Python 3.13.12。WSL2 Ubuntu 24.04.5，Linux 6.18.58.1、
GCC 13.3、libstdc++6 14.2、CMake 3.28.3、Python 3.12.3。兩邊都用 Ninja。

[驅動程式](tests/instance_journal.py) 每案建立獨立暫存目錄，將測試子程序的 HOME、TEMP、TMP
指向該目錄。[測試程序](tests/instance_journal_worker.cpp) 拒絕在未隔離的目錄執行。
它編譯實際 `instance.cpp`，用有期限的停點固定交錯順序。從兩個 Release 建置的 Ninja
指令核對，只有 worker 的兩個編譯單元定義 `VINC_INSTANCE_JOURNAL_TESTING`。正式 Manager 沒有這些停點。

### 結果

兩平台 Debug、Release 各跑 `module.instance` 和 `module.instance_journal_recovery`，
每個組態 2/2 通過，合計 8/8。涵蓋同名排他、保留的映射與通知、非法紀錄拒絕、
原生建立前崩潰、刪除第一筆登記後再次崩潰。重試只清除剩餘自有紀錄，另一個 App 的兩筆登記完整保留。

以下為**另行執行且未通過目標契約**的測試。每平台每組態每種順序執行三次。
表中的次數合計 Debug 與 Release，僅表示強制該順序的結果，不能推估自然碰撞率。

| 受控順序 | Windows | WSL Linux |
| --- | --- | --- |
| B 已開啟 A 的 owner，A 重啟 | 6/6 A 失敗，54 / 58，Win32 32 | 6/6 兩者啟動成功，但 B 讀了 A 的 owner，違反隔離 |
| B 檢查存在，A 回收，B 再開檔 | 6/6 B 失敗，54 / 58，沒有 native 診斷 | 6/6 同樣失敗 |
| 首次建立根目錄，收緊權限前 B 啟動 | 無此 POSIX 分支 | umask 0022 下 6/6 觀測到 0755，B 回 55 / 56 |

54 / 58 是 `InstanceStorageFailed / CleanInstance`，55 / 56 是
`InvalidInstanceJournal / OpenInstance`。解除停點後的重試全部成功。
這兩輪執行（首次與加強錯誤分類後）結果一致。既有不安全目錄仍應拒絕，
修復方向是消除建立時的權限空窗。

### Release 啟動基線

每組先補足指定數量的歷史前綴，主要為空目錄。每次以新名稱進入，不用同名鎖競爭。
只計 `Instance::create()`，排除歷史資料準備、程序啟動和測試目錄清除。每筆成功會增加
一個新前綴，所以前兩組實際範圍為 0–4、3,613–3,617。五次成功取中位數，失敗即停。
兩平台同機並行，時間只用作本機修復前對照。

| 平台與輪次 | 0 起，ms | 3,613 起，ms | 65,536 首次，ms |
| --- | ---: | ---: | ---: |
| Windows 首輪 | 2.586 | 32.868 | 1,092.179，拒絕 |
| Windows 複驗 | 3.572 | 40.570 | 1,201.478，拒絕 |
| WSL 首輪 | 0.574 | 20.462 | 555.892，拒絕 |
| WSL 複驗 | 0.620 | 26.396 | 734.206，拒絕 |

兩平台都在 65,536 筆時回 `CapacityExceeded / CleanInstance`（9 / 58）。
這個上限來自全域歷史掃描，與本代未退役資源數無關。

### 第一階段原始重跑方式

使用已開啟測試且找到 Python 的建置目錄。以下假設 Ninja，測試目錄依組態調整。
既有 `module.instance` 使用程序的狀態根目錄，請先為 CTest 設定獨立的絕對 HOME（POSIX）
或 TEMP、TMP（Windows）。新增的 Python 測試另有每案隔離。

```sh
cmake --build <build> --target module_instance_tests module_instance_journal_worker
ctest --test-dir <build> -R "^module\.instance(_journal_recovery)?$" --no-tests=error --output-on-failure
python src/vinc/module_system/tests/instance_journal.py <worker> races --repeat 3
python src/vinc/module_system/tests/instance_journal.py <worker> history
```

`<worker>` 位於 `<build>/framework/module_system/tests/module_instance_journal_worker[.exe]`。
Linux 使用 `python3`。後兩條在第一階段各自回傳 1，未用 `WILL_FAIL` 反轉結果。
大量目錄測試需可用的本機磁碟與 inode。原始案例依賴舊 owner 檔。第二階段已更新測試資料和停點，重跑現行版本請用下方第二階段指令。

本機原始輸出在 `build/lazy-one/ij-*.log` 與 `ij-final-*.log`。
未驗 macOS、完整 App、搬移部署或修復後成本。未切換正式儲存布局。

<a id="stage-2"></a>

## 第二階段，2026-12-15

同上方第一階段的 Windows 與 WSL 工具鏈。採用新目錄結構的正式 Manager 與測試 worker
均已建置。使用獨立的 TEMP、TMP 或 HOME，保留舊狀態目錄。這輪只驗證 OSAL 與 Instance。

| 測試 | Windows Debug | Windows Release | WSL Debug | WSL Release |
| --- | ---: | ---: | ---: | ---: |
| osal.path、osal.error、osal.file_lock | 3/3 | 3/3 | 3/3 | 3/3 |
| module.instance 與四項 journal 測試 | 5/5 | 5/5 | 5/5 | 5/5 |
| 額外受控交錯，3 案各 6 次 | 18/18 | 18/18 | 18/18 | 18/18 |

- 恢復與損壞保護涵蓋同名排他、清理中斷再啟、缺少／偽造／重複／非空標記、
  其他 App 的世代、非法紀錄及權限不符。Windows 測 junction，WSL 測 symlink，
  包含 App 根、世代前綴、標記、journal 與單筆登記。另驗舊狀態不動與 `con` 名稱。
- 新布局沒有可讓對方開檔的 owner 檔。交錯測試改在首個根目錄準備好、第一筆登記清除後、
  同名鎖持有至就緒時暫停，要求另一個 App 在暫停者放行前能完成啟動。另用損壞的外部
  journal 驗證本 App 仍能啟動。這些案例驗證隔離行為，未對每一筆檔案系統呼叫做追蹤。
- WSL CTest 使用發行版預設的 root。額外重跑採 uid 65534，兩組態分別通過
  18 項交錯、1 項回收與 9 項完整性案例。第一次非 root 驅動因 PATH 缺少
  `/usr/sbin` 未能執行，補入測試命令環境後完成。
- 首次 Release 的 5 項 Instance 測試兩平台均通過。加入 App 根目錄連結與舊布局不變
  案例後，四個組態完整重跑本輪選定的 8 項，合計 32/32 通過。

### 歷史規模

沿用第一階段的計時位置。每組從指定數量的歷史前綴起跑，每次用新的 App 名稱，
五次成功的中位數如下。0 組第一筆包含建立新狀態根的成本，後續四筆重用同一根目錄。
65,537 組刻意超過原本會拒絕啟動的 65,536 筆。歷史資料使用空前綴模擬，未模擬同一 App
有大量未退役原生資源的復原時間。此處用於檢查容量與掃描行為，第四階段另作完整成本對照。

| Instance::create，ms | 0 起 | 3,613 起 | 65,537 起 |
| --- | ---: | ---: | ---: |
| Windows Debug | 4.279 | 4.587 | 4.652 |
| Windows Release | 3.902 | 4.852 | 3.609 |
| WSL Debug | 1.673 | 1.970 | 1.742 |
| WSL Release | 1.840 | 1.844 | 1.918 |

### 重跑本輪測試

在已啟用測試且找到 Python 的建置目錄下，先為 CTest 指定獨立的絕對 TEMP、TMP 或 HOME。
`history` 需要本機磁碟空間與足夠 inode。兩平台本輪生成器均為 Ninja。

```sh
cmake --build <build> --target osal_path_tests osal_error_tests osal_file_lock_tests module_instance_tests module_instance_journal_worker
ctest --test-dir <build> -R "^(module\.instance(_journal_.*)?|osal\.(path|error|file_lock))$" --no-tests=error -V
python src/vinc/module_system/tests/instance_journal.py <worker> races --repeat 6
```

本機輸出在 `build/lazy-one/ij-s2all-*-test.log` 和 `ij-extra-*.log`。未執行 macOS、
完整整合、搬移部署或全專案 CTest。仍沿用舊布局的跨元件測試將在第三階段調整。

<a id="stage-3"></a>

## 第三階段 · Bus、Context 與 Recorder 整合（2026-12-15）

沿用第二階段的主機與工具鏈。兩平台均使用 Ninja。WSL 在 Linux 檔案系統執行，
FD 軟上限 32,768，耗盡測試另在中央暫時降限。正式服務行為和公開 API 未變。
新增的中斷點僅編入 Journal 測試 worker。

### 最終結果

| 第三階段選測 | Windows Debug | Windows Release | WSL Debug | WSL Release |
| --- | ---: | ---: | ---: | ---: |
| Instance、Bus、搬移後的 Recorder | 21/21 | 21/21 | 24/24 | 24/24 |
| Context、平行映像與 Bag | 7/7 | 7/7 | 7/7 | 7/7 |
| B 收到的序號（起點皆為 201） | 至 281 | 至 416 | 至 252 | 至 293 |

`module.context` 包含故障及停滯案例。四組態都通過，各有 5 筆 Log 關閉診斷
`ChannelFailed / Receive`（Windows native 10054，WSL native 0）。
未逐筆歸因，沒有據此推斷 Journal 復原失敗或保證日誌完整交付。

### 故障與復原

- 依序在取得永久前綴、寫入歸屬標記、建立空 journal、預留名稱、建立原生物件、
  清理第一筆後終止子程序。重啟同名 App 必須使用新世代，清除舊 journal。
  只有前綴時保留空前綴，已建立的標記保持不變。有錯誤項目時保留整代紀錄。
- `module.instance` 驗證同名排他、舊映射仍為 90、新映射初值為 0、舊通知不能喚醒新接收端。
  POSIX 移除舊名稱後仍可用舊 view。Windows 等最後一份 handle 關閉才要求舊名稱消失。
- `message_bus.app_restart_isolation` 讓 A、B 在同一狀態根使用同名 Topic。殺掉 A 中央，
  B 在 A 重啟期間持續逐筆送收。A 清除 9 筆登記，舊原生名稱最終均無法開啟。
  新 A 首讀為 `NoPublishedData`，發布 102 後讀回 102。B 的 9 筆名稱與世代不變。
  正常退出後兩份 journal 都沒有殘留登記。兩平台 Release 另各連跑 5 次通過。
- WSL 的 Topic 計數器、Publisher 控制區與 payload 三處各注入 3 次 FD 耗盡。
  每次登記數都維持 9 → 9，既有收發與恢復額度後的新註冊通過。此注入只適用 POSIX。

### Context 與錄製

兩平台 Release 搬移外部 ScaleApp 後，以 [demand.py](tests/context_scale/README.md)
驗證 Eager 142、Lazy 142、Lazy 4,000。每組兩輪共 1,420 筆。
4,000 是註冊數，每輪同時啟用 142 個 Topic，額外一筆受測試預算拒絕。
兩輪都觀察到下列變化。登記數僅統計相對於啟動基線新增的共享記憶體。
退出後另確認整份 journal 已無共享記憶體或通知預留。

| Lazy 4,000 | 註冊後 | 142 活躍 | 退訂後 | 全關閉 |
| --- | ---: | ---: | ---: | ---: |
| 新增記憶體登記 | 0 | 426 | 0 | 0 |
| Bus 邏輯 bytes | 0 | 2,418,544 | 0 | 0 |
| Windows 中央 handles | 201 | 627 | 201 | 201 |
| WSL 中央 FD | 45 | 471 | 45 | 45 |

`sdk.installed_recorder` 安裝及搬移 SDK，建置外部自訂訊息的兩個 App，再搬移部署，
隱藏消費端建置與 SDK 目錄並從無關目錄執行。每個組態讓兩個 App 共用狀態根，
同時啟動兩輪。每輪每個 App 64 筆，檢查 SQLite 完成狀態、序號、來源、時間與
逐筆型別解碼，沒有佇列丟棄、超大訊息或 Bus 遺失。第二輪須換代且保留上一輪歸屬標記。
此項使用既有框架建置，完整乾淨重建與全套回歸留待第四階段。

### 首輪失敗與重跑

- WSL 首次建置清單誤含 Windows 專用 target，移除該建置指令中的目標後完成。
  初版 WSL Debug、Release 各 24/24。Windows 兩組態各 19/21，失敗項均為
  `sdk.installed_recorder` 與 `message_bus.app_restart_isolation`。
- Windows 測試將 TEMP 放入深層工作目錄，第一個 Module 的本機端點路徑達 110 至 112 bytes。
  同一個 Release 測試程式只改 TEMP 長度，107 bytes 成功，108 與 112 bytes 均回報
  `BindListener ← InvalidArgument / BindSocket`。這與原案的 `CleanInstance` 不同。
  改用短名稱的隔離暫存子目錄，保留原期限與斷言。額外 5 次 Windows 重跑沿用首輪的暫存父目錄。
- 縮短路徑後兩個 Windows 組態各 20/21。Recorder 每個 App 已錄完並驗過首輪 64 筆，
  測試搬移資料夾時遇到 WinError 5。以 CPython 3.13.12 單獨驗證，連線離開交易
  context 後仍可能持有檔案，回收後才能改名。測試改用 `contextlib.closing`，
  立即關閉唯讀連線即可改名。未加入等待、重試或強制 GC。WSL 此輪各 24/24。

### 重跑方式

以下為啟用測試與 Recorder 的建置目錄所用兩組篩選式。指定短且獨立的 Windows TMP／TEMP
或 Linux HOME，先建置對應測試與 SDK 所需的目標。規模測試另依上述 Context 文件執行。

```sh
ctest --test-dir <build> -C <config> -V --no-tests=error -R '^(module\.instance(_journal_(recovery|admission_crash|races|integrity))?|message_bus\.(app_restart_isolation|topic_registration_emfile|control_plane\.(emfile-.*|reservation-.*)|ring_buffer|module|lazy|cleanup|counter_registration|notification_snapshots|subscriber_demand|images|shared_budget|budget_mapping_failure)|sdk\.installed_recorder)$'
ctest --test-dir <build> -C <config> -V --no-tests=error -R '^(module\.(context|context_wait|parallel_images)|bag\.(module|loop|catalog|storage))$'
ctest --test-dir <release> -C Release -V --no-tests=error -R '^message_bus\.app_restart_isolation$' --repeat until-fail:5
```

本機原始紀錄位於 `build/lazy-one/`。初測為 `ij-s3rel-*`、`ij-s3dbg-*`，
路徑調整後為 `ij-r3*-*`，臨界值和資料庫對照分別見 `ij-s3boundary.log`、
`ij-s3sqlite.log`。最終回歸使用 `ij-f3*-*`、`ij-s3more-*`、`ij-s3repeat-*`
及 `ij-ij3scale-*`。本輪有其他建置並行，未比較延遲或吞吐量，亦未執行 macOS。

<a id="stage-4"></a>
## 第四階段，2026-12-15

### 回歸與並行復原

沿用第一階段的主機及工具鏈。兩平台各建置 Debug、Release，分別執行
`ctest --test-dir <build> -C <config> --no-tests=error --timeout 300 --output-on-failure`。
個別測試自己的期限優先。兩平台 UI 型別檢查通過，瀏覽器邊界各 8/8。
Playwright 在 Windows Chrome 和 WSL Chromium 各自的 Debug、Release 皆為 11/11。
Windows 使用短且隔離的 TMP、TEMP，WSL 使用隔離的 HOME、
本機 Linux 檔案系統及 32,768 的 FD 軟上限。容量測試另有獨立建置目錄。

| 平台 | 完整 CTest 首輪 | 額外容量 CTest | 並行復原 |
| --- | ---: | ---: | ---: |
| Windows Debug | 194/195 | 16/16 | 10/10 |
| Windows Release | 195/195 | 16/16 | 10/10 |
| WSL Debug | 207/207 | 16/16 | 10/10 |
| WSL Release | 207/207 | 16/16 | 10/10 |

Windows Debug 的 `sdk.installed_application` 顯示 UI 無法綁定，設定埠為 31411，
HTTP 請求收到 400。未取得當時的監聽者身分。同一建置、暫存根目錄與原設定單獨重跑該項，1/1 通過。
[SDK 測試埠隔離](../sdk/README.md)仍待處理。未改產品預設埠或放寬檢查。

並行壓力以 `python -I -B src/vinc/module_system/tests/instance_journal.py <worker> stress --repeat 10`
獨立執行，worker 為 `module_instance_journal_worker`。每輪讓 alpha 清完第一筆後停住，
八個其他 App 每批同時啟動，連續換五代。前四代留下共享記憶體與通知預留，最後一代只做復原。
每批檢查 alpha 剩下的那筆沒有改變，且各 App 只有本代紀錄。同名 alpha 重入必須被拒絕，
解除停點後驗證九個 App 最後的清單皆空，每一代都有唯一、正確且保留的歸屬標記。
40 輪共 1,680 次成功進入、40 次預期拒絕。此項測試的是名稱登記和回收，
真實原生物件與跨 App 通訊另由第三階段納入 CTest 的案例驗證。

### 乾淨 SDK 與搬移部署

兩平台另從空目錄以 Ninja、Release、`VINC_INSTALL_SDK=ON`、`BUILD_TESTING=OFF`
重新建置框架，執行 `installed_recorder.cmake` 並指定 `HIDE_PRODUCER=ON`。
安裝後搬移 SDK，再建置外部自訂訊息和兩個 App。執行時隱藏 SDK、外部建置目錄與框架建置目錄。
兩平台均通過兩個 App 並行、各兩輪，每個 App 每輪驗證 64 筆 SQLite 訊息、型別解碼、
零遺失與正常結束。第二輪使用新世代，舊 journal 消失，舊歸屬標記保留。

另從四套回歸建置各自安裝到空目錄，搬移 SDK 後建立外部 [ScaleApp](tests/context_scale/README.md)，
再搬移部署並隱藏消費端建置目錄與 SDK，使用獨立 UI 埠。以下為兩個不同的負載。

- `run.py <app> <results> --topics 4000 --workers 0 2`，先收 10 個來源共 1,000 筆，
  再測 4,000 個同時活躍的來源，共 16,000 筆。額外刻意阻塞一個 Topic，驗證正好覆蓋
  248 筆及冷門 Topic 在兩種排程下的進度。檢查正常關閉與空 journal。
- `demand.py <app> <results>`，Eager 142、Lazy 142、Lazy 4,000 各跑兩輪。
  Lazy 4,000 同時啟用 142 個，檢查 426 筆預留退回基線、額外訂閱遭預算拒絕及重訂。
  不以此代表 4,000 個同時活躍的來源。

### 首輪異常與複驗

1. 原始 ScaleApp 在 Windows Debug、Release 的序列 pump 都收齊 16,000 筆且測得 248 筆覆蓋，
   隨後在收到 Writer 的 `closed` 前回 `Pump ← OperationInProgress / Next`。
   Windows Debug 原檔重跑序列模式成功，原版 WSL 兩組態也通過。
   舊測試在 Manual 主執行緒逐筆讀取 4,000 份 `stats()`，與背景 pump 讀取共用操作鎖。
   測試改在各 Topic 最後一筆預期 callback 擷取遺失數，完成計數同步後才彙總。
   這消除了一個已知的並行存取點。未追蹤當下鎖持有人，不能由錯誤碼唯一歸因。
2. 即使移除主執行緒的統計掃描，WSL Debug 序列模式仍有一輪在收尾回同一個錯誤。
   Reader 已記錄 `close`、`settled`，最終 Bus 清理完成。原部署重跑通過。
   `retire_ticket()` 先設 closed 再持操作鎖，`capture()` 先查 closed 再嘗試取得鎖。
   `read_impl()` 也會在未取得鎖時直接回操作衝突。若兩者交錯，pump 可能把已關閉視為操作衝突。
   建議另以受控停點分別驗證 capture、read 與退訂，區分關閉與真正的重疊讀取。
   這輪保留並行退訂，未略過 pump 故障或更改 Bus。
3. Windows Debug 原檔重跑與 WSL Debug 中途版本的雙 worker 各有一次在稀疏階段中斷，
   Writer 尚未開始擴增來源。兩個 Module 的 `on_stop` 仍可能寫出完成標記，
   舊 Tcl 印出 `SCALE_OK`，Python 取不到 full 列才以 `KeyError` 失敗。
   現在 Tcl 與 Python 都以失敗標記為優先，Reader 另報階段、實收／目標、期限、pump 和對端狀態。
   已用兩份完成標記同時存在、分別有無失敗標記的兩個受控案例查核判定。
   原始失敗缺少當下的完成計數和游標，不能斷言是覆蓋、排程或通知異常。
   這輪未調整 8 格容量、20 ms 發送間隔、90 秒階段期限或驗收筆數。

最終版本的 Windows 兩組態及 WSL Release 都一次通過上述兩種負載。
WSL Debug 第一次在序列收尾失敗，用同一搬移產物和全新結果目錄重跑序列、雙 worker 與 demand，
三者均通過。保留原始失敗，未把重跑當作消除競爭的證據。
各次負載有其他建置或測試並行。這些執行只作正確性查核，不用於比較延遲。

### Release 成本對照

在上述回歸結束後，兩平台依序量測。取 `6382371` 的 `instance.cpp` 與同版標頭，
在隔離副本補回舊的 65,536 歷史上限。新版採工作樹檔案。兩邊使用同一平台的
Release 編譯選項及相同 OSAL，不含測試停點。這是 Instance 的局部 A/B，
沒有把程序、Module 載入或建立實際共享記憶體的成本算進去。

沿用第一階段的空歷史前綴資料集。每組補足到起始數量，五個不同 App 依序呼叫
`Instance::create()`，用 steady clock 計時，成功取中位數，首筆拒絕即停止。
這量到的是已退役歷史對新 App 的影響。若同名 App 尚有未回收的資源，仍需逐筆處理。

| 建立 Instance，ms | 0 起 | 3,613 起 | 65,536 起 |
| --- | ---: | ---: | ---: |
| Windows 舊 | 3.033 | 31.177 | 1,300.036，拒絕 |
| Windows 新 | 3.169 | 4.323 | 3.457 |
| WSL 舊 | 0.568 | 23.799 | 650.619，拒絕 |
| WSL 新 | 1.633 | 1.690 | 1.567 |

空歷史時新版成本較高，尤其 WSL 增加約 1.07 ms。3,613 起兩平台都較快。
65,536 起新版各成功五次，舊版首次都回 `CapacityExceeded`。這組資料支持移除全域掃描的效果，
不代表每次都能在表中時間內完成。例如 Windows 新版 3,613 組有一筆 27.18 ms。

預留與退役依舊、新、新、舊順序啟動獨立程序。每次五輪，每輪預留 426 個名稱，
交替使用共享記憶體與通知，然後逐一退役。表中為各版本十輪批次耗時除以 426 的中位數。
每批預留及退役後取樣 handle 或 FD，另在釋放 Instance 後取樣。

| 平台 | 預留 µs／筆 | 退役 µs／筆 | 預留後 → 退役後 → 釋放 Instance |
| --- | ---: | ---: | --- |
| Windows 舊 | 173.285 | 141.767 | 79 → 79 → 78 |
| Windows 新 | 180.110 | 160.571 | 87 → 87 → 86 |
| WSL 舊 | 447.799 | 23.692 | 4 → 4 → 3 |
| WSL 新 | 433.499 | 22.638 | 4 → 4 → 3 |

Windows 新版預留每筆約多 7 µs，退役約多 19 µs，WSL 兩項略低。
這裡只測名稱登記，沒有納入原生物件或 Bus 控制往返。

用同一程序連續建立並釋放同名 Instance 1,024 次，於第 1、16、256、1,024 次釋放後取樣。
檢查前綴總數、新版每代的歸屬標記及僅餘當代 journal。

| 平台 | 舊版 | 新版 |
| --- | --- | --- |
| Windows handles | 78、79、79、79 | 86、87、87、87 |
| WSL FD | 3、3、3、3 | 3、3、3、3 |
| 整棵狀態目錄的目錄數，含根目錄 | 1,026 | 2,054 |
| WSL 已配置 bytes | 4,243,456 | 8,450,048 |

Windows 程序最初都有 61 個 handle。新版在釋放後仍比舊版多 8 個，未追蹤其類型。
兩者從第 16 到第 1,024 次的取樣均持平，未觀察到隨換代累加，不能據此排除所有洩漏。
舊版每代保留前綴，新版每代再多一個空的歸屬目錄。額外 1,028 個目錄包括 1,024 個標記及
4 個布局目錄。WSL 依 `st_blocks × 512` 加總，多 4,206,592 bytes，約 4.01 MiB。
Windows 兩次整個磁碟區的可用空間均減少 720,896 bytes，此值包含其他活動，
無法據此量出 NTFS 個別目錄的配置成本。兩平台的永久標記都會隨換代增加。

### 重跑與交接

本機紀錄在 `build/lazy-one/`，不隨 SDK 交付。完整回歸用 `ij4-{win,lin}-*.log`、
`ij4sdkretry.txt`、`ij4web-*.log`，壓力用 `ij4-pressure-*.txt`，乾淨建置用
`ij4prod-*.txt`，規模測試含 `ij4move-*`、`ij4-orig-d.txt`、`ij4final-*`、
`ij4verify-*`。成本探針在本機 `build/ij4cost/`，輸出 `ij4cost-final-*.txt`。
歷史容量與並行復原可用版控內的 [Python 驅動](tests/instance_journal.py)
分別執行 `history` 和 `stress`。前者最大一組從 65,537 開始。
macOS 本輪未執行，同版原生交接項目列在 [TODO](../../../TODO.md)。
