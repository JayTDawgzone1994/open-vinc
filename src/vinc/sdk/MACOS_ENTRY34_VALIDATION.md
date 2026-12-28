# macOS 原生驗收 · Plugin entry 34、Control API 1.1 與 Python 部署

2026-12-28 在同一台 Apple M1 Pro 驗證。三組交接項目使用合併 #59 的同一個提交。
另以兩輪完整回歸追查並修正取消選用 Python Module 後的啟動診斷。

| 受測版 | Debug CTest | Release CTest | 完整回歸以外的觀察 |
| --- | ---: | ---: | --- |
| [`e6278bb`](https://github.com/JayTDawgzone1994/open-vinc/commit/e6278bb0ead19e055e5fd46a95db968b449f794d) · develop | 279/279 | 279/279 | 控制、生命週期與健康驗收。啟動日誌揭露空目錄及共用埠問題 |
| [`76bb5e6`](https://github.com/JayTDawgzone1994/open-vinc/commit/76bb5e690fc60123c54590f58b8661fd72766e13) · 部署目錄所有權 | 279/279 | 279/279 | 空目錄能移除。一般匯入仍可能留下快取 |
| [`07641bc`](https://github.com/JayTDawgzone1994/open-vinc/commit/07641bcee8259771c2f2a16759dce63a2e773f8c) · Python 啟動加上 `-B` | **279/279** | **279/279** | 乾淨部署未新增快取。另見[大小寫邊界](#case) |

各輪各組態均有 262 項非 SDK 和 17 項 SDK。以 CTest 註冊名稱比對各批 JUnit，
最終版 **558 項全過，無跳過或漏跑**。額外探針、巢狀測試及重跑分開計算。
後兩輪在提交前執行，提交時以 SHA-256 逐一核對相對基準的 10 和 14 份檔案。
以下成本、壓力及瀏覽器數據只屬於 `e6278bb`。Windows 和 Linux 尚待複驗後兩輪變更。

## 環境

macOS 26.7.3（25G342），Darwin 25.6.0 arm64，8 核、16 GiB，Apple Clang 21.0.0、
libc++ 210106、C++23、macOS SDK 26.5、CMake 4.4.4、Ninja 1.13.2、
CPython 3.12.16、Node 24.22.0、Chrome 159.0.8154.113。子 shell 的 FD 軟限為 32,768，
核心每程序 61,440、全機 122,880。程序上限每使用者 2,666、全機 4,000。未改持久系統設定。

<a id="control"></a>

## Control API 1.1

依[交付項目](../control_api/DELIVERY.md)與[測試入口](../control_api/tests/README.md)核對。
除另有標示外，兩組態皆在本機執行。

| 項目 | 實測與判讀 |
| --- | --- |
| C01–C03 | 驗證預設停用、CLI 單次開啟、Param 保存與重啟、跨 App 隔離、舊公告、拆幀與回覆配對。Control 重啟換 MID，原操作仍可查回。16 個 client 送 120 筆請求，第 17 個連線被拒，半幀逾時隔離。首輪 Busy 為 Debug 88 筆、Release 85 筆，會隨排程變化。 |
| C04–C08 | `module.management`、`module.command_reply`、`app.control_replies` 與真實 App 涵蓋兩種 RunMode、Shell／Tcl、結構化回覆、重複操作 ID、滿表、遲回、強制停止與當代退出證據。另用來源及安裝版 client 執行 `app_control.py --module-python`，核對 19 個方法、四種健康狀態、編碼失敗與恢復。 |
| C09–C10 | `message_bus.topic_queries` 在 Bus 層逐頁查 4,360 個 Lazy Publisher，需求依序為 0 → 14 → 0 → 14 → 0。核對訂閱、Ring 及 Journal，離開面板後清空。另驗純訂閱、多發布、專線及遠端匯入。此規模量的是目錄查詢，未經 JSON 傳送 4,360 份正文。 |
| C11–C12 | Param 型別、權限、配置切換及保存失敗，啟動腳本成功、失敗、取消與後續 `srun` 隔離。 |
| C13 | 與 `339aa0f` 交叉驗證，各 22/22。1.0 和 1.1 的 client 與 App 雙向操作，舊 App 未公告的 health 呼叫在 client 端拒絕。Plugin 33／34 混版於 Ready 前拒絕，bootstrap 17／18 混版於匯入使用者程式前拒絕。 |
| C14 | [四種負載與獨立 callback 取樣](#cost)。Release 保持監看連線，另開 600 個短連線逐一握手及查詢，每 100 次等 300 ms 取樣，中央／Control 六次均為 30／14 FD，正常退出。 |
| C15 | 操作表滿載仍可查健康，阻塞命令時可讀取 `holding`。[跨介面對照](#health)另驗主動 Unknown、歷史與換代。 |

Darwin 的 `sun_path` 實測為 104 bytes。以完整 AF_UNIX 絕對路徑的 UTF-8 長度計，
不含結尾 NUL。102、103 bytes 可連線，103 bytes 含中文亦通過。
104 bytes 在 `BindSocket` 拒絕，未見公告，中央仍能服務和正常退出。

<a id="lifecycle"></a>

## Module 生命週期與歷史

- 真實 App 的 4 個運行中 Module 加上 252 個不同操作 ID 的同名拒絕後，兩組態均列出
  256 筆。新名稱 `different` 取得 MID 257 並 Ready，MID 4 的 `status` 仍回 0。
  Manager 另跑到 260 次拒絕，最早歷史淘汰後，原啟動回執仍回 `NameExists`。
- [生命週期測試](../module_system/MODULE_LIFECYCLE_VALIDATION.md)驗證當代退出、舊 MID 隔離及換代。
  各組態各跑兩輪 `churn` 和 `scale`。每輪在建立程序前分批注入 10,000 次配置失敗，
  每千次確認 4 個活躍和 256 筆歷史。另同時啟動 260 個有 PID 的真實 Host，
  逐 MID 核對 260 個回覆均為 42。關閉後無活躍項目或殘留程序群組。
- 首輪約每 200 ms 取樣父程序。第二輪使用全新 HOME，逐一核對 260 個同世代的
  Journal 與 FIFO 名稱，結束時該世代資源登記和 FIFO 均為零。永久前綴標記和具名鎖另計。
  下表兩輪皆有並行工作，父程序取樣峰值不含子程序。

| 組態與輪次 | churn ms | scale 命令中位數／p99 µs | 父程序最高 FD | 父程序最高 RSS bytes |
| --- | ---: | ---: | ---: | ---: |
| Debug 首輪 | 10,173 | 2,805.33／7,135.79 | 1,310 | 19,857,408 |
| Debug 名稱對照 | 6,588 | 1,284.67／2,493.71 | 1,312 | 21,413,888 |
| Release 首輪 | 9,222 | 1,490.12／3,215.42 | 1,310 | 19,120,128 |
| Release 名稱對照 | 8,630 | 2,484.62／6,864.29 | 1,312 | 19,693,568 |

<a id="health"></a>

## Module Health、Graph v5 與搬移 SDK

- [Health 驗收](../module_system/MODULE_HEALTH_PLAN.md)涵蓋寫入中斷、致命故障獨立、
  UTF-8 256 bytes 邊界、拒收截斷與舊版、無可用回報和主動 Unknown、跨頁歷史及換代。
  含 C++、Python 的 Manual 與 FrameworkLoop、Plugin、Control、Shell／Tcl／Socket。
- 前端型別檢查通過，Node VM 11/11。Playwright 1.64.0 以真實 Chrome、原生測試伺服器
  與受控 Graph 回覆各 12/12。另直連搬移 App，MID 4 從 `waiting_for_source` 到
  `source_received`，發布 1、遺失 0。Control、Shell 和 Graph 一致。瀏覽器靜置 1.3 秒
  無背景查詢，手動刷新才更新。停止後節點消失，歷史仍有末筆且 `current=false`，
  MID 5 重新等待。
- 兩組態均安裝並搬移 SDK，C++ consumer 內層各 4/4，App 讀到 `reader_ready`，
  Python 下游兩版均回報 `python_peer_ready`。另在拋棄式副本只改 `config.hpp` 註解，
  重建 `vinc_common` 後配置和雜湊同步更新，重裝與搬移成功。獨立使用 `health.hpp`、
  錯配標頭拒絕、安裝版管理工具各 27/27、CLI 與真實 App 均通過。

<a id="cost"></a>

## Release 成本對照

其他工作結束後依序取樣。Health 每項每輪 30,000 次，取七輪平均值的中位數。
讀取致命狀態、重複回報、切換狀態、取快照依序為 1.685、30.163、43.810、14.257 ns。
每 MID 的診斷映射增加 568 bytes，與 RSS 增量分開計算。

單一連線暖機 30 次，連查同一 MID 的 `module.health` 1,000 次，中位數／p99 為
0.1227／0.2345 ms。暖機後及每 250 次查詢的中央／Host／Control FD 均為 38／18／14，
保留 2 個訂閱者、發布 0。另一輪輪替順序，各方法暖機 30 次、量 1,000 次，含 Python 呼叫與核對。
`module.health`、單 MID 的 `module.list`、`app.info` 中位數／p99 分別為
0.1283／0.2435、0.1425／0.2707、0.1292／0.2582 ms，皆無超過 20 ms 的樣本。

C14 對照 Control 引入前的 `8ee36dd` 和 `e6278bb`。相同 Release 工具鏈與 System Python，
含主程式的部署由 883 檔、23,426,331 bytes 變為 884 檔、25,102,758 bytes。
中央執行檔從 4,697,944 變為 5,083,944 bytes。另以 `--target Vinc --parallel 3`
量得 218.102／102.434 秒。兩次建置的快取及負載不同，不能推論編譯加速。
新版單目標與完整建置大小一致、執行檔雜湊不同。執行期量測用完整建置。

[成本腳本](../control_api/tests/control_cost.py)使用 10 筆暖機、5 秒觀察、200 筆命令。
查詢模式同一連線連查 App、Module 及 Topic 統計，完成 34,902 筆查詢（11,634 個週期），
前 4,096 個週期的中位數／p99 為 423／612 µs。`push + last` 包含兩次往返與格式化。
最後一欄另在隔離副本替換範例 Plugin，於 callback 入口取單調時間與訊息時間戳相減，
觀察窗 1 秒、暖機 10 筆，各組嚴格核對序列 1–200，查詢組同期完成 6,999 筆查詢。

| 模式 | 啟動／退出 ms | 命令 p50／p99 µs | push + last p50／p99 µs | 獨立 callback p50／p99 µs |
| --- | ---: | ---: | ---: | ---: |
| 原版 | 1,413.57／123.99 | 92／240 | 219／666 | 12／31 |
| 關閉 | 734.09／122.49 | 54／161 | 136／414 | 14／58 |
| 啟用閒置 | 1,021.93／124.90 | 46／261 | 105／650 | 16／36 |
| 連續查詢 | 1,384.38／176.20 | 89／139 | 201／260 | 17／68 |

原腳本在 Darwin 未取到資源欄位。額外用 `libproc` 包裝資源讀取，以已知 CPU 時間窗及開關檔案校驗。
100% 代表一個核心。三個取樣點為觀察前、觀察後、工作後。短測無法排除長期洩漏。

| 模式與程序 | CPU % | RSS bytes | FD |
| --- | ---: | ---: | ---: |
| 原版中央 | 2.50 | 13,156,352／13,139,968／13,647,872 | 38／38／38 |
| 關閉中央 | 1.70 | 13,402,112／13,369,344／13,844,480 | 38／38／38 |
| 閒置中央 | 2.61 | 13,664,256／13,664,256／14,155,776 | 43／43／43 |
| 閒置 Control | 0.18 | 7,323,648／7,372,800／7,372,800 | 13／13／13 |
| 查詢中央 | 60.45 | 13,746,176／13,844,480／14,172,160 | 43／43／43 |
| 查詢 Control | 36.66 | 7,356,416／7,929,856／7,929,856 | 14／14／14 |

<a id="python"></a>

## Python 部署的失敗與複驗

1. **原版。** `sdk.multi_app` 的 Second 取消選用 Python 後，`ScriptPeer.py` 消失，
   空的 `modules/python/ScriptPeer/` 仍被探索。App 可正常退出，測試也通過，
   但啟動有 `Python Module failed`，錯誤為 `PythonDiscoveryFailed (60) / DiscoverPython (64)`。
   每組態各取兩份搬移副本，比對 877 個檔案的路徑與 SHA-256，只改有無該目錄，
   交替各跑三次。保留目錄時 6/6 重現，無目錄時 0/6，手動入口內容相同。
2. **目錄所有權。** [部署清單](INSTALL.md#app-ownership)可清除受管的多層空目錄，
   保留既有目錄、手動檔、隱藏檔、修改檔、快取及移除前才加入的資料。
   舊格式、路徑越界及連結反例在清理前被拒。複製失敗後排除障礙再部署能正常退役。
   Control 測試副本每組態核對 880 個檔案，只複製清單內的檔案。
   這版兩個 SDK 測試用環境變數停寫快取。另以實際 App 對照，拿掉停寫設定後，
   一般匯入留下 `__pycache__`，目錄已非空，兩組態各重現一次缺入口診斷。
3. **啟動參數。** 在隔離 Debug 副本保留新斷言，只換回未加 `-B` 的啟動程式，
   `module.python` 如預期報 `Python launch must disable bytecode and preserve bootstrap arguments`。
   還原後重建。最終兩組態額外執行 `module.python`、`module.python_shell`、
   `sdk.owned_files` 各 3/3。兩組態的 Python 選擇各 25 例、登記各 13 例全過，已含在 SDK 測試。
4. **實際啟動。** 測試移除繼承的 `PYTHONDONTWRITEBYTECODE`、`PYTHONPYCACHEPREFIX`。
   SDK 與 App 搬移後及重建後的 `PythonPeer` 都實際匯入 helper，核對 `sys.orig_argv`、
   `sys.flags.dont_write_bytecode`、`sys.dont_write_bytecode`、資源與正常退出。
   更新前檢查 Module 和套件目錄，未新增快取。停用後兩位置均無 `PythonPeer` 或其資源目錄，
   建置位置的手動 `ManualPeer` 仍登記，未被複製到安裝位置。
   Second 依序停用、啟用、再停用，兩位置乘兩組態共 12 次啟動與退出均通過。
5. **既有快取。** 另以 System 和 `--python` 覆寫測試，後者指定重導快取位置。
   同一 helper 均讀到 42，沒有新增本機或重導快取。獨立 Python 在相同目錄確實寫出
   `.pyc`。再經 VINC 啟動及停用後該檔雜湊不變。故意留下快取時，缺入口診斷仍存在，
   乾淨目錄沒有這個診斷。詳見[啟動契約](../module_system/python/README.md#python-bytecode)。

<a id="case"></a>

### 額外檢查 · 同一份來源清單混用父目錄大小寫

送審前在不區分大小寫的 macOS 磁碟另做 CMake 對照，未計入上述 CTest。
以 `add_python_module(peer MODULE_TYPE_NAME Peer SOURCES Peer.py Assets/a.txt assets/b.txt)`
取得 `VINC_PYTHON_MODULE_PATHS`，前綴 `modules/python/Peer/` 後，在同一個空白目的地
依序執行 `vinc_prepare_owned_files`、寫入檔案、`vinc_update_owned_files`，原樣再跑一次。
首輪接受，第二次在複製前拒絕，回報 `Python deployment paths collide by case: modules/python/Peer/assets`，
原清單雜湊未變。使用相同拼法 `Assets/a.txt`、`Assets/b.txt` 時連續兩次通過。
這個案例和跨次部署更改路徑大小寫不同。後續已在首次配置時拒絕混用拼法，見[三平台複驗](README.md#python-parent-case)。

<a id="observations"></a>

## 首輪觀察與限制

- **UI 31411。** 基準版兩組態交錯執行，五種啟動情境曾有非預期 `BindFailed`。
  包含 Release 搬移 Python 的錯誤入口及 ABI 兩種反例、Debug 搬移 Second、
  Debug 外部 C++ App、Release Third。當時有另一組態使用同埠的紀錄，未逐次確認核心層歸屬。
  各自保留原埠與期限分開重跑三次，Web UI Ready 並監聽共 15/15。跨 CTest 程序的隔離仍待處理。
- **Log。** 基準版每組態各有 33 個通過的來源案例印出 58 行
  `ChannelFailed / Receive`（`domain=11 code=5 operation=4 native=0`）。
  兩種 parallel stop 執行檔各組態另跑三輪，將 stdout 和 stderr 導入同一終端比對解構順序。
  正常返回、替換及 loan 共 0/30 出現，callback 拋例外或卡住後受監督終止共 24/24 各一次。
  無法從行數推算遺失筆數，亦未證明與 Windows 10054 同因。[追查項目](../log/README.md#待處理事項)保留。
- **穩定性。** 各組態另重跑 `shell.faults`、`shell.socket`、`shell.integration`、
  `module.process`、`osal.fd_spawn.contention` 三輪，30/30 通過。未重現 Darwin 22 或
  Debug 啟動失敗，未主動製造睡眠。三項調查都保留。
- **基準驗收工具。** Debug 外層計時無權讀取 `kern.clockrate`，同樹重驗建置。
  第一份 SDK 副本的 Kconfiglib 指向外部，改用相同版本實體檔後重驗搬移。
  外部探針更正 104 bytes 應僅拒絕 Control、Shell 唯讀變數、Chrome 指令接收時序及空面板斷言後複驗。
- **目錄修正驗收工具。** Release `sdk.installed_python` 在 306.23 秒通過，外層腳本解析錯誤
  未記下程序退出碼，以原始輸出、JUnit 和 LastTest 核對。額外 Tcl 探針在 `status` 回傳 42
  時中止，改由 `catch` 接住。故障探針另有結尾殘留字串，修正後在新目錄重跑。
  最終 `-B` 版所有正式批次均有退出碼 0、JUnit 和原始輸出。未放寬專案期限。

<a id="replay"></a>

## 重跑

使用對應提交的獨立副本、鎖定的 submodule 和 UI 相依。只在副本的 `apps/vinc/vinc.conf`
選用 `CONFIG_VINC_APP_PYTHON=y`、`CONFIG_VINC_PYTHON_SYSTEM=y`。從副本根目錄執行，
以短路徑、分開的 HOME 和 TMPDIR 避免 AF_UNIX 長度限制。下列為循序重跑方式。

```sh
set -e
root="$(mktemp -d /private/tmp/v34.XXXXXX)"
python="$(command -v python3)"
unset PYTHONDONTWRITEBYTECODE PYTHONPYCACHEPREFIX
ulimit -Sn 32768
for cfg in Debug Release
do
    export HOME="$root/h-$cfg" TMPDIR="$root/t-$cfg/"
    mkdir -p "$HOME" "$TMPDIR"
    cmake -S src -B "$root/$cfg" -G Ninja -DCMAKE_BUILD_TYPE="$cfg" \
        -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DVINC_BUILD_BUS_BENCHMARK=ON \
        -DVINC_TEST_SDK_PYTHON_EXECUTABLE="$python"
    cmake --build "$root/$cfg" --parallel 6
    ctest --test-dir "$root/$cfg" -C "$cfg" --no-tests=error -j 1 -V \
        -R '^(module[.]python(_shell)?|sdk[.](owned_files|multi_app|installed_python))$'
    ctest --test-dir "$root/$cfg" -C "$cfg" --no-tests=error --output-on-failure -j 1
done
```

額外案例見 [Control 入口](../control_api/tests/README.md)及
[churn／scale](../module_system/MODULE_LIFECYCLE_VALIDATION.md)。
本機證據包依上表順序為 `macOS-e6278bb.zip`、`macOS-python-ownership.zip`、
`macOS-python-B.zip`，各含重跑方式、原始輸出與逐項核對。驗證封存後已清理隔離建置與部署副本。
