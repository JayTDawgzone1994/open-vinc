# SDK 安裝與 App 部署驗收

<a id="cmake-preflight"></a>

## macOS 的 CMake 工具鏈與 App 路徑預檢（2026-12-30）

**Debug、Release 各通過 15/15 項指定 CTest。** 另以七版 CMake 做 60 項對照，
再以搬移 SDK 跑 20 項路徑案例，全數符合預期。下列通過數包含正確拒絕的反例，
複驗不重複計數。這輪涵蓋 [#65 的非 MSVC 回歸](#msvc-link-utf8)，未執行 Windows LINK、
WSL 或全專案 CTest。

- 基準為 `58b3aa77cc64a1613cd5de198eca75c47065e347` 加本輪 8 個程式與測試檔。
  提交前核對最終檔案與驗收副本相同。相對基準的 `git diff --binary` 排除文件後，
  SHA-256 為 `640265eff758decce3c802ddd85236079a7e7d00773ffbdf8b5d335aa28c7a70`。
- Apple M1 Pro、8 核、16 GiB、macOS 26.7.3 arm64、APFS、FD 軟上限 32,768。
  Apple Clang 21.0.0、libc++ 210106、macOS SDK 26.5、Ninja 1.13.2、CPython 3.12.16。
  CMake 4.4.4 分別乾淨建置與匯出兩份 SDK。搬到含中文與空格的前綴後，
  各 1,299 個檔案的 SHA-256 全部相符。

### 七版 CMake 對照

原始失敗見 [修正前的 macOS 驗收](https://github.com/JayTDawgzone1994/open-vinc/pull/69)。
Apple Clang 直接使用 `-std=c++2b` 和 `-std=c++23` 均得到 `__cplusplus=202302`，
但舊版 CMake 可能無法替該編譯器選用旗標。原先來源在宣告目標時失敗，
SDK 則晚至 `CheckSdkAbi.cmake` 的 `try_run` 才失敗。修正後依
[Common 工具鏈規則](../common/README.md#build-toolchain-policy)統一判定。

| CMake | 每個組態的來源配置與搬移 SDK 查找結果 |
| --- | --- |
| 3.20.6 | 依既有 3.21 下限拒絕 |
| 3.21.0、3.21.6、3.22.3 | 先報 CMake 版本、AppleClang 版本及缺少的 `cxx_std_23`，提示升級或更換工具鏈 |
| 3.21.7、3.22.4、4.4.4 | 來源配置成功，外部消費端通過 ABI 探測，可連結並執行 |

1. 各版用獨立 Ninja 目錄配置 `src`，啟用 `VINC_INSTALL_SDK`，關閉 `BUILD_TESTING`
   和 `VINC_BUILD_APPS`，兩組態共 **14/14**。舊版只驗來源配置及下游使用。
2. 另以啟用 CXX 的空白外部專案指定搬移後的 `vinc_DIR`，分開跑
   `find_package(vinc CONFIG QUIET)` 和 `REQUIRED`，共 **28/28**。
   16 次拒絕皆未探測 ABI 或匯入目標，`QUIET` 可讀取原因，`REQUIRED` 中止配置。
   12 次成功均執行原生消費端。另在拋棄式 SDK 副本改動預期 ABI 指紋，
   確認功能檢查通過後仍會拒絕不相容的 ABI。
3. 3.21.7 與 3.22.4 會將 `/private/tmp` 改寫為經過連結的 `/tmp`。
   原先連結完成後才報 `Refusing link or junction: /tmp`。現在新目錄與既有部署
   共 **8/8** 在配置時同時列出 `Build plan` 和 `App output`，未產生建置規則或新部署。
   四份既有部署各 941 個項目，含 `extensions/`、`vinc_data/`，前後名稱、權限、
   inode、修改時間和檔案內容均不變。
4. 取 `tests/installed_application` 在含中文與空格的路徑建置 PackageApp。
   3.21.7、3.22.4 各用無別名實體位置強制回應檔，4.4.4 各跑預設、強制回應檔及
   加入觀察用 launcher 三種模式，合計 **10/10**。均未注入 VINC 的 MSVC launcher。
   強制模式各有 16 份無 BOM 回應檔，入口引用 29 份 SDK 靜態庫。
   觀察組每組態 7 份連結回應檔的內容、inode 和修改時間均未改變。
   每案核對 872 個受管檔案。移開來源、SDK 和建置目錄後，從無關目錄啟動搬移 App，
   驗證自訂預覽、Graph 健康、兩個 Host、Recorder 與正常退出。

### 部署路徑與回歸重跑

依[建置與匯出步驟](#重現與對照)的第 1、2 步，在隔離副本選 System Python，完整建置後在
各組態目錄循序執行下列選測。各組態的 SDK 測試使用獨立位置。

```sh
ctest -j 1 --no-tests=error --output-on-failure \
  -R '^(common[.]toolchain|sdk[.](owned_files|msvc_link|installed_consumer|installed_application|consumer|package_inventory|license_inventory|configuration|python_selection|python_module_registration|app_selection|license_deployment|installed_python|external_consumer))$'
```

- 兩組態均首跑 15/15。`sdk.msvc_link` 含 6 個腳本測試。`sdk.owned_files` 內
  34 個通過，1 個 Windows 執行檔占用案例略過。搬移 App 的訊息從 41 更新至 42，
  核對自訂預覽、`reader_ready`、實際 UI 埠與正常關機。Python 兩版均核對中央、
  Native、Python 三個 PID、RPC、Param 重啟、`python_peer_ready` 與 Bus 清理。
- 另依[受管路徑契約](DEPLOYMENT.md#app-paths)在外部 PackageApp 副本以
  `vinc_set_app_output_directory()` 覆寫輸出為 `${CMAKE_CURRENT_BINARY_DIR}/成品 位置/$<CONFIG>/PackageApp`。
  在配置前分別將 `PackageApp_generated`、`成品 位置` 或兩者設為指向測試目錄的連結。
  每組態 **10/10**，涵蓋只阻擋計畫、只阻擋輸出、兩者同時阻擋、
  晚設有效輸出、配置後替換輸出或計畫為連結、還原建置、`--prefix` 與 `DESTDIR`
  連結拒絕及實體 `DESTDIR` 安裝。逐案核對受影響的收據、成品與外部檔案。
  掛載點分支以模擬清單測試，[Data 卷及安裝器鎖檔](#macos-followup)仍獨立追蹤。
- 主輪後調整預檢失敗提示和三個訊息斷言。重新匯出 SDK，兩組態重跑
  `sdk.owned_files`、`sdk.installed_application` 的原測試命令、七版矩陣和路徑案例。
  初次跨匯出比對時 32 份靜態庫的雜湊不同。逐位元組核對兩組態，差異均限於
  `ar` 首成員的 12 位元組時間戳欄位。每次搬移仍比對完整檔案，未排除時間戳。

<a id="msvc-link-utf8"></a>

## Windows SDK 中文路徑與 LINK 回應檔（2026-12-30）

[Issue #65](https://github.com/JayTDawgzone1994/open-vinc/issues/65) 的對照基準為
`ca434412`，其來源樹與 v0.3.2 相同。修正後的結果來自本輪工作樹。測試使用隔離的
SDK 匯出目錄。實作範圍見 [Common 的連結規則](../common/README.md#msvc-link-response)。
後續的 macOS 原生對照見 [CMake 與部署預檢複驗](#cmake-preflight)。

| 環境 | 工具鏈 |
| --- | --- |
| Windows x64 10.0.26300，系統字碼頁 950，終端機 UTF-8 | MSVC 19.51.36257，Windows SDK 10.0.26100.0，CMake 4.3.2，Ninja 1.13.2，Python 3.13.12 |
| WSL2 Ubuntu 24.04.5 x86-64，ext4 | GCC 13.3，GNU ld 2.42，CMake 3.28.3，Ninja 1.11.1，Python 3.12.3 |

兩組在同一台 Ryzen 7 5700X3D 上執行。以下為針對性驗收，不代表完整專案回歸。

### 重現與對照

1. 以 Ninja 配置 `src`，啟用 `VINC_INSTALL_SDK`、`BUILD_TESTING`，指定組態和
   `VINC_TEST_SDK_PYTHON_EXECUTABLE`。建置 App、SDK 靜態庫及 `vinc_ribosome_sdk`。
2. 用 `cmake --install <build> --component VincSDK --prefix <prefix>` 匯出到乾淨目錄。
   每個前綴使用獨立的外部消費端建置目錄。用 `-Dvinc_DIR=<prefix>/lib/cmake/vinc`
   指向該版 SDK。下游範例為 MMDD 提供的 TopicLab，版本庫內可重跑 `sdk.installed_application`。
3. 在 Windows 使用足夠長的庫路徑，執行 `cmake --build <consumer> --target TopicLab -- -d keeprsp`。
   核對 `CMakeFiles/TopicLab_vinc_entry.rsp` 實際引用的 SDK 靜態庫和原始位元組。
   沒有觸發回應檔的短路徑成功，不能證明這項修正。

原版同一批物件與靜態庫，入口回應檔使用無 BOM 的 UTF-8 時，中文庫路徑可重現
31 行 LNK2019 和結束碼 1120。僅在回應檔副本前加入 `EF BB BF` 即可連結。
另一種布局讓物件路徑也含中文，PackageApp 回報 LNK1181。以獨立的原生 LINK 和
改名後的 Windows SDK 靜態庫重播，排除了 VINC 程式庫內容及編譯選項的差異。

使用同一份未修改的 TopicLab 及一般 Windows Release 建置命令，三組各自重新匯出 SDK。
所有入口回應檔都保留 Ninja 原始內容，各含 30 個 SDK 靜態庫引數。三組都產生
4,986,368 bytes 的執行檔。下表各組的路徑長度與下游原報告不同。

| SDK 前綴 | 原版對照 | 修正後入口回應檔 | 修正後連結 |
| --- | --- | ---: | --- |
| ASCII | 通過 | 4,320 bytes | 通過 |
| ASCII 加空格 | 通過 | 4,380 bytes | 通過 |
| 中文加空格 | 失敗 | 4,500 bytes | 通過 |

### 最低版本與隔離

Windows 實測官方 CMake 3.21.0。Ninja Release 及 Ninja Multi-Config 的 Debug／Release
各驗證 ASCII、中文可執行檔和子目錄 Module DLL，9 次連結均成功，既有 launcher 保留。
另在 4.3.2 驗證既有 launcher 依組態展開為空值。首輪出現 WinError 87，修正後同案通過。
六個 Python 單元測試檢查已標記檔案、無關引數、不同 linker、無效編碼、平行副本與錯誤清理。

在外部 PackageApp 驗證時另發現，3.21.0、3.21.7 的 Windows 組建會在中文 SDK 的
`file(REAL_PATH)` 中止。3.21.0 的短中文路徑也失敗，等長英文對照成功。獨立
`cmake -P` 重現後，訊息目錄改用 `get_filename_component(... REALPATH)`。
3.21.0 已從含中文與空格的 SDK 配置、建置並安裝外部 Release App，入口回應檔
5,079 bytes，含中文靜態庫路徑。啟動後核對預覽、健康與正常關閉。3.21.7 另驗配置成功。
SDK 本身由 4.3.2 匯出。WSL 在這項最後調整後
另跑新舊腳本各 4/4，中文路徑、符號連結去重、不同目錄及錯誤輸入結果一致。

### Windows 與 Linux

- Windows Debug／Release 各通過 9 項 Common／SDK 回歸與搬移 App。搬移測試在初次安裝、
  更新與外部腳本啟動時檢查 Bus、Recorder、自訂 UI 解碼、健康、日誌及正常停止。
  另驗證 `sdk.installed_python` 的搬移、Bus／RPC／Param、錯誤 ABI、修復、停用及重新啟用。
  Debug 641.24 秒、Release 複驗 686.12 秒，兩組皆通過，合計各 11 項。
  工具測試分開執行 Git 子模組案例與其餘測試，合計 116 通過、25 略過。首次將測試暫存
  放在版本庫內及其後同程序執行的 Git 環境失敗分開保留。
- WSL Debug 15/15、Release 14/14。完整 `sdk.installed_python` 僅跑 Debug，861.02 秒。
  Debug 首輪少建 `vinc_ribosome_sdk`，三個安裝測試在匯出時中止，補建後通過。
  兩組態均以中文空格 SDK 驗證 TopicLab 的正常與強制回應檔建置、安裝。正常連結未用
  回應檔，強制模式各產生 16 份且全部維持無 BOM，入口各引用 29 份 SDK 靜態庫。
  每份已安裝的程式和其建置輸出雜湊一致。

### 首敗與限制

- Windows Release 首輪連結後，搬移 App 因 31411 已有監聽者而無法完成預覽。測試現在
  逐次選用埠並核對實際 UI 監聽狀態與預設值。正式服務埠與使用者設定不變。
- 另一項 `sdk.installed_python` 在 Windows Release 首次執行 354.14 秒後未通過。
  revision 42 的中央、NativePeer、PythonPeer 各有不同 PID。UI 綁定失敗後，關機等待
  訊息另印 UI 的 PID，測試比對所有 `PID=` 而得到第四筆。這項測試沒有調整斷言或期限，
  原條件重跑通過，仍須將三個角色的 PID 和收尾診斷分開。
- 強制 Windows 所有 Ninja 命令使用回應檔，會使 `cl.exe` 的中文標頭路徑在連結前觸發
  C1083。另在 CMake 3.21.0 驗證含中文來源的 Python Module 註冊時發現配置中止，
  3.21.0 與 3.21.7 的獨立 `cmake_path(NORMAL_PATH)` 及 `cmake_path(IS_PREFIX)`
  對照也會中止。這些輸入不經 LINK。4.3.2 的註冊測試通過，詳見 [SDK 待辦](README.md#待處理事項)。
- 本輪沒有 macOS 原生結果。TopicLab 驗證到連結或安裝，執行與通訊由 PackageApp 驗證。

## 部署交易與檔案名稱

Unicode 路徑與復原的驗收分為 [macOS 原生測試](#unicode-macos)和
[Windows、Linux 合併後複驗](#unicode-windows-linux)。前段保留部署改版時的基準與測量。

## Windows 與 WSL 部署改版

基準為 `86c75c6`。2026-12-28 在同一部 Ryzen 7 5700X3D（16 邏輯處理器）執行隔離驗收。
新版指本輪工作樹，沒有套用到系統 SDK。行為定義在[部署契約](DEPLOYMENT.md)，
下列測量包含開發中的中間版本，不能拿來替其他提交或平台背書。

| 環境 | Windows x64 | WSL2 Ubuntu 24.04.5 x86-64 |
| --- | --- | --- |
| 平台／標準庫 | Windows 11 build 26300，MSVC 19.51.36257，STL 14.51.36231，Windows SDK 10.0.26100.0 | Linux 6.18.58.1，GCC 13.3，libstdc++ 13，glibc 2.39，原生 ext4 |
| CMake／Ninja | 4.3.2／1.13.2 | 3.28.3／1.11.1 |
| CPython／Node／npm | 3.13.12／24.19.0／11.17.0 | 3.12.3／24.19.0／11.17.0 |

使用同版 Git submodule 與 UI 鎖檔。WSL 首輪複製尚未完成就開始配置，缺少 toml++。
補齊、核對來源後重建。建置樹、SDK、App、測試資料均置於本輪專用位置。

## 如何重驗

1. 準備[建置環境](../../../tools/README.md)。在獨立來源副本的 `apps/vinc/vinc.conf`
   啟用 `CONFIG_VINC_APP_PYTHON=y`、`CONFIG_VINC_PYTHON_SYSTEM=y`，將對應的 Python
   放在 PATH 第一位。下方的 `<python>` 表示該執行檔的絕對路徑。Windows 用 x64
   開發者命令列與 UTF-8。兩種組態各用不同建置樹，SDK 與 App 選乾淨位置。
2. 執行下列命令。先列舉測試，確認包含 `sdk.multi_app` 和 `sdk.installed_python`。
   同一台機器上依序跑各組態的 App 測試，避免測試間共用埠。另用獨立的一鍵安裝目錄測試
   首裝、拒絕更新及確認更新。這條入口不建測試。

```sh
<python> -B -m unittest discover -s tools/tests -v
<python> -B build.py --install-vinc-sdk --sdk-root <sdk> --build-dir <producer> --no-register
cmake -S src -B <build> -G Ninja -DCMAKE_BUILD_TYPE=<config> -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DVINC_TEST_SDK_PYTHON_EXECUTABLE=<python> -DPython3_EXECUTABLE=<python>
cmake --build <build>
ctest --test-dir <build> -C <config> -N
ctest --test-dir <build> -C <config> -j 3 --no-tests=error --output-on-failure
```

## 反例與目前的檢查

| 重構前實測 | 新版如何檢查 |
| --- | --- |
| 兩平台的 Demo 首次建置清單缺少 EXE 摘要。只修改內嵌 Tcl 後重新連結，清單仍記著前一份 EXE 的摘要。 | 先連結後發布。`sdk.multi_app` 比對建置與安裝的完整清單及兩個主程式的實際摘要。 |
| 混用 `Assets/a.txt`、`assets/b.txt` 首次成功，原樣再建才失敗。一致拼法兩次成功。 | `sdk.python_module_registration` 首次配置即拒絕，保留一致拼法對照。另見 [Mac 舊版重現](MACOS_ENTRY34_VALIDATION.md#case)。 |
| 隔離副本中，寫入第一個 Python 入口後移除下一個來源。失敗後直接停用仍有 Peer.py，先重試再停用才消失。 | `sdk.owned_files` 注入寫入後失敗及程序中止，直接換計畫，不留已取消的入口。 |
| Peer.py 的落點是目錄，舊版成功寫出 Peer.py/Peer.py。 | 同一測試確認任何正式替換前拒絕，保留原檔與目錄內容。 |
| 只在建置後改動 .py，兩平台都安裝了未建置的來源。 | 兩平台的新 Demo 都安裝最後一次建置的版本。改動或增加受管成品則拒絕安裝，重建可修復。 |

`sdk.owned_files` 沿用測試名稱，由 [Python 測試](tests/test_app_deploy.py) 取代舊 CMake
兩階段助手的人工目錄登記案例。涵蓋路徑和檔案型別衝突、清單越界、同目的地互斥、
保護資料、暫存失敗、主程式撤下、資源替換、入口已可見、提交後及復原途中再次中斷。
首輪曾將自己的清理標記誤判為舊格式。修正後只在已提交的清理狀態接受該標記，重新驗證成品再回收。
程序中止不代表斷電保證。

另以實體 SDK 匯出副本逐一移開 Tcl init.tcl、UI index.html、Ribosome 模板、NOTICE，
兩平台各四案均拒絕，還原後通過。以真實 Vinc 啟動，待復原、缺所有權、缺清單各自
回傳 1 並指出檔案。已安裝的正式 SDK 和 CMake 使用者登記未作為測試目的地。

## 安裝與更新驗證

- Windows 和 WSL 皆用 `build.py --install-vinc-sdk` 在隔離目錄首裝、拒絕更新、確認替換。
  使用 `--no-register`，不變更使用者登記。拒絕後原紀錄逐位元組相同。確認後新部署器
  與來源相同，驗證正式位置的探針通過。更新檢查涵蓋取消、提交前復原及提交後繼續清理。
- 將 SDK 搬到含空白和中文的路徑，隱藏產生端建置樹，移除 SDK 檔案寫入權限
  （WSL 也移除目錄寫入權限）。外部 `Standalone` 指定自訂輸出位置，建置與安裝的
  目錄及檔案 SHA-256 相符。加入不存在的連結相依後，連結如預期失敗。
  兩平台都確認前次交付的 App 和搬移後的 SDK 內容保持原樣。
- 一鍵安裝與直接 CMake 匯出原先可同時取得空目錄的寫權。現以
  `.NAME.install-lock/.vinc-export.lock` 互斥，已驗兩個方向。另重現並修正
  `[v1]` 落點漏見既有檔、UI 索引遺漏或重複資源、編譯後更動 `config.hpp` 仍通過。
  WSL 原本可能阻塞於開啟 FIFO，現先確認既有鎖檔及 profile 是普通檔。
- Windows 在修正前另有四個負例失敗。安裝到資源來源樹會污染下次建置，跨實例的待復原紀錄
  可能在拒絕前改檔，額外的空 Python 目錄和未列入 UI 清單的 JS 可能被忽略。
  現在會拒絕這四種情況，復原時先驗身分及全部待還原內容，再改檔。
  `sdk.owned_files` 包含 18 案，Windows 全過，WSL 通過 17 案，跳過 Windows 專用鎖檔案例。
  Windows 無 symlink 建立權限，以實際 junction 驗證拒絕跨界。WSL 使用真實 symlink。

## 測試紀錄與限制

工具測試各 138 項。Windows 通過 114、跳過 24，WSL 通過 115、跳過 23，均無失敗。
其中安裝器 42 項，兩平台分別通過 38 和 41 項。跳過的項目未計入通過。
Windows 首輪工具測試建立暫存 Git 倉庫時因外層 `GIT_CONFIG_VALUE_0` 缺值而失敗，
改在測試子程序設定 `GIT_CONFIG_COUNT=0` 後重跑，未修改 Git 設定。

Windows Release 一般回歸首輪 259/262。三項 Shell smoke 在 `OpenInstance` 收到
Win32 33，與搬移測試 `shell.console` 同時使用 `open-vinc`。將後者加入原本的
`vinc_shell_app` CTest 資源鎖，保留 Runtime 的同名排他檢查和測試期限。
四項 Shell 與 `sdk.owned_files` 以 `--repeat until-fail:3` 重新執行，15/15 通過。
Windows Debug 的完整並行回歸亦通過。WSL 無 Windows 主控台案例，另重跑 12/12 通過。

| 平台與組態 | 一般回歸 | 外部及安裝式 SDK | 通過的不同 CTest 案例 |
| --- | ---: | ---: | ---: |
| Windows Debug | 262/262 | 8/8 | 270/270 |
| Windows Release | 259/262，3 個失敗案例修正後通過 | 8/8 | 270/270，含重跑 |
| WSL Debug | 271/271 | 8/8 | 279/279 |
| WSL Release | 271/271 | 8/8 | 279/279 |

測試採一般集合與八項外部／安裝式 SDK 集合分跑。Release 先執行，驗證期間補強的檢查
以針對性重跑和 Debug 整合覆蓋。原生 macOS 另見[後續驗收](#unicode-macos)。
兩份測試副本對工作樹核對 55 個程式、建置和測試檔，正規化換行後的摘要一致。
成品則使用檔案原始位元組核對，沒有換行轉換。

八項包含 `sdk.system_apps`、`sdk.multi_app`、`sdk.installed_python`、
`sdk.installed_consumer`、`sdk.installed_recorder`、`sdk.installed_publisher_defaults`、
`sdk.installed_application`、`sdk.external_consumer`。前兩種系統與多 App 組裝、
Python 選取與停用、獨立外部專案都在測試範圍內。搬移後的 `PackageApp` 透過 HTTP
驗證圖與自訂訊息預覽、實際寫入 Bag，並以搬移後的 Control client 控制 App。
`sdk.installed_application` 整項測試 Windows Debug／Release 為 111.16／139.62 秒，
WSL 為 73.33／83.61 秒。未放寬既有 180 秒單步期限。

**額外搬移。** 兩平台、兩組態各將 `VincApp_Vinc` 安裝到空白位置、搬至含中文與空白的
目錄，加入 `extensions/python/rpcPython/rpcPython.py` 及實際編譯的快取，再重裝同一個 App。
暫時移開來源副本、建置樹和該次測試的 SDK，從另一工作目錄啟動兩次。核對 Tcl
`::vinc::app_dir`、參數保存與重啟、UI、Recorder idle、限制於 loopback 的 Network
以及 C++ 與 Python 互相呼叫 RPC，兩個方向均回傳 `x=42`。確認正常退出、保留原快取、
不新增位元組碼，且啟停前後的受管內容雜湊相同（Windows 每份 885 個檔案，WSL 884 個）。
另將上述成品交給 `app_control.py --module-python <python>`，四案都驗證 19 項操作、
兩次 App 啟動、Module Health 與實際發布。此測試不含跨實體主機通訊。

本機證據包為 `build/sdk-deploy-20261228.zip`，包含原始失敗、JUnit、部署清單、
成本對照與補充探針。它不隨原始碼或 SDK 交付。重驗使用前述步驟與儲存庫內的測試。

## Release 成本

外部 Demo 啟用系統 Python、選入一個 Module 與文字資源，使用內嵌 Tcl。五路並行建置。
每格為單輪舊版 → 新版秒數。計時包含其他同機工作的干擾，兩輪負載不相等。
特別是新版同時在兩個平台建置完整框架，不能用整體秒數估算穩定加速比。

| 工作 | Windows | WSL |
| --- | ---: | ---: |
| 直接匯出開發 SDK | 2.561 → 13.366 | 0.303 → 0.673 |
| 初次建置 App | 113.641 → 191.387 | 81.974 → 160.882 |
| 無變更建置 | 77.376 → 49.198 | 60.950 → 202.549 |
| 單檔 Python 更新 | 79.140 → 41.246 | 62.970 → 101.627 |
| 改內嵌腳本後建置 | 96.566 → 51.012 | 67.099 → 81.799 |
| 首次安裝 App | 42.571 → 8.910 | 6.412 → 0.986 |
| 更新已安裝 App | 271.323 → 0.983 | 6.565 → 0.353 |

Ninja 紀錄中的**部署命令本身**，依序為初次、無變更、單檔、重連結。
舊命令執行時主程式尚未連結，新命令包含主程式。舊腳本逐檔執行
`cmake -E copy_if_different`，新腳本每次發布只執行一個 Python，不再逐檔開程序。

| 平台 | 舊版秒數 | 新版秒數 |
| --- | --- | --- |
| Windows | 45.038、40.415、41.562、40.869 | 23.934、0.818、0.974、1.021 |
| WSL | 6.581、6.675、6.794、8.397 | 2.086、2.718、0.279、0.267 |

無變更時仍會執行 Ribosome 並編譯依賴生成標頭的程式。Windows 連結器在這輪產生了五份內容有變
的檔案，共 6,351,323 bytes。WSL 同輪沒有改寫。修改 Python 後，兩邊各多寫一個檔案。
這些數字不含部署紀錄。沒有調整訊息生成政策。另一次 Windows 替身初測在高並行負載下
處理完整 Tcl 樹超過 90 秒，縮減試件通過，這不能取代正式成品測試。

固定已建置的 Demo，另以同一份清單直接連續安裝。暫存峰值按切換前全部新增檔、紀錄
與撤下的舊檔大小計算，包含同卷改名的備份，不代表額外磁碟配置量。檔案數和複製量不含部署紀錄。

| 平台 | 初裝檔數／bytes | 初裝暫存峰值 bytes | 原樣重裝 | 缺 NOTICE 再補 |
| --- | --- | ---: | --- | --- |
| Windows | 882／16,372,437 | 16,496,255 | 0 檔，0.859 s | 1 檔 279 bytes，0.932 s |
| WSL | 881／25,213,714 | 25,337,416 | 0 檔，0.541 s | 1 檔 270 bytes，0.743 s |

<a id="unicode-macos"></a>

## macOS 原生 Unicode 路徑與復原複驗

2026-12-28，基準 `d10e594` 加本次[部署路徑修正](DEPLOYMENT.md#app-paths)。
Apple M1 Pro，8 核、16 GiB，macOS 26.7.3 arm64，大小寫不敏感 APFS，
Apple Clang 21.0.0、libc++ 210106、macOS SDK 26.5，CMake 4.4.4、Ninja 1.13.2、
CPython 3.12.16（Unicode 15.0.0）、Node 24.22.0、npm 11.19.1。FD 軟上限 32,768。
兩份匯出 SDK 的部署器與來源相同，SHA-256 前 12 碼為 `c670f05b9386`。

Debug、Release 完整 CTest 各 **280/280**。一般 272 項與 SDK 整合 8 項分開執行，
兩個組態依序跑。另將下列兩個契約各連跑三次，合計 12 次均通過，不重複計入首輪。
工具測試開啟 `VINC_BUILD_TEST_CMAKE=1`，138 項中 117 項通過，21 項 Windows 專屬略過。
Debug 一般回歸開始後、首項 SDK 測試執行前，同步了下述舊清單探針修正及兩個 Python
測試。沒有更動 C++ 或 CMake 輸入。兩組態的 SDK 測試及下述搬移驗收均使用最終部署器。
回歸結束後兩個組態的專用暫存目錄各留四個 `.sock.log` 路徑。未發現使用中的端點或
開啟檔案，隨本輪暫存樹清理。沒有將此現象歸因於部署器。

### 反例與重現

本機將 U+1C89 與 U+1C8A 視為同一項，Python 比較鍵卻不同。在外部專案建立前者的
目錄和兩個檔案，將 `SOURCES` 中的 `a.txt`、`b.txt` 分別寫成兩個父目錄拼法。
舊版配置、建置成功，兩份正文都在，安裝卻回報 `App file differs from the successful build`。
另以 `VINC-PLAN-2` 將兩個檔案部署到同層的這兩個名稱，舊版只留下其中一個卻簽發收據。
內容相同時雜湊不足以發現缺檔。指定其中一個名稱為 `tree` 來源，在另一拼法下建置或安裝
也曾把成品寫回來源樹。

依[重驗步驟](#如何重驗)建置，兩組態均可單獨執行下列命令。若檔案系統實際區分這兩個
名稱，僅略過依賴此別名的案例。可攜比較仍包含組合字、`Straße/STRASSE` 及展開後再正規化。

```sh
ctest --test-dir <build> -C <config> -j 1 --no-tests=error -V --repeat until-fail:3 -R '^sdk[.](python_module_registration|owned_files)$'
```

| 項目 | Debug 與 Release 各自的結果 |
| --- | --- |
| `sdk.python_module_registration` | 17/17。首次拒絕父目錄與檔名衝突，一致拼法可配置。另以搬移的配置工具驗 611 條來源、重複拒收及更正後重試。 |
| `sdk.owned_files` | 30 項通過，僅略過 Windows 執行檔共享。包含原名、同內容、異內容、來源重疊、舊清單缺檔、兩份備份同一落點、提交前缺檔與缺清單。 |
| 乾淨匯出、搬移 SDK 與外部 PythonApp | 1,296 個 SDK 檔案，888 個受管 App 檔案。兩次建置及安裝均核對路徑、收據、大小、執行位和 SHA-256。隱藏 SDK 與建置來源，從其他工作目錄啟動搬移的 App，Bus、RPC、Param、退出與 Python 快取檢查均通過。 |
| 來源版 `Vinc` | 最終部署器重建主程式，連續安裝 `VincApp_Vinc` 兩次。核對 884 個受管檔案、入口摘要及收據，重裝未改寫。兩項契約再跑一次均通過。 |
| 額外負例 | 檔名、父目錄、新舊清單的五種衝突各拒絕兩次。舊版錯亂成品的重建與安裝六案、來源重疊兩案均遭拒。模擬暫存目錄較寬鬆時，正式落點仍攔下兩種別名，保留 Pending 和備份。 |
| 中斷復原 | 對建置與安裝各自中止 51 個更新步驟，另從撤下舊資源、放回入口兩個狀態各中止 37 個復原步驟。每組態 250 次均能重試，手動擴充、資料和相鄰檔案不變。遇到拼法有歧義則保留現場，還原正確拼法後才繼續。 |
| 同一檔案的多個目錄項 | 兩個拼法不同、確實存在的硬連結均可登記。更新其中一項不影響另一項、手動擴充或資料。根部入口、runtime、鎖與兩份紀錄的大小寫別名均遭拒。 |

初版在舊清單中的檔案已遺失、且新版移除該項時，若建立名稱探針後中止，復原可能報
`Unknown name probe`。改為核對仍完整的舊清單後才接受這些空檔。檔案與父目錄各驗建置、
安裝，兩組態各 4/4 成功。無關暫存檔仍會阻止清理。這些是程序中止試驗，沒有做斷電測試。

### 部署時間取樣

同一組態固定 888 個輸入，交替執行基準與本次部署工具，各取五次中位數，單位為毫秒。
包含 Python 程序啟動，不含編譯和另行核對。測量時同機還有其他工作，數值只描述本輪。

| 組態 | 初次部署 | 原樣再部署 | 修改一個檔案 |
| --- | ---: | ---: | ---: |
| Debug | 644.8 → 835.4 | 410.1 → 393.2 | 408.2 → 515.1 |
| Release | 595.1 → 765.2 | 355.4 → 334.8 | 357.0 → 437.2 |

原樣直接部署沒有改寫，單檔更新只改寫一個受管檔。另經 CMake 重建時，Debug 重新連結的
六個 `.so` 摘要有變，Release 全部相同。跨目錄名稱規則差異只做模擬。

<a id="macos-followup"></a>

### macOS 另案追蹤

以下是 `d10e594` 修正前的獨立驗收。當時 Debug、Release 各 280/280 通過。搬移 App 後
從其他工作目錄驗過主程式與清單、Python 開關、既有擴充與快取、UI、Tcl、RPC、Control、
loopback Network。獨立 Release 安裝目錄搭配 `--no-register` 驗過首裝、拒絕更新、確認更新、
直接匯出雙向互斥。九種連結及六種 FIFO 反例均遭拒。下列兩項仍待處理，Unicode 修正未改動它們。

- App 與 SDK 的掛載點檢查都放行 `/System/Volumes/Data`。本機該路徑和父目錄的
  `st_dev` 相同，系統掛載表仍列為獨立掛載。只做唯讀判斷，沒有實測越界寫入。
- 一鍵首裝、替換提交前及提交後各強制中止一次，三次均復原到正確版本，但各留下
  只含空白 `.sdk.install-lock/.vinc-export.lock` 的暫存目錄。後續需確認交易歸屬且鎖未使用才可清理。

<a id="unicode-windows-linux"></a>

## Windows 與 Linux 的 Unicode 路徑及復原複驗

2026-12-28 至 29 日，兩平台均驗證 [#62 合併版 `115f957`](https://github.com/JayTDawgzone1994/open-vinc/commit/115f95768619e0acc4cccbb6d648253c60b584c1)。
其 Git 檔案樹 `b38cdee` 與 macOS 送審版 `2f0ce15` 相同。受測版號為 `0.3.1`。
同一部 Ryzen 7 5700X3D 上，Windows 使用 D 槽 NTFS，WSL2 使用 Linux 原生 ext4。
Linux 測試以 root 執行，未驗一般帳號權限隔離。

| 環境 | CPython／Unicode 資料 | Debug | Release |
| --- | --- | ---: | ---: |
| Windows 11 x64 26300，MSVC 19.51.36257，STL 14.51.36231 | 3.13.12／15.1.0 | 12/12，含首敗後重跑 | 12/12 |
| Ubuntu 24.04.5 x86-64，GCC 13.3，libstdc++ 13，glibc 2.39 | 3.12.3／15.0.0 | 12/12 | 12/12 |

每格統計 12 個不同的 SDK CTest 項目。`sdk.owned_files` 和 `sdk.python_module_registration`
各連跑三次，加上其餘十項，每格計 16 次通過，四組共 64 次。未重跑全專案或 macOS 的
250 次中斷試驗。

**首敗。** Windows 首份來源副本缺少子模組 Git 資訊，配置在 fmt 版本檢查停止。
依固定提交重新取出各子模組後配置成功。Debug 首次只建置部分目標，漏建
`vinc_control_socket.dll`，導致 `sdk.installed_python`、`sdk.installed_consumer` 和
`sdk.installed_application` 在匯出 SDK 時失敗。補建 `vinc_control_socket` 後原案通過。
未更改測試、期限或版本檢查。WSL 兩組態均無首敗。

### 名稱與復原

兩個受測磁碟區均能分別建立 U+1C89、U+1C8A。因此每輪部署測試略過 7 項、註冊測試略過
1 項依賴原生同名的案例。該行為由 [APFS 實測](#unicode-macos)覆蓋。

| 每輪子案例（通過／略過） | Windows | WSL |
| --- | ---: | ---: |
| `sdk.owned_files` | 24／7 | 23／8 |
| `sdk.python_module_registration` | 15／2 | 16／1 |

Windows 無法建立 symlink（Win32 1314），另驗 junction。WSL 略過 Windows 鎖檔案例。
另在 `sdk.python_selection` 中，Windows 略過 POSIX 執行權限檢查。

- 兩平台皆拒絕 `Straße` 和 `STRASSE` 作為同層檔名或父目錄，來源內容相同或不同都不簽發
  成功收據。另驗組合字、新舊清單、來源與目的地重疊，以及提交前缺檔。
- 在入口已可見時中止部署。Windows 更動待復原檔名的大小寫，WSL 在待復原紀錄中加入
  衝突拼法。兩邊皆拒絕有歧義的復原，保留 `.vinc-app-pending`、三份備份、
  `extensions/`、`vinc_data/` 與相鄰檔案。還原原名或紀錄後重試成功。

### 搬移與重裝

兩組態均乾淨匯出並搬移 SDK（Windows 1,318 檔，WSL 1,296 檔）。外部 `PythonApp`
從修訂 41 重建至 42，重裝到含中文與空白的目錄，從其他工作目錄啟動。
核對更新資源、Bus 借讀、雙向 RPC、Param、正常退出及未新增 Python 位元組碼。
逐檔核對名稱、大小、SHA-256、適用的執行權限及清單對應的收據。`PythonApp` 在
Windows／WSL 各有 885／884 個受管檔案，來源版 `Vinc` 均為 875 個。原樣重裝未改寫檔案。

### 重驗範圍

沿用[配置命令](#如何重驗)，保留範例預設的 `vinc.conf`，由外部 `PythonApp` 啟用 Python。
每組態完整建置後依序執行下列選測。若只建部分目標，Windows 匯出前也須建置 `vinc_control_socket`。

```sh
ctest --test-dir <build> -C <config> -j 1 --no-tests=error -V --repeat until-fail:3 -R '^sdk[.](python_module_registration|owned_files)$'
ctest --test-dir <build> -C <config> -j 1 --no-tests=error -V -R '^sdk[.](configuration|python_selection|app_selection|license_inventory|license_deployment|package_inventory|consumer|installed_consumer|installed_application|installed_python)$'
```

本機證據包 `build/unicode-62-115f957.zip` 保留首敗、測試輸出與兩平台各自的
`reproduction.txt`，包括額外中斷及重裝檢查。證據包不隨原始碼或 SDK 交付。

## 0.3.2 版號核對

2026-12-29 在上述 Windows 環境重新配置 Release。`vincConfig.cmake`、`profile.txt`
和來源版 `vinc-pytools` 的 `python setup.py --version` 均回報 `0.3.2`。
直接執行產生的 `vincConfigVersion.cmake`，確認精確接受 `0.3.2`，拒絕 `0.3.1` 與 `0.3.3`。
另跑 `sdk.license_inventory`、`sdk.owned_files`、`sdk.python_module_registration`、
`sdk.configuration`、`sdk.python_selection` 及 `sdk.app_selection`，**6/6 通過**。
本次版號核對未重建安裝版 SDK 或重跑 Linux、macOS，與上方合併版的 64 次分開計算。
