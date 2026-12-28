# Socket Shell 故障注入與 macOS 複驗

2026-12-24，Apple M1 Pro，macOS 26.7.3 arm64，Apple Clang 21.0.0，libc++ 210106，
SDK 26.5，CMake 4.4.4，Ninja 1.13.2，FD 軟上限 32,768。
[專線 Topic 完整回歸](../message_bus/DEDICATED_TOPICS_VALIDATION.md#macos)在 `197d58e` 暴露失敗。
複驗的 [fault_tests.cpp](tests/fault_tests.cpp) 與提交 `e782c4a` 一致。
此變更只調整測試，沿用 [Socket Shell 隔離政策](SOCKET.md#容量與生命週期)和
[OSAL 非阻塞契約](../osal/SOCKET.md#非阻塞操作與等待)。

## 首敗與定位

Release 全案在 `accept existing client` 失敗。單跑 30 次，Debug、Release 各 29/30。
接著以原始程式及加 Clang 分支計數的建置追查，合計 708 次，681 次通過、
16 次 Session 斷言、9 次逾時、2 次連線重設。不同建置與並行度的樣本不能用來推算產品故障率。

| 症狀 | 可獨立核對的觀察 |
|---|---|
| Session 斷言 | 11 份有計數的失敗加上 1 份獨立試跑都只呼叫一次原生 `accept`，收到 `EAGAIN` 後進入 `WouldBlock`，新增 0 個 Session。當時尚未注入故障，也沒有資源協調器取得失敗。 |
| Poller 測試停在等待 | 9 次中有 3 份可用的連續計數。替換 Poller 前未建立 Session，`advance_session` 和 `modify` 都沒執行，分別重等 1,374、1,381、1,380 次才被 CTest 終止。 |
| listener 隔離 | 兩次都在第 5 次 connect 查到 Darwin 54（`ECONNRESET`）。此時已走到故障注入關閉 listener 的分支。原測試允許 worker 在第二個 client 尚未完成 connect 前關閉 listener。 |

第一次斷言與 Poller 逾時共用同一個錯誤假設。測試建立沒有 worker 的伺服器，
手動呼叫一次 [Impl::accept()](src/socket_shell.cpp) 就假定已建立 Session。
若本輪尚無可接的連線，處理函式仍可正常返回。正式 worker 會繼續監看 listener。

## 受控案例

- 準備階段共用原有 4 秒絕對期限。只處理該 listener 的可讀事件，核對唯一 Session、有效 socket、
  註冊及對端位址。首次 `WouldBlock` 可以重試，持續無進展必須到期，`InvalidArgument` 第一次就須回報。
- 替換 Poller 後，舊註冊必須在進入等待前產生 Shell `SocketFailed/RegisterSocket` 與 OSAL
  `NotFound/RegisterSocket` 原因鏈，關閉 listener、清空 Sessions，框架不要求退出。
- 真實 worker 第一次就緒時收到一次 `WouldBlock`。同一註冊須再次可讀，只用原連線取得歡迎提示、
  執行 `help`，故障數維持零。資源不足案例直接比對兩次接納嘗試的時間差及退避下限。
- 等既有 client 讀完提示，再讓第二個 client 觸發故障。worker 到達 hook 且第二個 connect 完成後，
  才放行 `InvalidArgument`。核對唯一故障、既有 client 仍可執行 `help`，並驗證 worker 存活和退出。
  失敗離開作用域時，守衛清除注入並喚醒等待中的 worker，伺服器再回收執行緒。

## 修復後結果

| 測試 | Debug | Release |
|---|---:|---|
| Shell 全組 | 8/8 | 首輪 7/8，重跑 8/8 |
| OSAL 全組 | 53/53 | 首輪 52/53，重跑 53/53 |
| 四項對照，各連跑三次 | 12/12 | 首輪實跑 10/11，重跑 12/12 |
| 並行第一輪，每組態四組各 30 次 | 120/120 | 119/120 |
| 並行第二輪，相同條件 | 120/120 | 119/120 |
| 並行第三輪，各組態在獨立清醒時段執行 | 120/120 | 120/120 |

三輪並行合計 **718/720**。三種原始症狀均未再出現。最後兩個批次各約 17.7 秒，
逐筆比對起訖時間與單調時鐘，未跨系統睡眠。這是修復後的分組驗證，未重跑 267 項完整 CTest。

Release 的 `osal.process_output` 逾時 903.25 秒，單項連跑 5/5。
`shell.integration` 首輪逾時 302.42 秒，單項複驗第 3 次又逾時 903.72 秒。
四項對照中 `shell.socket` 第 2 次逾時 770.14 秒，`until-fail` 因而未跑該項第 3 次。
四次逾時均與系統睡眠重疊。後續全組與對照分批通過，沒有延長 CTest 期限。

<a id="open"></a>

## 仍待釐清

- 舊基準 `c2855d4` 在 60 對交替試跑的第 15 對收到 `ConnectSocket ← QuerySocket`、
  Darwin 22（`EINVAL`）。當時缺少 client 身分，此後未重現。若再發生，保留連線角色、
  listener 狀態及原始錯誤鏈，與本輪 Darwin 54 分開追查。
- 並行前兩輪 Release 各一次在 `test_worker_isolation` 的 `wait_started()` 收到
  ModuleSystem `Timeout`（19），操作 `WaitRunning`（6）。分別為第 2 組第 26 次與第 3 組第 9 次。
  兩次都跨約 15 分鐘的睡眠。電源紀錄只能確認時段重疊，仍需比對 Host 啟動、Ready 和等待期限。
  不與既有的 [Debug module.process 問題](../module_system/README.md#macos-process-start)合併歸因。

<a id="replay"></a>

## 重現方式

以下在 macOS 專案根目錄執行。`OUT` 指向獨立建置根目錄。保留各次輸出，
另在 Windows、Linux 同一版分別複驗 Debug、Release 的四項對照。

```bash
set -eu
: "${OUT:?set OUT to a fresh absolute directory}"
ulimit -Sn 32768
for cfg in Debug Release; do
  b="$OUT/$cfg"
  cmake -S src -B "$b" -G Ninja -DCMAKE_BUILD_TYPE="$cfg" \
    -DBUILD_TESTING=ON -DVINC_BUILD_APPS=OFF -DVINC_INSTALL_SDK=OFF
  cmake --build "$b" --parallel 6 --target framework/shell/tests/all framework/osal/tests/all
  ctest --test-dir "$b" -C "$cfg" -j 1 --no-tests=error -R '^(shell|osal)[.]' -V
  ctest --test-dir "$b" -C "$cfg" -j 1 --no-tests=error --repeat until-fail:3 \
    -R '^(shell[.](faults|socket|integration)|osal[.]fd_spawn[.]contention)$' -V
done
```

並行對照直接在各組態的 `framework/shell/tests` 內執行
`./shell_fault_tests "$PWD/libshell_process_helper.so"`。四個執行組各自使用獨立 `HOME` 和
`TMPDIR`，每組依序啟動 30 個程序，每次上限 30 秒。記錄組別、序號、PID、退出值、輸出及時間，
並比對系統睡眠紀錄。不要把四個程序當成同一程序內的四個執行緒。
