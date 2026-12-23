# macOS 原生驗收 · Plugin entry 31、Bus v11

2026-12-21 在 Apple M1 Pro（8 核心、16 GiB）驗證 RingBuffer v5、網路協定 v1、
Host、Plugin 與 SDK。macOS 26.7.3（25G342）arm64，Apple Clang 21.0.0、
libc++ 210106、macOS SDK 26.5、CMake 4.4.4、Ninja 1.13.2、CPython 3.12.16、
Node 24.22.0、Chrome 159.0.8154.108。測試 shell 的 FD 軟限為 32,768，
`kern.maxfilesperproc` 為 61,440。未改動全機上限或防火牆。

## 各版首輪結果

| 受測內容 | Debug 完整 CTest | Release 完整 CTest | 當輪失敗 |
| --- | ---: | ---: | --- |
| 合併 #48 的原版 `77ebb0c` | 246/248 | 246/248 | 兩組皆有 `network.transport`、`sdk.python_selection` |
| 分開探索收發端點，對應 `1e3e6b8` | 248/250 | 249/250 | 兩組仍有 Python 選擇斷言，Debug 另有 `module.process` |
| 再修正 Python 選擇測試，對應 `170f5b5` | **250/250**，642.66 s | **250/250**，613.31 s | 無失敗、停用或跳過 |

驗收基準為 `77ebb0cd53c61460b6537a08768bdbae555f5084`。後兩輪在提交前執行。
提交時以 SHA-256 核對七份 Network 檔案與最後加入的 Python 測試，皆與受測內容一致。
增加的兩個 CTest 項目為獨立的 `network.transport.tcp` 和 `network.discovery_failures`。
每輪採用各自的首輪結果，未用重跑覆蓋失敗。

最終兩個組態各以新目錄建置並依序執行，包含 SDK 15/15、Network 與相依案例 10/10、
Shell 12/12、UI 5/5、Recorder 6/6（含安裝版）及 Ribosome 5/5。分類有重疊。
下列額外驗收獨立計算。

- [Ribosome 與 VINC Link v0.2.0](../ribosome/LINK_VALIDATION.md#macos-2026-12-21)
  使用原版，記錄兩種 C++ 標準互讀、標頭雜湊、獨立安裝搬移、桌機 Bridge 和 TCP 成本。
- [VINC to VINC](../network/VALIDATION.md#macos-discovery) 使用 Network 修正版。
  Debug／Release 各自驗證新安裝並搬移的 SDK、三個 C++ App、兩個 Python App、
  純探索、手動端點、斷線與重啟。另建啟用 Python 的來源組態，各通過 8/8，
  含 RPC 與 `examples.user_module`。Vue 型別檢查通過，兩組 Chrome Playwright 各 11/11。
  初次複製來源漏掉 submodule 資訊，fmt 配置失敗。第二次把內附 SQLite 誤認為
  submodule。依 Git 鎖定的九個 submodule 及原附 SQLite 重建後完成驗收。

<a id="python-selection"></a>

## SDK 的 Python 選擇

修正前的[選擇測試](../../../tools/configure/tests/test_python_selection.py)以工具解譯器
`sys.executable` 預測 System 模式的結果。CMake 以 `python3.12` 啟動測試，
PATH 優先找到 `python3`。此機兩個入口指向同一個檔案，但路徑字串不同。
`test_system_skips_directory_candidate` 與
`test_parent_search_settings_do_not_replace_path_interpreter` 因此失敗。
只改用 `python3` 啟動，原測試通過 24/24。保留原 CTest 啟動入口與 120 秒上限，
修正前各 22/24，修正後各 **25/25**。這些子例在完整 CTest 內只占一項。

修正只涉及測試。以獨立 venv 控制 PATH，逐字比對 CMake 選出的完整入口，
保留 symlink 身分。另驗兩套共用基底的 venv，先選 A，交換順序後拒絕沿用 A 的快取，
恢復順序可在原目錄重配。正式 [Kconfig、PATH 與 ABI 規則](../../../tools/configure/README.md)
維持不變。

- 直接使用 `python3`、`python3.12`、中文與空格路徑下的 venv 啟動，皆 25/25。
  第三組另確認外層 PATH 的同名程式未被誤用。2026-12-22 提交前再以 `python3.12` 複驗 25/25。
- 隔離副本逐一注入錯誤，7/7 被攔下。涵蓋入口改名、解析 venv 連結、顛倒 PATH、
  搜尋受 sysroot 干擾、回寫父層 Bundle 設定、跳過損壞映像及移除環境快取保護。
- 兩組 SDK 搬移至含中文和空格的路徑，核對五份 CMake helper 與政策檔雜湊。
  只把測試的 include 指向搬移版，各 25/25。另用
  [installed_python](tests/installed_python) 下游 App 驗證選定 venv A、拒絕 B、換回 A 後
  建置及安裝。再搬移 App，由 A 匯入 binding 並往返讀回 `SdkPacket` 的值 123。
  此輪未另跑完整 `installed_python.cmake` 多程序流程，也未啟用選配 `sdk.multi_app`。

<a id="module-process"></a>

## Debug 偶發失敗

僅修改 Network 的 Debug 首輪在 [module_tests.cpp](../module_system/tests/module_tests.cpp)
的 `type adapter starts and waits` 失敗，同次出現
`Log shutdown diagnostic: domain=11 code=5 operation=4 native=0`。
以原設定單獨連跑三次通過（12.06、12.09、12.29 s），最終兩組全套也通過。
該目標的連結指令未列出 Network。沒有證據可將失敗歸因於 Network、Log 或負載，
也未改動此案例。[後續調查](../module_system/README.md#macos-process-start)保留原期限。

## 重現方式

先依 [SDK 安裝條件](INSTALL.md) 準備固定版相依、Web 套件與工具。
從專案根目錄執行，使用全新的外部建置目錄。每個組態以獨立 HOME 跑完整測試。

```sh
set -e
work=$(mktemp -d /private/tmp/vinc-entry31.XXXXXXXX)
ulimit -Sn 32768
export PYTHONDONTWRITEBYTECODE=1
for cfg in Debug Release
do
    build="$work/$cfg"
    cmake -S src -B "$build" -G Ninja -DCMAKE_BUILD_TYPE="$cfg" \
        -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    cmake --build "$build" --parallel 6
    mkdir "$work/home-$cfg"
    HOME="$work/home-$cfg" CMAKE_BUILD_PARALLEL_LEVEL=4 \
        ctest --test-dir "$build" -C "$cfg" -j 3 --timeout 360 --no-tests=error \
        --output-on-failure --output-junit "$work/$cfg.xml"
done
python3.12 -B tools/configure/tests/test_python_selection.py -v
```

如需獨立複驗，使用 `ctest --test-dir "$build" -C "$cfg" -R '^sdk[.]python_selection$' -V`。
保留原始 XML 與首次失敗輸出後，依[專案清理規則](../../../AGENTS.md#build-artifact-cleanup)
退役該次測試目錄。Windows、Linux／WSL 尚須在相同修正上複驗。
