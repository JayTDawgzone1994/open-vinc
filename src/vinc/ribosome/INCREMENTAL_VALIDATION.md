# 訊息標頭與增量建置驗收

[Issue #66](https://github.com/JayTDawgzone1994/open-vinc/issues/66) · 2026-12-31 ·
修正基準 `03afdce0d009a56c60a191d1eea51c74faf88626`。生成與失敗契約見
[Ribosome](README.md)。本輪使用來源版及重新匯出、搬移的 Release SDK。

## 根因與對照

舊版每輪先刪除舊目錄，再寫入整套標頭。即使每個位元組都相同，修改時間也會變，
下游便重新編譯。原版 Windows 的 TopicLab 第二次建置花 25.377 秒，
其中生成指令只佔 82 ms。只改 Python 的 `greeting.txt` 也會牽動 6 個物件及
6 次連結，12 份標頭的 SHA-256 全未變。

新回歸在 Windows、WSL 和 [macOS](#macos-apfs) 修正前都抓到 `no_change` 的 `Point.hpp` 時間戳改變。
WSL 同一組三個來源版範例由 4 編、3 連變成 0 編、0 連，9.259 → 0.085 秒。
兩次都跑了生成器。SDK 生成器自己的設定標頭和開啟測試時的 60 份標頭檢查
來源也曾由 CMake 重複寫入，改由 `file(GENERATE)` 按內容更新。

### MMDD 提供的 TopicLab

兩個獨立 Module 都使用內建 `int3`。全新建置後在相同目錄直接再建，
再把發布端 `source.cpp` 的說明從 `Read` 換成 `Show`。使用 Ninja Release、
`--target TopicLab --parallel 2 -- -d explain`，每輪一次，含部署，不含初次配置。
Windows 舊版使用 v0.3.2 安裝包。兩個新版初建都編譯 9 個物件、連結 7 次。

| 環境 | 操作 | C++ 物件 / 連結 | 發布端 / 接收端物件 | 修改時間變動 | 秒 |
| --- | --- | --- | --- | --- | ---: |
| Windows v0.3.2 | 未修改 | 5 / 5 | 1 / 1 | 11 / 11 | 25.377 |
| Windows v0.3.2 | 改發布端 | 5 / 5 | 1 / 1 | 11 / 11 | 27.778 |
| Windows 修正後 | 未修改 | 0 / 0 | 0 / 0 | 0 / 11 | 1.550 |
| Windows 修正後 | 改發布端 | 1 / 1 | 1 / 0 | 0 / 11 | 8.510 |
| WSL 修正後 | 未修改 | 0 / 0 | 0 / 0 | 0 / 11 | 1.468 |
| WSL 修正後 | 改發布端 | 1 / 1 | 1 / 0 | 0 / 11 | 5.577 |

每一列都執行一次 Ribosome，該環境的 11 份標頭內容均未變。Ninja 可能先把
輸出列為 dirty，重新檢查修改時間後才取消下游工作。驗收看實際物件及連結輸出。
兩平台共用主機，部分建置並行，耗時僅作觀察。

### 搬移 SDK 的 Python App

`sdk.installed_python` 在 Windows 用時 407.40 秒，WSL 458.06 秒，保留原本
單次建置 240 秒、整項 900 秒的上限。WSL 首次全量編譯的整秒紀錄為
`240s (0)`，成功但接近時限，當時主機另有建置工作。先前其他版本的整項逾時
仍無法歸因於單一因素。驗收核對建置樹的物件、Plugin、App 入口和 Python 擴充
的修改時間，另外檢查部署內容。

| 操作 | C++ 物件 / 連結 | 驗收重點 |
| --- | --- | --- |
| 原樣再建、只改 `.msg` 註解 | 0 / 0 | 等價定義保留原檔 |
| 只改 `peer.cpp` | 1 / 1 | 僅 NativePeer |
| 只改 `helpers.py` 或 `greeting.txt` | 0 / 0 | 新內容到達 App |
| 移除部署的 `_build.py` | 0 / 0 | 重建補回並成功匯入 |
| 改 SdkPacket 並新增 AddedPacket | 6 / 6 | Python 和 C++ 都讀到新定義 |
| 移除 AddedPacket 並引入未知型別 | 預期失敗 | 同輪 Python 修改不能提前部署 |
| 修復 SdkPacket | 6 / 6 | 延後的 Python 修改到達，舊型別不再匯入 |

兩平台另驗新增和移除一個明列的 Python 資源，兩次都沒有重新編譯或連結。
停用再重新啟用 Python 建置選項會改變 App 的組成，兩次都重建了 App 入口。

## 首輪刪除與故障復原

- Windows 上首次保留相同標頭時間時，刪除仍被直接引用的 `Retired.msg`，
  Ninja 第一輪誤過，第二輪才報 C1083。原因是重新配置時舊標頭已離開產物清單，
  Ninja 讀取相依紀錄時該檔仍存在。將上輪尚存的標頭也列入生成規則後，
  Ninja 和 Ninja Multi-Config 都在第一輪拒絕，移除引用後恢復，下一輪零重編。
  WSL 另用搬移 SDK 驗證 Ninja 和 Unix Makefiles 首次拒絕及還原。
- Windows 直接引用探針只改欄位時，只有該類別和 `message_names.hpp` 更新。
  增刪未引用的型別只改該型別和三份清單，該探針不重編。缺檔或損壞都能自動修復。
  中文含空格路徑下另驗 70,720 bytes 標頭的最後一個位元組損壞、預先存在的暫存
  目錄保持原樣、非法輸入不留舊輸出。硬連結兩平台均驗。Windows 缺少建立符號
  連結的權限，該子案例略過，WSL 實測通過。

## 複驗

Windows 與 WSL 共用 Ryzen 7 5700X3D。Windows 11 x64、NTFS、MSVC 19.51.36257、
Windows SDK 10.0.26100、CMake 4.3.2、Ninja 1.13.2、CPython 3.13.12。
WSL 2 Ubuntu 24.04.5 x86-64、ext4、GCC 13.3、libstdc++ 14.2、glibc 2.39、
CMake 3.28.3、Ninja 1.11.1、CPython 3.12.3。macOS 環境和補測見[下節](#macos-apfs)。

| 環境 | Debug Ribosome | Release 選測 | 搬移 SDK 逐檔核對 |
| --- | --- | --- | --- |
| Windows | 5/5 | 22/22，1,151.10 秒 | 1,321 檔 |
| WSL | 5/5 | 22/22，859.19 秒 | 1,299 檔 |
| macOS | 5/5 | 22/22，五批合計 341.83 秒 | 1,299 檔 |

Release 選測涵蓋 Common 工具鏈、Ribosome、Message 的生成與存取、SDK 與外部專案。
Windows 與 WSL 各有 8 個檔案系統 Unicode 別名子案例略過。Windows 另略過符號連結
與 POSIX 權限子案例，WSL 和 macOS 略過 Windows 執行檔占用。三個環境都已確認
`sdk.external_consumer` 的直接引用負向測試在第一次建置即指出 `ExternalExtra.hpp`。

完整 Release 再建時，三個環境皆執行一次 Ribosome，0 個 C++ 編譯、0 次連結。
重新配置後，兩個生成器與 SDK 標頭檢查都不必重編。WSL 在選測結束後另外
同步並驗證標頭檢查的 CMake 修改。Windows Debug、WSL Release 和 macOS Release 刪除
`vinc_error.hpp.cpp` 後重新配置，都只補編一個物件，再次配置後回到零重編。

<a id="macos-apfs"></a>
## macOS 原生 APFS 複驗

2026-12-31，從合併 [#71](https://github.com/JayTDawgzone1994/open-vinc/pull/71) 的
`52f998f32d2d78b300b1a5956c0dbf6937583845` 建立隔離副本，含修正
`b3bd637b4ba66c3c6f8e3bcb414584b151b6e2a2`。Apple M1 Pro arm64、16 GiB、
macOS 26.7.3（25G342）、保留拼法且不區分大小寫的 APFS、Apple Clang 21.0.0、
libc++ 210106、macOS SDK 26.5、CMake 4.4.4、Ninja 1.13.2、GNU Make 3.81、
CPython 3.12.16。使用庫內範例與獨立下游專案，未使用 MMDD 私有專案。

兩組態的 `ribosome.*` 都通過 5/5。Release 選測 22 項包含這 5 項，另測的
`message.errors` 和 `message.storage` 也都通過。各批 CTest 首輪通過，
無整項略過。只有 `sdk.owned_files` 內的 Windows 執行檔占用子案例略過。
乾淨安裝 `VincSDK` 後搬至含中文與空格的路徑，逐檔核對 SHA-256。
`sdk.installed_consumer`、`sdk.installed_application`、`sdk.installed_python`、
`sdk.external_consumer` 分別通過，耗時 12.53、56.24、133.55、106.78 秒。
搬移 App 依序收到 41、更新後的 42、再次搬移後的 42，自訂預覽、健康狀態和退出均正常。
Python App 的兩版都確認中央、原生與 Python 程序分離，RPC、Param 重啟與清理通過。

### 增量建置與復原

用本輪的 `ribosome.schema` 驗修正前的 `03afdce`，首個失敗是
`no_change: unexpectedly changed content or timestamp for Point.hpp`。
再用相同的內建訊息連續生成兩次，舊版有 11/11 份標頭改變修改時間，
修正後為 0/11，兩版內容一致。以下以實際編譯和連結指令及產物變動交叉核對。

| Release 測項 | 實測結果 |
| --- | --- |
| 來源版完整建置後再建 10 輪 | 逐輪核對 604 份原生產物、11 份標頭和兩份生成器設定。每輪生成一次。原樣、只改訊息註解、連續兩次重新配置均為 0 編、0 連。只改 `example_module.cpp` 僅重編該物件及重連 `libvinc_module_example.so`。 |
| SDK 標頭檢查 | 重新配置未重編 SDK 生成器或 60 份檢查來源。移除 `vinc_error.hpp.cpp` 再配置只補編一個物件，0 次連結。再配置回到 0 編、0 連。 |
| 來源版 Python App 12 輪與搬移 SDK | 每輪都執行生成器。改 `helpers.py`、改或增刪資源、補回 `_build.py` 均為 0 編、0 連，部署正確。改 `peer.cpp` 只重編該物件及重連 `libpython_peer.so`。變更欄位並新增型別和其後修復各為 6 編、6 連。 |
| 同輪送入未知型別與 Python 修改 | 兩種建置均拒絕部分部署。來源版另核對部署中 887 份檔案的雜湊均未變。修復後新的 Python 內容才生效，移除的型別不再匯入。 |
| 搬移 SDK 直接引用 | Ninja 和 Unix Makefiles 各 19/19，每組 17 次成功執行、2 次預期拒絕。刪 `Retired.msg` 後首次建置就報缺少 `Retired.hpp`，移除引用後只重編一個物件並重連一次，再建為 0 編、0 連。 |

### 檔案系統與首輪紀錄

來源版及搬移 SDK 的生成器各完成 10 組、65 次呼叫（44 成功、21 預期拒絕），
逐案結束碼、檔名和內容一致。等價定義保留原檔的 inode、奈秒修改時間與雜湊。
改子訊息會更新兩層父訊息與名稱清單。增刪未引用型別只改該標頭和三份清單，
下游零重編。另驗僅改大小寫、跨目錄名稱衝突、硬連結、符號連結與斷連結、
輸出重疊、暫存目錄被占用、缺檔與截斷。對 104,812 bytes 標頭分別破壞位移
8,191、8,192 和最後一個位元組並還原修改時間，三次均能修復且其餘檔案不變。

首輪補測的兩份紀錄 `conflict_ALPHAPOINT.json` 和 `conflict_AlphaPoint.json`
在 APFS 指向同一檔案。臨時腳本在呼叫第二個案例前攔下覆寫，兩版各完成的
57 次呼叫均符合預期。只在紀錄檔名加序號，換新目錄完整重跑得到上述結果。
專案測試、斷言和期限均未更動。

## 重跑

在已備妥工具鏈的終端使用獨立建置目錄。以下為可在原始碼庫重跑的核心案例，
不需要 MMDD 或它的重現包。將 `<python>` 換成符合 SDK 要求的絕對路徑。

```sh
cmake -S src -B build/issue66 -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DVINC_INSTALL_SDK=ON -DVINC_TEST_SDK_PYTHON_EXECUTABLE="<python>" -DPython3_EXECUTABLE="<python>"
cmake --build build/issue66 --parallel 4
cmake --build build/issue66 --parallel 4 -- -d explain
ctest --test-dir build/issue66 -C Release -j 1 --no-tests=error --output-on-failure -R "^(ribosome[.].*|sdk[.](installed_python|installed_application|installed_consumer|external_consumer))$"
```

要涵蓋上述 22 項，在同一 Release 目錄補跑以下 13 項。額外兩項 Message 測試
可另用 `-R '^message[.](errors|storage)$'` 選取。Debug 使用另一乾淨目錄，
配置時改為 `-DCMAKE_BUILD_TYPE=Debug`，建置後以 `-C Debug -R '^ribosome[.].*'` 選取。

```sh
ctest --test-dir build/issue66 -C Release -j 1 --no-tests=error --output-on-failure \
  -R '^(common[.]toolchain|message[.](access|generated)|sdk[.](consumer|package_inventory|license_inventory|msvc_link|owned_files|python_module_registration|configuration|python_selection|app_selection|license_deployment))$'
```
