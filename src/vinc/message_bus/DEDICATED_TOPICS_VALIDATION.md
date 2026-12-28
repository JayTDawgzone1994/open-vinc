# 專線 Topic 與 Publisher 等待期限驗收

2026-12-23，Windows 與 WSL 以 `c2855d4a0d` 為基準。[macOS 原生驗收](#macos)使用合併後的 `197d58e`。
行為見[交付契約](DEDICATED_TOPICS.md)，延遲與資源數據見[量測報告](benchmarks/DEDICATED_RESULTS.md)。

## 環境與重現

同一台 AMD Ryzen 7 5700X3D，Windows 原生及 WSL 2 Ubuntu，均為 x86-64。WSL 是 Linux 行為驗收，不能代表獨立實機的延遲。

| 項目 | Windows | WSL 2 |
| --- | --- | --- |
| OS | Windows 11 build 26300.9974 | Ubuntu 24.04.5，核心 6.18.58.1，glibc 2.39 |
| C++23 | MSVC 19.51.36257，STL 14.51.36231，SDK 10.0.26100.0 | GCC 13.3，libstdc++6 14.2.0 |
| CMake / Ninja | 4.3.2 / 1.13.2 | 3.28.3 / 1.11.1 |
| CPython / Node | 3.13.12 / 24.19.1 | 3.12.3 / 24.22.2 |

用本輪來源的獨立副本，包含相同 revision 的所有子模組。只在驗收副本的 `apps/vinc/vinc.conf`
啟用 `CONFIG_VINC_APP_PYTHON=y` 及 `CONFIG_VINC_PYTHON_SYSTEM=y`。在 PATH 將同一 CPython 放第一位，
準備 UI 的 npm 相依。Windows 使用 x64 MSVC 建置環境。以下從副本根目錄執行，將
環境變數 `PYTHON` 設為該直譯器的絕對路徑，分別使用 Debug 和 Release 的獨立目錄。

```sh
cmake -S src -B out -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DVINC_BUILD_BUS_BENCHMARK=ON -DVINC_TEST_SDK_PYTHON_EXECUTABLE="$PYTHON"
cmake --build out --parallel 5
ctest --test-dir out -C Release --output-on-failure -j 3
```

## 驗收矩陣

| 平台 | Debug | Release |
| --- | --- | --- |
| Windows | 258/258（3,008.58 秒） | 258/258（3,461.84 秒） |
| WSL 2 | 267/267（1,621.19 秒） | 267/267（1,691.61 秒） |
| [macOS arm64](#macos) | 267/267（886.66 秒） | 266/267（1,019.92 秒，`shell.faults`） |

每格以完整 CTest 計算。複測、瀏覽器、混版拒絕及下游測試內的子例不重複加總。Windows 與 WSL 各自以 SHA-256 核對驗收副本，75 個有修改或新增的程式、建置與測試檔都與工作區相符。
Windows Debug 另外重跑 `message_bus.dedicated`、`message_bus.dispatch_readiness`、`module.context_loans`、`module.dedicated_lifecycle` 與 `module.python_services`，每個各 3 次，15/15 通過。

### 受控案例

- [ring_buffer_tests.cpp](tests/ring_buffer_tests.cpp) 與 [cleanup_tests.cpp](tests/cleanup_tests.cpp) 覆蓋有限與無限等待、已到期才恢復執行、暫閉時讀者游標與復原。逾時保留舊資料，不推進發布序號，無新發布仍可重讀。網路匯入仍走原有的非阻塞路徑。
- [dedicated_tests.cpp](tests/dedicated_tests.cpp) 驗證受信任的本端身分、互指配對、同名不同來源、方向隔離、重複角色、schema 拒絕、Lazy 交接與預算不足回滾。延後配對回覆並製造缺段，觸發完整快照，驗證首次與同名新 MID 只收到配對後提交的 B、C。錯 schema 時先確認原 token 清零再重借。注入複製配置失敗後，原資料仍受保護，仍能重試複製。
- [借讀生命週期](../module_system/tests/context_loan_tests.cpp)、[跨程序退出](../module_system/tests/dedicated_lifecycle_tests.cpp)和 [parallel stop](../module_system/tests/parallel_stop_tests.cpp) 覆蓋 callback 內關閉回忙、保留訂閱、派送停止、借讀保護及故障回收。Bus 層另在取得與交還 lease 之間受控銷毀訂閱，檢查撤銷順序、退訂及 ACK。這是 Bus 邊界測試，不把模擬的回呼時點當作實際執行緒排程證據。
- [Python services](../module_system/python/tests/services_module.py) 驗證跨語言雙向收發、巢狀唯讀欄位、跨執行緒及回呼後拒絕、保留副本、GIL 與錯誤處理。例外格式化中的關閉必須成功。
- 在 Windows 與 WSL 分別以舊、新 `bus_benchmark` 載入對方的 `bus_benchmark_plugin`，四組皆於 `LoadPlugin:48` 回 `Incompatible module plugin entry`（ModuleSystem 52）且退出碼為 1。參數為 `<plugin> loan 64 4 2000000 48 8 <empty-dir>`。舊版 entry 31，新版 entry 32。Bus v11、RingBuffer v5 另以協定與映射測試拒絕。
- Windows Chrome 159.0.8154.113 的 Playwright 12/12、前端 VM 10/10 及 vue-tsc 通過。瀏覽器專線案例用模擬 Topic 回覆驗證方向、24 次碰撞、23 次逾時、沒有預覽請求。實際 Bus 與 UI 後端的拒絕由原生測試另驗。

### 搬移安裝與 Python 選擇

- `sdk.installed_python` 在獨立 prefix 安裝，搬移 SDK 後用下游專案產生自訂 `SdkPacket`。搬移 App 後從另一工作目錄啟動。兩平台的四個組態在 revision 41 和 42 的紀錄都有 `INSTALLED_CPP_READ_LOAN_OK`、`INSTALLED_PYTHON_READ_LOAN_OK`。同一流程檢查一般訂閱、RPC、Param、異常環境與資源更新。
- 另依[前次 Mac 驗收](../sdk/MACOS_ENTRY31_VALIDATION.md#python-selection)，將 `tools/configure/tests/test_python_selection.py` 的三處 CMake include 改指向已搬移 SDK 的實際檔案，保留原斷言。兩個平台的 Selection、Requirements、Configuration、Python binding helper 及最低版本檔皆與來源逐一核對。Debug、Release 各自測試，Windows 每組 24 項通過，略過 1 項 POSIX 權限與斷裂連結測試。WSL 每組 25/25。兩邊都驗證 PATH 第一個可用入口、兩套 venv 切換被快取拒絕、切回原環境成功。這組檢查不會自動安裝 Python。

## Windows 與 WSL 初次失敗與修正

1. WSL 初次重點測試 4/5，`message_bus.dedicated` 報 `retained data exposed`。隔離追蹤看到 MID 6 仍讀取舊 Publisher 10 的 floor 1，預期新 Publisher 的 floor 0。舊發布端收到關閉確認時，接收端尚未套用拓樸變更。測試改為先排除已退役的 ID，再嚴格檢查新來源的 floor、首筆與遺失。Linux 連跑 10 次通過。
2. 受控檢查發現專線關閉與讀取競爭會讓 pump 誤報。讀取端在本機短暫准入區等關閉決定，不在鎖內等 callback 或中央 ACK。回忙時訂閱繼續，成功關閉時不再派送。另補了清空、斷線、延遲回覆、快照重送及精準預算邊界，WSL 兩個相關測試連跑 5 輪通過。
3. 特製 Python 例外的 `__str__()` 先確認舊檢視失效，再關閉同一訂閱。修正前，Windows 與 WSL 皆出現 `READER_RELEASE_FAILED`，錯誤為 MessageBus 10 / CloseRegistration 19。原生 token 當時仍由外層派送持有。改在 Python 回呼離開時先撤銷檢視、交還原生保護，再執行例外格式化。解構保留相同的清理入口，重複呼叫不會解除後續借讀。
4. Windows Debug 的 `cleanup_tests.cpp` 遇到 MSVC C1128。只讓這個測試目標使用 `/bigobj`。驗收副本先後遇到缺子模組 revision、Node 相依、Tcl configure 執行位元及編譯中途同步造成的新舊物件混用（包括 ReadLease 未解析符號）。補齊測試環境並重建受影響單元，未更改正式依賴檢查。瀏覽器初次受本機回環限制，使用允許 loopback 的測試環境重跑。
5. WSL Release 首輪完整回歸 266/267。當時與其他建置並行，`sdk.installed_python` 的下游建置走到 25/27，達到單步 240 秒期限，尚未執行搬移 App。保留失敗，未把負載視為確定根因。最終來源重跑通過，整項 671.38 秒，單步上限不變。Windows Debug 同一項 725.73 秒，Release 為 853.85 秒，接近整體 900 秒期限。時間包含多次下游重建，不能當成單次編譯或收發成本。

<a id="macos"></a>

## macOS 原生驗收

2026-12-23 至 24，受測提交 `197d58e53c43bbe8eeaa60d8389c147df1893767`（#56）。
Apple M1 Pro（8 核、16 GiB），macOS 26.7.3（25G342）arm64，SDK 26.5，Apple Clang 21.0.0，
libc++ 210106，CMake 4.4.4，Ninja 1.13.2，CPython 3.12.16，Node 24.22.0，npm 11.19.1。
測試程序 FD 軟上限 32,768，系統每程序 61,440、全機 122,880，未調整系統上限。

沿用上方獨立副本與建置命令，使用各自的 `HOME`、`TMPDIR` 與輸出目錄。
在選好 Python 環境的 shell 執行 `PYTHON=$(command -v python3)`，保留 PATH 選到的入口。
兩組態重建 Plugin entry 32、Bus v12、RingBuffer v6、Python 擴充及 SDK。
專線、等待期限及跨語言搬移驗收通過。完整 Release 回歸另有一項 Shell 測試失敗。

| 全案 CTest | 通過 | 首次失敗與重跑 |
|---|---:|---|
| Debug 首輪 | 266/267 | `sdk.multi_app` 使用不同的 Python 入口，861.20 秒 |
| Debug 對齊入口後 | 267/267 | 同樣的 267 項重新執行，886.66 秒 |
| Release 對齊入口後 | 266/267 | `shell.faults` 報 `accept existing client`，1,019.92 秒 |

三輪均無停用或跳過。Release 在完整回歸前也曾單跑 `sdk.multi_app` 重現入口差異。
Custom 指定 `bin/python3.12`，System 選到 `bin/python3`，兩者指向同一檔案。
同一建置仍須保留一致的入口，避免混用虛擬環境。對齊後，測試註冊只有
`sdk.multi_app` 和 `sdk.installed_python` 的該參數不同，兩項在兩組態均通過。
後續 [Shell 測試修復與複驗](../shell/FAULTS_VALIDATION.md)只跑相關套件，沒有回填全案成績。

### 功能與部署

- `message_bus.ring_buffer`、`cleanup`、`dedicated`、`lazy` 及 Module 的借讀、停止與退出測試
  覆蓋一般／專線逾時還原、雙向配對、重新配對、借讀撤銷、Lazy 交接及故障回收。
  Mac 也重跑了驗收矩陣列出的五項重點測試，每項連跑三次。Debug 對齊入口前後各 15/15，Release 15/15。
- `sdk.installed_python` 搬移 SDK 及下游 App，`SdkPacket` revision 41、42 均有
  `INSTALLED_CPP_READ_LOAN_OK`、`INSTALLED_PYTHON_READ_LOAN_OK` 和正常退出。
  缺少解譯器與 ABI 不符時，原生端仍能接受命令。另將測試副本三處 include 指向搬移後的 SDK，
  核對五份 CMake helper／版本檔的雜湊，Python 選擇測試每組態 25/25。
- UI、Bag 和 Network 的原生回歸通過。Chrome 159.0.8154.113、Playwright 1.64.0，
  Debug 與 Release 各 12/12，前端 VM 10/10，vue-tsc 通過。瀏覽器用模擬資料核對方向、
  24 次碰撞、23 次逾時與零預覽請求，實際拒絕由原生後端驗證。
- 以 `c2855d4` 與 `197d58e` 的 Release benchmark 交叉載入 entry 31／32，
  兩方向均在 `LoadPlugin:48` 回 ModuleSystem 52 並退出 1。[同機成本與回收](benchmarks/DEDICATED_RESULTS.md#macos)
  另列獨立量測及背景建置限制。
- Debug `module.process` 兩次全案和另外三次單跑均通過，既有[啟動問題](../module_system/README.md#macos-process-start)
  仍未定位。Apple Clang 另報[測試助手漏列 ReaderTimeout](README.md#reader-timeout-helper)。

## 邊界

- 三平台的功能與同機量測均不保證跨機或實體相機的延遲。
- Windows 與 WSL 的[成本量測](benchmarks/DEDICATED_RESULTS.md)使用收尾前的功能版本。後續增加了退訂同步、起時計算調整與 Python 例外收尾。整筆複製次數按程式路徑與直接映射檢查判定，未逐次攔截堆配置。
