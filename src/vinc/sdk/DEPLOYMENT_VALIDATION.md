# SDK 安裝與 App 部署驗收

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
以針對性重跑和 Debug 整合覆蓋。原生 macOS 未在本機執行，見[待驗清單](../../../TODO.md)。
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
