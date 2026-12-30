# Installed C++ SDK / 安裝式 C++ SDK

See [SDK installation and App deployment](DEPLOYMENT.md) for ownership and recovery. Dated results cover the layouts tested at the time.
安裝、部署的所有權與復原規則見[交付契約](DEPLOYMENT.md)。歷史驗收結果只適用於當時測試的布局。

App dispatches both roles and launches itself; standalone Host export/copy wiring
is removed. Clean SDK-only and relocated C++ App validation passed on Windows/WSL;
the final Windows/WSL integration regressions also passed. The subsequent native
macOS baseline is recorded in [MACOS_VALIDATION.md](MACOS_VALIDATION.md).
The newer Param restart hints passed fresh native Mac Debug/Release installed-SDK
acceptance; see [MACOS_PARAM_VALIDATION.md](MACOS_PARAM_VALIDATION.md).
App 已自行分流／啟動自己，獨立 Host 匯出與複製接線已移除；乾淨 SDK-only 與搬移 C++ App
及最終整合回歸已通過 Windows／WSL 驗證，後續 Mac 原生基線見上述報告。
新版 Param／重啟標記已補齊 Mac Debug／Release 乾淨 SDK，方法及限制見上述新報告，
不套用舊基線直接認證。

This package reuses prebuilt framework libraries through
`find_package(vinc CONFIG REQUIRED)`. Source `add_subdirectory()` remains supported.
The package is opt-in (`VINC_INSTALL_SDK=ON`), with no download, dependency build,
or service startup during lookup. Lookup compiles/runs a small native ABI probe.

此套件讓外部 C++ 專案透過 `find_package(vinc CONFIG REQUIRED)` 使用預編譯核心。
原有 `add_subdirectory()` 保留；以 `VINC_INSTALL_SDK=ON` 明確啟用安裝規則。
查找套件不下載或重建相依、不啟動框架服務；會編譯並執行小型本機 ABI 探針。

<a id="macos-目前交付驗收2026-11-11"></a>

## macOS 交付驗收

- [Entry 34／Bus v12](MACOS_ENTRY34_VALIDATION.md)（2026-12-28）涵蓋 Control API 1.1、
  生命週期、Health 與[兩輪 Python 部署複驗](MACOS_ENTRY34_VALIDATION.md#python)。
- [Entry 31／Bus v11](MACOS_ENTRY31_VALIDATION.md)（2026-12-21）涵蓋 Debug／Release
  的跨 App 探索、安裝搬移、Python 入口選擇與環境快取保護。
- [Entry 30／Bus v10](MACOS_ENTRY30_VALIDATION.md)（2026-12-16）涵蓋 SDK-only、
  Recorder 換代、容量與通知對照。
- [Entry 19／Bus v4](MACOS_SDK_DEPLOYMENT_VALIDATION.md)（2026-11-11）涵蓋乾淨 SDK-only、
  搬移 C++／Python／App、Recorder／Publisher、多 App、分類部署與輸出目錄。

各輪證據只涵蓋該版的組態與案例。更新 SDK 時須將 Host、Plugin 與 binding 一起重建。

## Scope / 開發 SDK 內容

Source builds and installed SDK consumers require CMake 3.21 or newer with
`cxx_std_23` support for the selected compiler. Native MSVC requires 19.44 or
newer. See the [Common toolchain policy](../common/README.md#build-toolchain-policy).
A prebuilt SDK also requires the exact
compiler version, build configuration and ABI recorded when it was built.

來源建置及安裝式 SDK 均須使用 CMake 3.21 以上，且能對所選編譯器啟用 `cxx_std_23`。
原生 MSVC 最低為 19.44。詳見 [Common 工具鏈規則](../common/README.md#build-toolchain-policy)。
預編譯 SDK 另要求原本的精確編譯器版本、
建置組態與 ABI。

| Location / 路徑 | Contents / 內容 |
| --- | --- |
| `bin/` | `vinc::ribosome` message generator / 訊息產生器 |
| `include/`, `lib/` | Component headers, static libraries, compiled error catalog and pinned dependencies including fmt, spdlog, SQLite and Tcl / 元件標頭、靜態庫、已編譯錯誤表與固定版本相依 |
| `lib/cmake/vinc/` | Package metadata, `vinc::sdk`, ABI checks and CMake functions for Modules, Apps, messages and licenses / 套件資訊、目標、ABI 檢查及組裝、訊息與授權函式 |
| `share/vinc/` (`vinc_DATA_DIR`) | App entry point, official Modules, Kconfig, message templates and definitions, Python binding sources, Tcl scripts, UI assets, licenses, deployment tool and independent Control client / App 入口、官方 Module、Kconfig、訊息模板與定義、Python 綁定原始碼、Tcl、UI、授權、部署工具與獨立 Control 用戶端 |

Projects can share a read-only SDK. Configuration, generated messages, optional Python
bindings and build caches stay in the consuming project. Headers under `detail/` and
private central dependencies keep their internal contracts. The Log API includes fmt headers.

多個專案可共用唯讀 SDK。設定、生成的訊息、選用的 Python 綁定與建置快取留在使用端專案。
`detail/` 標頭與中央私有相依仍屬內部接線。Log 公開介面所需的 fmt 標頭會一併提供。

## Build and install / 建置與安裝

<a id="sdk-install-command"></a>

### One-command SDK installation / 一鍵安裝 SDK

Prepare dependencies and pinned submodules, then run from the checkout root.
先備妥系統與 UI 相依及固定版本 submodule，再從儲存庫根目錄執行。

```powershell
py -3 build.py --install-vinc-sdk
# Equivalent Windows launcher: build.bat --install-vinc-sdk
```

```sh
./build.py --install-vinc-sdk
# Equivalent launcher: sh build.sh --install-vinc-sdk
```

The SDK defaults to **Release**. Ordinary builds default to Debug. The installer builds
the SDK from this checkout and skips example Apps, tests and precompiled Python bindings.
It checks dependencies without installing them. If the UI packages are missing, run
`npm ci --prefix src/vinc/ui/web` first.

SDK 預設 **Release**，一般建置預設 Debug。安裝器從目前的原始碼建置 SDK，略過範例
App 與測試，Python 綁定留給使用端編譯。安裝器只檢查相依，缺少 UI 套件時請先執行
`npm ci --prefix src/vinc/ui/web`。

| Platform / 平台 | Default dedicated directory / 預設專用目錄 |
| --- | --- |
| Windows | `%LOCALAPPDATA%\OpenVINC\sdk` |
| Linux | `$XDG_DATA_HOME/open-vinc/sdk`, otherwise `~/.local/share/open-vinc/sdk` |
| macOS | `~/Library/Application Support/OpenVINC/sdk` |

`--sdk-root PATH` selects the **exact installation directory**. Choose a new or empty
directory outside source, build and App trees. Keep one SDK per directory, with sibling
directories for different configurations or toolchains. Nesting is rejected.
`--config Debug` selects Debug. `--no-register` leaves the registry unchanged. A project
already using this path will still see the replacement.

`--sdk-root PATH` 指定**實際安裝位置**。首裝請選擇尚未建立或空白的專用目錄，與原始碼、
建置目錄及 App 分開。每個目錄只放一份 SDK，其他組態或工具鏈請用平行目錄，不可巢狀安裝。
`--config Debug` 選用 Debug。`--no-register` 保留現有登記，原本使用同一路徑的專案仍會看到新版。

The installer accepts `--jobs`, `--build-dir` and non-conflicting `-D` values. External
`--source`, partial `--target` and overrides of required SDK options are rejected.
The default build tree is `build/<platform>-<compiler>-sdk-<config>`. Keep it separate
from ordinary builds. The [build toolchain rules](../../../tools/README.md#toolchains-and-safety--工具鏈與保護邊界)
protect incompatible caches and never clear them automatically.

可指定 `--jobs`、`--build-dir` 與不衝突的 `-D`，不可指定外部來源、只建部分 target 或覆蓋
SDK 必備設定。預設建置目錄為 `build/<平台>-<編譯器>-sdk-<組態>`，須與一般建置分開。
[工具鏈規則](../../../tools/README.md#toolchains-and-safety--工具鏈與保護邊界)會拒絕不相容的快取，不自動清除。

#### Update and failure contract / 更新與失敗契約

**Stop all builds using the SDK before updating.** The installer streams CMake output
and reports six stages. The final summary identifies the configuration, destination,
installation and registration results, and the bounded log for this run if one was opened.
`--no-register` skips stage 6.

**更新前請先停止使用該 SDK 的建置。** 安裝器即時顯示 CMake 輸出及六個階段。
結束時列出組態、位置、安裝和登記結果，以及本次有容量上限的命令紀錄位置。
若尚未開啟紀錄，摘要會明確說明。`--no-register` 略過第六階段。

```text
[1/6] Check destination and build tools
[2/6] Configure SDK
[3/6] Build SDK
[4/6] Stage and verify SDK
[5/6] Replace and verify installation
[6/6] Register SDK with CMake

SDK installation completed
Location: ...
Configuration: Release
SDK status: New SDK installed and verified.
CMake registration: Updated for this user; existing project caches unchanged.
Log: .../.vinc-build.log (bounded command output)
Explicit selection: -Dvinc_DIR=.../lib/cmake/vinc
```

1. **Confirm the destination.** After recovering any interrupted update, the installer
   checks the existing SDK's `.vinc-sdk-install.json` (format 2), profile, relative paths,
   SHA-256 hashes, executable bits and directories. It rejects local changes, unknown
   contents, links, reparse points and incompatible records. Preserve your changes and
   select a clean prefix if verification fails. There is no automatic migration.
   At `[y/N]`, declining, cancelling, pressing Enter or sending EOF skips the new build,
   replacement and registration. Confirmation applies only to the checked installation.
2. **Verify twice.** The installer locks and rechecks the destination. It stages a full
   `VincSDK` export on the same filesystem, with `DESTDIR` cleared. The producer's required
   files and generated UI hashes cover resources that a link test could miss. A fresh
   external project checks both `vinc_CONFIG` and the `VINC_PACKAGE_DIRECTORY` property
   of `vinc::sdk`, then compiles, links and runs a probe. Only the selected Vinc package
   is eligible. System dependencies retain their normal search paths. After switching
   directories, the installer repeats the probe at the final path before committing.
3. **Register last.** Registration has a separate per-user lock shared by all destinations.
   The last successful registration sets this installer's default, including Debug.
   A registration failure returns nonzero and leaves the verified SDK available through
   `-Dvinc_DIR=<prefix>/lib/cmake/vinc`. Other entries, project caches and system PATH stay intact.

The build lock stays held through installation. Direct CMake exports and the installer
share a destination lock. If another writer holds it, wait for it to finish before
retrying. Use a dedicated prefix without `[`, `]`, `*`, `?` or `;` so CMake can
verify the contents without interpreting the path as a pattern or list.

1. **確認目的地。** 先復原未完成的更新，再核對既有 SDK 的 `.vinc-sdk-install.json`（格式 2）、
   profile、相對路徑、SHA-256、執行權限與目錄。遇到本機增刪或修改、未知內容、連結、
   reparse point 或不相容紀錄時停止。請保留原檔並改用乾淨位置，不會自動遷移。
   在 `[y/N]` 拒絕、取消、直接按 Enter 或送出 EOF，本次不建置、不替換、不改登記。
2. **驗證兩次。** 取得目的地鎖後重新核對，清除安裝子程序的 `DESTDIR`，在同一檔案系統
   暫存完整 `VincSDK`。依製作時的必要檔案清單與 UI 雜湊檢查資源，再用全新外部專案核對
   `vinc_CONFIG` 與 `vinc::sdk` 的 `VINC_PACKAGE_DIRECTORY`，編譯、連結並執行探針。
   Vinc 只能從指定位置查找，系統相依沿用正常搜尋。切換到正式位置後再用新專案驗證，通過才提交。
3. **最後登記。** 不同安裝位置共用同一把使用者登記鎖，最後一次成功登記的 SDK 成為本工具
   的預設值，包含 Debug。若登記失敗，回傳非零，已驗證的 SDK 仍可透過
   `-Dvinc_DIR=<prefix>/lib/cmake/vinc` 使用。其他登記、專案快取和系統 PATH 維持原狀。

安裝期間會持續持有建置鎖。直接 CMake 匯出與一鍵安裝共用目的地鎖，遇到占用請等對方完成再試。
專用路徑請避開 `[`、`]`、`*`、`?` 和 `;`，以免 CMake 檢查目錄時將路徑解讀成比對樣式或清單。

#### Interrupted updates / 更新中斷時怎麼辦

**Rerun the same installer command with the same destination.** Leave the SDK and
its sibling records in place. The installer checks the transaction, directory identities
and remaining contents before proceeding. `NAME` is the final directory name.

**使用原目的地重跑同一條一鍵安裝指令。** 先保留 SDK 與相鄰紀錄。安裝器會核對交易、
目錄身分與剩餘內容。`NAME` 是安裝目錄的名稱。

| Record / 紀錄 | Recovery on the next run / 下次執行的處理方式 |
| --- | --- |
| `.NAME.sdk-pending` | Restore the previous SDK, or undo an incomplete first install. Normal lookup rejects the pending package. / 還原舊版，首裝則撤銷未完成的安裝。一般查找會拒絕未提交的套件。 |
| `.NAME.sdk-committed` | Keep the verified SDK and resume cleanup. / 保留驗證通過的新版，只續做清理。 |
| Missing or conflicting evidence / 證據不足或互相矛盾 | Stop and inspect the reported paths. Preserve the only valid copy. / 停止，依診斷檢查相關路徑，保留唯一可用副本。 |

The installer reclaims confirmed copies in `.NAME.sdk-backup` and `.NAME.sdk-discard`
without keeping version history. A hard stop can also leave a temporary staging or
probe directory outside the transaction. Inspect its origin before cleanup. Leave
`.NAME.install-lock` in place between runs. Locks coordinate participating tools only.
They cannot stop external readers, guarantee atomic recovery after power loss, or
protect against a malicious process running as the same user.

安裝器只回收已確認歸屬的 `.NAME.sdk-backup` 與 `.NAME.sdk-discard`，不保留歷代副本。
強制終止也可能留下交易之外的暫存或探針目錄，清理前請先確認來源。
`.NAME.install-lock` 會持續保留。鎖只能協調參與的工具，無法阻止外部讀取。
多次目錄換名不保證斷電時的原子性，所有權檢查也無法防範同帳號惡意程序。

#### CMake discovery / CMake 查找

After successful registration, new compatible projects can use
`find_package(vinc CONFIG REQUIRED)`. The `open-vinc-build-installer` entry points to
`<prefix>/lib/cmake/vinc`. Windows uses `HKCU\Software\Kitware\CMake\Packages\vinc`.
Linux and macOS use `~/.cmake/packages/vinc`. If other entries exist, search order is
unspecified. An existing cache or disabled registry lookup can change what a project
finds. To select a specific SDK, configure a fresh build directory with
`-Dvinc_DIR=<prefix>/lib/cmake/vinc`. Compiler, configuration and ABI checks still apply.
See [CMake's package registry](https://cmake.org/cmake/help/v3.21/manual/cmake-packages.7.html#package-registry).

登記成功後，相容的新專案可直接使用 `find_package(vinc CONFIG REQUIRED)`。
`open-vinc-build-installer` 指向 `<prefix>/lib/cmake/vinc`。Windows 使用
`HKCU\Software\Kitware\CMake\Packages\vinc`，Linux 與 macOS 使用 `~/.cmake/packages/vinc`。
有多筆登記時搜尋順序未定，既有快取或停用登記查找也會影響結果。要指定 SDK，請在全新
建置目錄配置時加入 `-Dvinc_DIR=<prefix>/lib/cmake/vinc`。編譯器、組態與 ABI 檢查仍然有效。

#### Installer validation (2026-10-31) / 安裝器驗證

```sh
python3 -B -m unittest discover -s tools/tests -p test_sdk_install.py -v
# Windows: replace python3 with py -3.
```

| Environment / 環境 | Evidence / 驗證 |
| --- | --- |
| Windows 11 x64 build 26200; MSVC 19.51.36257; CMake 4.3.2; Ninja 1.13.2; Python 3.13.12 | 18 installer cases: 16 passed, POSIX-only registry and unprivileged symlink cases skipped; Windows junction rejection passed. Clean full Release SDK install, decline/update, staged/final probe and external App with generated messages/Module DLLs passed. A separate space/Chinese-prefix install passed. / 18 項中 16 通過，2 項跳過；junction 防護、完整 Release 安裝、拒絕／接受更新、搬移前後探針、自訂訊息／DLL App，以及空白中文目錄通過。 |
| WSL Ubuntu 24.04 x86_64; GCC 13.3.0; CMake 3.28.3; Ninja 1.11.1; Python 3.12.3 | 18 installer cases: 17 passed, Windows-only junction case skipped. Clean full Release SDK install, decline/update, staged/final probe and external App with generated messages/Module shared libraries passed. / 18 項中 17 通過，跳過 Windows junction；完整 Release 安裝、拒絕／接受更新、探針與外部訊息／Module App 建置通過。 |

Both platforms additionally passed all 15 ordinary build-wrapper cases, including
the real CMake fixture. Installer cases include injected build/install/registration
failures, validation failure rollback, interruption immediately after rename,
concurrent-installer rejection, unowned/modified-content rejection, and real CMake
registry lookup using an isolated test package. The actual `vinc` user default was
not changed. Windows also rejected replacement while a consumer was still using
the SDK; the original SDK remained intact, and the sequential retry passed.

兩平台另有一般 build wrapper 15 項全部通過，包含真實 CMake fixture。
安裝測試包含注入建置／安裝／登記失敗、驗證失敗及 rename 後中斷還原、並行拒絕、
未知／修改檔案拒絕，以及隔離測試套件的真實 CMake registry 查找；未改正式 Vinc 預設。
Windows 實際遇過使用端仍開啟 SDK 時拒絕替換，舊版完整保留；使用端結束後依序重試通過。

Local logs are under `build/script-validation/{windows,wsl}-sdk-*.log` and
`{windows,wsl}-build-regression.log` (not tracked). Existing framework compiler
warnings were not changed. Full runtime suites, native macOS installer execution,
power-loss recovery and Ubuntu 22.04 deployment were not validated in this round;
prior platform/runtime evidence is unchanged. The first installer validates a
small external executable on each install, not the complete framework test suite.

本機 log 留在上述 build 路徑，不提交 Git。既有編譯器警告未調整；本輪沒有重跑完整
Runtime suites，也未驗證 macOS 原生安裝器、斷電還原或 Ubuntu 22.04 部署，
不影響既有平台驗證紀錄。每次安裝自動執行的是小型外部探針，不是完整框架測試。

Output follow-up (2026-10-31): 22 installer cases ran on each platform (Windows:
20 passed/2 platform or permission skips; WSL: 21 passed/1 Windows-only skip).
All 15 build-wrapper cases passed on both platforms, including real CMake builds.
Real incremental Release SDK updates verified all six phase headings and final
summaries on Windows/WSL, using isolated destinations and `--no-register`.
Injected failures checked accurate stage/log reporting, rollback success versus
blocked rollback, installed-but-registration-failed, and cleanup failure after
verification. No native macOS follow-up or complete Runtime rerun was performed.
Local logs: `build/script-validation/{windows,wsl}-sdk-output-*.log` and
`{windows,wsl}-build-output-regression.log`.

輸出整理追加驗證：兩平台各執行 22 項安裝器測試，Windows 20 通過／2 跳過，WSL
21 通過／1 跳過；一般 build wrapper 含真實 CMake 的 15 項均通過。隔離目錄的
Release 增量更新實測六階段與摘要；注入失敗驗證還原成功／受阻、登記失敗、
驗證後清理失敗，以及尚未建立 log 的提示。不變更正式 SDK 登記，不宣稱 macOS
已驗證，也未重跑完整 Runtime suites。

### Direct CMake installation / 直接使用 CMake 安裝

Use a separate, empty or new prefix for each toolchain and configuration.
Initialize pinned submodules and prepare a native toolchain with Ninja, Node and npm.
On Windows, use the matching MSVC developer environment. Choose single-config
Debug or Release. The example exports a Release SDK only.

每個工具鏈與組態都請選用獨立的空白或尚未建立的目錄。先初始化固定版本 submodule，
備妥原生工具鏈、Ninja、Node 和 npm。Windows 請用對應的 MSVC 開發環境。
選擇單組態 Debug 或 Release。以下只匯出 Release SDK。

```sh
npm ci --prefix src/vinc/ui/web
cmake -S src -B build/sdk-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DVINC_INSTALL_SDK=ON -DVINC_BUILD_APPS=OFF -DBUILD_TESTING=OFF
cmake --build build/sdk-release
cmake --install build/sdk-release --component VincSDK --prefix /absolute/path/to/vinc-sdk-release
```

`VincSDK` selects the CMake install component. Use `VincApp_<App>` for an App.
Use an absolute `--prefix`. On Linux and macOS an absolute `DESTDIR` can stage the
export under `$DESTDIR$CMAKE_INSTALL_PREFIX`. On Windows, unset `DESTDIR`. The
actual destination must be clean, even for a repeat export of the same build.
Exporting over an existing SDK or inside an App or another SDK is rejected.

Direct export checks the required files and UI hashes. It does not run the two
external probes, create installer ownership, register the SDK or provide rollback.
If the export stops with `.vinc-sdk-export.lock` present, the package is incomplete.
Preserve that directory and retry with a fresh prefix. Use the example below to
consume the SDK. Package lookup exposes no `COMPONENTS` selector. A standalone
utility can link `vinc::sdk` without building the frontend.

`VincSDK` 選擇 CMake 的 SDK 安裝元件。交付 App 請選 `VincApp_<App>`。
`--prefix` 須為絕對路徑。Linux 與 macOS 可另設絕對路徑 `DESTDIR`，實際落點為
`$DESTDIR$CMAKE_INSTALL_PREFIX`。Windows 須取消 `DESTDIR`。即使重複匯出同一次建置，
實際落點也須乾淨，不能覆蓋既有 SDK 或裝入 App、其他 SDK 內。

直接匯出會核對必要檔案與 UI 雜湊，省略兩次外部探針，不取得一鍵安裝器的所有權、
不登記，也不自動還原。若中斷時留下 `.vinc-sdk-export.lock`，該套件尚未完成，
請保留現場並改用乾淨位置重新匯出。下方示範使用已安裝的 SDK。
`find_package()` 未提供 `COMPONENTS` 子集查找。獨立工具連結 `vinc::sdk` 時無須重建前端。

```cmake
cmake_minimum_required(VERSION 3.21)
project(my_tool LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(vinc CONFIG REQUIRED)
add_executable(my_tool main.cpp)
target_link_libraries(my_tool PRIVATE vinc::sdk)
vinc_deploy_licenses(my_tool)
```

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/absolute/path/to/vinc-sdk-release
cmake --build build
```

<a id="link-response"></a>

### Non-ASCII SDK paths on Windows / Windows 非 ASCII 路徑

VINC applies the [MSVC link rule](../common/README.md#msvc-link-response)
to App entries, native Module plugins, the Python extension and the Windows
control transport. For a standalone C++ executable or DLL such as `my_tool`,
call `vinc_enable_msvc_utf8_link(my_tool)` after creating the target and
setting any custom linker launcher. The rule uses build Python 3.11+ on
native MSVC with UTF-8 Ninja. Package lookup alone does not enable it.

App 入口、Module 動態庫、Python 擴充與 Windows 控制通道動態庫都自動套用。
自行建立的 C++ 工具若要使用這項保護，請在設定該目標的 linker launcher 後呼叫
`vinc_enable_msvc_utf8_link(my_tool)`。只在原生 MSVC 搭配 UTF-8 Ninja 時需要
建置用 Python 3.11 以上版本。使用舊 SDK 的專案需重新匯出或安裝新版 SDK 並重新配置。
不必更換系統語系或把 SDK 搬到英文路徑。範圍與測試限制見[驗收紀錄](DEPLOYMENT_VALIDATION.md#msvc-link-utf8)。

## C++ application composition / C++ 應用組裝

`vinc_add_app()` supplies the [single executable](../../../apps/vinc/SINGLE_EXECUTABLE.md)
for both central and Host roles. The framework owns `main()`, the Manager and
process launch. Use the `my_tool` example above only for independent utilities.
Source and installed builds share the same multi-App functions. Each App selects
its Modules in its own Kconfig file. Python and custom Modules default off.

`vinc_add_app()` 提供中央與 Host 共用的[單一執行檔](../../../apps/vinc/SINGLE_EXECUTABLE.md)。
框架負責 `main()`、Manager 及程序啟動。上方的 `my_tool` 範例供獨立工具使用。
來源與安裝式 SDK 共用多 App 介面，各 App 以自己的 Kconfig 選擇 Module，
預設不啟用 Python 或選入自訂 Module。

```cmake
cmake_minimum_required(VERSION 3.21)
project(camera_application LANGUAGES CXX)
find_package(vinc CONFIG REQUIRED)
# For a source build, replace find_package() with these two lines:
# set(VINC_BUILD_APPS OFF CACHE BOOL "" FORCE)
# add_subdirectory(path/to/open-vinc/src open-vinc-build)

add_message_dir(messages)
add_module(camera_module MODULE_TYPE_NAME Camera SOURCES modules/camera.cpp)

vinc_add_app(CameraApp
    INSTANCE_NAME camera-station
    VINC_BUILD_CONFIG apps/camera/app.config
    STARTUP_SCRIPT apps/camera/startup.tcl
)
vinc_add_app(MonitorApp
    INSTANCE_NAME monitor-station
    VINC_BUILD_CONFIG apps/monitor/app.config
    STARTUP_SCRIPT apps/monitor/startup.tcl
)
```

For example, `apps/camera/app.config` may contain:

例如相機 App 的設定檔可寫：

```ini
CONFIG_VINC_MODULE_Camera=y
# CONFIG_VINC_APP_PYTHON is not set
```

`apps/monitor/app.config` may contain just the Python-off comment. Both Apps
include UI, Recorder, Network and Control. Startup scripts can address `ui` and
`recorder` directly once ready. Only query `network` when the service is enabled.

Monitor 不需自訂 Module 時，設定檔只需 Python 關閉註解。兩個 App 都包含 UI、Recorder、
Network 和 Control。啟動腳本直接使用已就緒的 `ui`、`recorder`，不要重複建立實例。
僅在啟用跨 App 服務時查詢 `network`。

```tcl
ui status
recorder status
# network status
# Camera                       ;# Start a selected custom Module when needed.
# recorder record session01 --all
```

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -Dvinc_DIR=/absolute/path/to/vinc-sdk-release/lib/cmake/vinc
cmake --build build --target CameraApp MonitorApp --parallel 2
cmake --install build --component VincApp_CameraApp --prefix package
cmake --install build --component VincApp_MonitorApp --prefix package
```

Build both Apps in one parallel invocation. Do not run independent build tools
concurrently in the same build tree. Each App has its own executable, catalog,
identity, script and generated headers. The same layout applies to build output
and installation. The optional directories below appear only when used.

請在同一次建置內平行處理兩個 App，避免不同建置程序同時寫入同一 build 目錄。
各 App 有獨立的執行檔、catalog、身分、腳本與生成標頭。建置與安裝的成品布局相同，
圖中的選用目錄只在需要時出現。

```text
package/
├── CameraApp/
│   ├── CameraApp[.exe]
│   ├── runtime/
│   │   ├── modules/native/<ModuleType>/
│   │   ├── modules/python/<ModuleType>/    # Optional
│   │   ├── python/vinc/                    # Optional
│   │   ├── lib/tcl9.1/
│   │   ├── ui/{app,plugins}/
│   │   └── licenses/open-vinc/
│   ├── .vinc-app-owner
│   ├── .vinc-owned-files
│   ├── extensions/{python,ui}/             # Optional, installed locally
│   └── vinc_data/camera-station/           # Created at run time
└── MonitorApp/                             # Same layout, separate identity
```

### App targets and output paths / App 目標與輸出位置

Build `CameraApp` to obtain the complete runnable App. Linking the internal
executable alone leaves an intermediate artifact. The public target publishes
the package after its selected Modules and resources are ready. Running it again
also repairs missing resources without requiring a relink.

建置 `CameraApp` 目標即可取得完整可執行的 App。內部執行檔只是連結中間產物。
公開目標在選入的 Module 與資源備齊後發布成品，即使不需重新連結，重跑也能補回缺檔。

| Task / 用途 | CMake |
| --- | --- |
| Default build directory / 預設建置成品目錄 | `${CMAKE_BINARY_DIR}/output/CameraApp/$<CONFIG>` |
| Override the complete directory / 自訂完整目錄 | `vinc_set_app_output_directory(CameraApp "${CMAKE_BINARY_DIR}/station/$<CONFIG>")` |
| Get the published directory / 取得成品目錄 | `vinc_get_app_directory(CameraApp app_dir)` |
| Get the launch path / 取得執行檔路徑 | `vinc_get_app_path(CameraApp app_exe)` |
| Get the native target for compile/link options / 調整編譯、連結選項 | `vinc_get_app_target(CameraApp entry)` |
| Install destination / 安裝位置 | `<prefix>/CameraApp/` |

Call these functions after `vinc_add_app()`. An override uses the exact absolute
path supplied. Include `$<CONFIG>` to keep configurations separate. The two
path queries return generator expressions for tests and build commands.
Replace `$<TARGET_FILE:CameraApp>` with the value of `app_exe`. Keep dependencies
on `CameraApp`. Use the output helper instead of changing
`RUNTIME_OUTPUT_DIRECTORY`. See [build target examples](../../../apps/vinc/MULTI_APP.md#app-build-targets).

以上函式在 `vinc_add_app()` 後使用。自訂目錄必須是絕對路徑，不會自動附加組態，
如需分開存放請明列 `$<CONFIG>`。兩個路徑查詢回傳生成器運算式，供測試或建置指令使用。
原本的 `$<TARGET_FILE:CameraApp>` 請改用 `app_exe` 的值，相依目標仍指定 `CameraApp`。
自訂位置請使用上表函式，不再修改 `RUNTIME_OUTPUT_DIRECTORY`。
見[建置目標範例](../../../apps/vinc/MULTI_APP.md#app-build-targets)。

### Configuration and startup / 設定與啟動

- `VINC_BUILD_CONFIG` is required. `STARTUP_SCRIPT` is optional. Relative paths
  resolve from the calling CMakeLists directory. An embedded startup script
  disables `-S`. Edit the config via `<App>_vinc_guiconfig` or `<App>_vinc_menuconfig`.
- `INSTANCE_NAME` uses 1–48 lowercase ASCII letters, digits, underscores or
  hyphens. Use distinct names for concurrent Apps and configure separate
  listener ports for the Socket Shell, UI and any enabled peer service.
- Register Modules and messages during ordinary configuration, including after
  App declarations and in sibling directories. No manual finalization or
  registration inside user `DEFER` callbacks. Only selected custom Modules
  enter the App's dependencies and catalog. An unselected Module target can
  still be built explicitly.
- Compatible Apps share Module targets, the complete message list, UI server
  library and, when enabled, one Python binding target. All must agree on
  toolchain, configuration, layout ABI and the selected Module interpreter.
  Each App has its own thin UI adapter. See [Python selection](../../../tools/configure/README.md#module-python-selection--module-python-選擇).

- `VINC_BUILD_CONFIG` 必填，`STARTUP_SCRIPT` 選填。相對路徑以呼叫端 CMakeLists
  所在目錄為準。內嵌腳本時拒絕 `-S`。可用 `<App>_vinc_guiconfig` 或
  `<App>_vinc_menuconfig` 編輯各自設定。
- `INSTANCE_NAME` 限 1 至 48 個 ASCII 小寫字母、數字、底線或連字號。同時執行的 App
  需使用不同身分，並分別設定 Socket Shell、UI 和已啟用的跨 App 服務監聽埠。
- 一般配置期間可在宣告 App 後或其他目錄登記 Module 與訊息。無須手動收尾，
  不支援在使用者 `DEFER` 回呼中登記。僅選入的自訂 Module 進入 App 相依及 catalog，
  未選入的 Module 目標仍可個別建置。
- 相容的 App 共用 Module 目標、訊息全集、UI server 函式庫及選用的 Python 綁定。
  工具鏈、組態、布局 ABI 與所選 Module 直譯器須一致。各 App 分別編譯 UI 接線。
  詳見 [Python 選擇規則](../../../tools/configure/README.md#module-python-selection--module-python-選擇)。

The following [System Modules](../module_system/README.md#system-modules)
always ship under `runtime/modules/native/`. Their type names are reserved.
Central waits for the enabled services' initial startup result before Tcl.
A failure is reported and supervised while other services continue. Ordinary
Module stop commands are rejected. Framework shutdown stops all services.

下列[系統 Module](../module_system/README.md#system-modules) 固定部署在
`runtime/modules/native/`，型別名稱保留。中央等候啟用服務的初次啟動結果再執行 Tcl。
失敗會回報並依監督政策安排復原，其餘服務繼續運作。一般 Module 停止命令無法關閉
這些系統服務。框架結束時會一併停止。

| Type / 型別 | Instance / 實例 | Behavior / 行為 |
| --- | --- | --- |
| `webUi` | `ui` | Starts by default. `ui disable` closes HTTP only. 預設啟動，停用介面只關閉 HTTP。 |
| `bagRecorder` | `recorder` | Starts idle. `recorder finish` ends recording. 預設待命，結束錄製後仍在運行。 |
| [`vincNetwork`](../VINC_TO_VINC.md) | `network` | Save `vinc.network_enabled=true` and restart. 保存設定後重啟 App 才啟用。 |
| [`vincControl`](../control_api/README.md) | `control` | Use `--control` once or save `vinc.control_enabled=true`. 可單次啟用或保存設定後重啟。 |

<a id="app-ownership"></a>

### App deployment ownership / App 部署清單

The [deployment tool](deploy/app_deploy.py) runs with the configuration Python.
It publishes the executable, the complete `runtime/` tree and deployment records.
Move them together, including hidden files. `.vinc-app-owner` identifies the
target, instance and layout. The JSON `.vinc-owned-files` records the build
plan, configuration, relative paths, sizes, SHA-256 digests and executable bits.
Do not edit the records. An old layout or mismatched owner requires a clean
destination. There is no migration or fallback search.

[部署工具](deploy/app_deploy.py) 使用配置用 Python。搬移時請一併攜帶執行檔、
完整 `runtime/` 和隱藏的部署紀錄。`.vinc-app-owner` 識別目標、實例與布局。
JSON 清單 `.vinc-owned-files` 記錄組態、建置計畫識別、相對路徑、大小、SHA-256
與執行權限。請勿修改這些紀錄。舊布局或身分不符時請改用乾淨目錄，不自動搬移或回退搜尋。

- **Build.** An update may overwrite edits and remove extra files anywhere in
  the owned `runtime/` tree. Keep source files and user data elsewhere.
- **Install.** `cmake --install` verifies the last successful build against the
  generated plan, receipt and manifest. Editing a source `.py` alone leaves
  the last published copy in use. Changing the plan or changing, adding or
  deleting a managed file requires a rebuild before install.
- **Local files.** Updates leave `extensions/`, `vinc_data/` and adjacent files
  untouched. They are never copied from the build tree by App installation.
  Removing the entire build directory also removes local data stored there.
- **Recovery.** Stop the App before updating it. An interrupted switch blocks
  startup while `.vinc-app-pending` exists. Retry the build or installation to
  resume recovery. If cleanup fails after commit, retrying finishes cleanup
  while retaining the new App. See [recovery rules](DEPLOYMENT.md).

- **建置。** 已確認歸屬的 `runtime/` 可整棵重建，手動修改可能被覆蓋，額外檔案也會清除。
  原始碼與存檔請放在其他位置。
- **安裝。** `cmake --install` 依生成計畫、成功憑據與清單核對最近一次成功建置。
  只修改來源 `.py` 仍交付已發布的副本。計畫變更或受管檔案被增刪修改時，請先重建再安裝。
- **本機內容。** 更新保留目的地的 `extensions/`、`vinc_data/` 與其他相鄰檔案。
  安裝不從建置端複製這些內容。若自行刪除整個 build 目錄，其中的本機資料也會消失。
- **復原。** 更新前先停止 App。切換中斷時，`.vinc-app-pending` 會阻擋啟動。
  重跑建置或安裝可接續復原。若已提交但清理失敗，重試時只續做清理。
  詳見[復原規則](DEPLOYMENT.md)。

<a id="control-client"></a>

### Local control client / 本機管理工具

In a trusted local environment, install the [Python client and CLI](../../../tools/vinc-pytools/README.md)
from a copy of `<prefix>/share/vinc/tools/vinc-pytools/`. Windows includes the matching
`vinc_control_socket.dll` for Python builds without AF_UNIX. No Module binding or
embedded interpreter is required. Anyone who can connect can issue commands and shut down the App.

在可信任的本機環境，將上述 SDK 目錄**整份複製**至可寫位置，在副本中執行以下命令。
Windows 已隨附本機 Socket 函式庫。管理端的 Python 與 App 內是否啟用 Python Module 無關。
連得上端點的程序都可下命令或要求關機。

```sh
python -m pip install .
vinc-pytools list
```

For [Control API 1.1](../control_api/README.md#health), use `vinc-pytools APP discover`
to check for `module.health` before running `vinc-pytools APP health NAME`.
Replace `APP` with the listed App name and `NAME` with the Module name.

用清單中的 App 名稱替換 `APP`，以 Module 名稱替換 `NAME`。先確認服務列出
`module.health` 再查詢業務健康。舊版不支援查詢與本次無可用回報是兩種情況。

The SDK and vinc-pytools read the framework version from [`src/VERSION`](../../VERSION).
The Control API protocol uses its own version. A version requested through
`find_package(vinc)` must match exactly. Git tags and Releases are published separately.
Matching version numbers alone do not guarantee binary compatibility. Use one SDK
build throughout and leave its installed headers and configuration intact. Rebuild
the SDK when changing layout settings. Editing the installed `config.hpp` causes
the next package lookup to fail.

框架、SDK 和 vinc-pytools 共用 [`src/VERSION`](../../VERSION)。Control API 協定獨立編版。
使用 `find_package(vinc)` 指定版本時須完全相符。Git tag 與 Release 另行發布。
相同版號不保證二進位相容，請整套使用同一次建置的 SDK。
請勿修改已安裝的標頭與設定。調整布局設定須重建 SDK，直接修改已安裝的
`config.hpp` 會使下次套件查找失敗。

**0.2.0 version alignment validation (2026-11-03):** Windows x64/MSVC 19.44 and
WSL Ubuntu 24.04/GCC 13.3 Release rebuilds and `sdk.installed_consumer` passed
(1/1 top-level suite each, including its four nested native tests). Fresh separate
prefixes report 0.2.0 in `vincConfigVersion.cmake`, `vinc_VERSION` and `profile.txt`;
exact 0.2.0 lookup succeeds and exact 0.1.4 lookup is rejected. macOS and full
Debug/Release regression were not rerun for this package-metadata-only change.

**版本同步驗證：** 上述兩平台的 Release 重建、安裝／搬移 consumer 及 EXACT 版本接受／拒絕
檢查均通過。初次探針使用了 consumer 拒絕測試刻意破壞的安裝標頭，正確遭完整性檢查拒絕；
後改用全新 prefix 通過，沒有放寬防護。原始紀錄與重跑保存在 Git 外
`build/release-v0.2.0/`，本輪未重新執行 Mac 或完整專案回歸。

## Matching-build checks / 相容性檢查

SDK application configuration and Python bindings use the same minimum-version
policy as source builds; see [Common toolchain policy](../common/README.md#build-toolchain-policy).
The SDK installs that policy with its CMake helpers. Merely finding and linking
the C++ SDK does not discover or require Python.

SDK 應用設定與 Python 綁定沿用來源建置的最低版本規則，見上述 Common 契約；
SDK 會隨 CMake helper 交付規則。單純查找及連結 C++ SDK 不會搜尋或要求 Python。

App configuration and deployment use the configuration interpreter
(`Python3_EXECUTABLE`), even for C++-only Apps. To run Python Modules, set
`CONFIG_VINC_APP_PYTHON=y` and select System or Custom Python in the App's
Kconfig file. That choice sets the binding interpreter and runtime default.
`Python_EXECUTABLE` from another CMake consumer cannot override it.
`--python PATH` overrides the interpreter for one launch, subject to ABI checks.

App 配置與部署使用配置用直譯器 `Python3_EXECUTABLE`，即使只建置 C++ App 也需要。
若要執行 Python Module，請在 App 的 Kconfig 設定 `CONFIG_VINC_APP_PYTHON=y`
並選擇 System 或 Custom Python。此選擇決定綁定建置與執行時的預設直譯器，
其他 CMake 使用端的 `Python_EXECUTABLE` 不會覆寫它。`--python PATH`
可以單次覆寫執行環境，仍須通過 ABI 檢查。

The SDK includes the [Python binding materials](../module_system/python/README.md#installed-sdk-applications--安裝式-sdk-應用)
even when its producer builds no binding. A compatible CPython development
environment lets the consumer compile the adapter against the prebuilt framework.
The interpreter and third-party Python packages remain external.

即使製作 SDK 時沒有建置 Python 綁定，套件仍交付[綁定材料](../module_system/python/README.md#installed-sdk-applications--安裝式-sdk-應用)。
使用端以相容的 CPython 開發環境編譯接線，沿用預編譯框架。直譯器與第三方套件由應用提供。

| Path relative to the executable / 執行檔旁的相對路徑 | Contents / 內容 |
| --- | --- |
| `runtime/python/vinc/` | Binding, bootstrap, ABI metadata and licenses / 綁定、啟動腳本、ABI 資訊與授權 |
| `runtime/modules/python/<ModuleType>/` | Selected `add_python_module()` sources and resources / 明列且選入的程式與資源 |
| `extensions/python/<ModuleType>/` | Locally installed `<ModuleType>.py` and supporting files / 手動安裝的同名入口與配套檔案 |

With Python enabled, startup registers native types first, then managed Python
types, then manual extensions. A colliding manual type is reported and rejected,
including case-only differences. Disabling Python retires both managed Python
trees and leaves manual extensions untouched and undiscovered.

啟用 Python 時，中央依序登記原生型別、受管 Python 型別及手動擴充。
手動項與既有型別撞名會被拒絕並回報，僅大小寫不同也算重名。
停用 Python 會清除兩處受管 Python 產物，保留手動擴充且不掃描。

On MSVC, SDK installation builds and ships a separate `/MT` (`/MTd` in Debug)
archive closure for the binding, including its Common error catalog and fmt.
This happens even when the producer builds no Python binding and requires no Python development
files in the producer. Installed Apps compile their adapter and generated message
headers with that closure; they do not recompile the framework. Central/C++ Plugins
remain `/MD` (`/MDd`). The imported `*_python_runtime` targets are internal recipe
dependencies, not a second public C++ SDK. CRT compatibility checks reject mixing
the two closures; missing installed archives reject package lookup. Do not override
the App's global CRT to select Python's private CRT.

MSVC 的 SDK 安裝會另外建置及交付 `/MT`（Debug 為 `/MTd`）庫，含 Common 錯誤表及 fmt。
即使製作者未建置 Python binding 也會交付，不要求製作者提供 Python 開發檔。
下游只編譯 Python 接線與生成訊息；中央及 C++ Plugin 維持 `/MD`／`/MDd`。
`*_python_runtime` 是內部建置相依，不是第二套公開 C++ SDK；混用 CRT 或套件缺庫會失敗。
不要修改 App 全域 CRT 來選擇 Python 的私有 CRT。

The SDK ships the binding recipe and runtime policy helper. The App carries
the generated metadata and deployment manifest. Linux/macOS retain normal system runtimes.
This adds producer build/archive storage cost, not extra runtime DLLs in each App.
Static CRT updates require rebuilding/redeploying the binding; exact SDK compiler,
configuration and Python ABI requirements are unchanged.

SDK 交付接線與 Runtime 政策工具，App 攜帶生成的 metadata 與部署清單。
Linux／macOS 維持原本系統 Runtime。增加的是製作 SDK 的編譯與 archive 容量，
不會為 App 增加額外 Runtime DLL；靜態 CRT 更新需重建與部署，原 ABI 配對要求不變。

Lookup rejects cross-compilation, multi-config generators, non-64-bit builds,
OS/compiler ID/compiler-version/configuration mismatches. A native probe compares
architecture, selected standard-library version/ABI, string size and Windows
CRT/iterator mode. Debug cannot silently fall back to Release. Direct SDK export
requires a clean prefix. Use the [SDK installer](#sdk-install-command) for managed updates.

查找時拒絕交叉編譯、多組態 generator、非 64-bit，以及 OS／編譯器種類／版本／組態不符。
本機探針比對 CPU 架構、標準庫版本／ABI、string 大小及 Windows CRT／iterator 模式。
Debug 不會自動改用 Release。直接匯出 SDK 需使用乾淨位置，受管更新請用
[SDK 安裝器](#sdk-install-command)。

These checks are conservative, not a complete ABI proof. They inspect CMake's
selected global flags; later target-local packing/ABI/CRT overrides, replacing
allocators, modified other headers, or mixing SDK artifacts remain unsupported.
System Threads/ZLIB and platform libraries remain system dependencies. Linux
glibc/libstdc++ deployment compatibility still needs validation on the deployment
machine; matching a compiler version alone does not establish it.

檢查偏保守，但不是完整 ABI 證明；探針依據 CMake 選定的全域編譯設定。
後續私自替單一 target 改 packing／ABI／CRT、替換 allocator、修改其他標頭或混合 SDK 產物仍不支援。
系統 Threads／ZLIB 及 OS libraries 仍由系統提供；Linux 部署的 glibc／libstdc++ 相容性仍須在
目標環境驗證，不能由編譯器版本相同推論。

## Tools and remaining composition / 工具與後續組裝

Installed Ribosome requires explicit `--input`, `--output` and `--template` for
desktop messages. For [Link Codec 1](../ribosome/README.md#link-codec),
replace `--template` with `--link-codec` and supply a capacity profile and a
separate output directory. The generated C++17 headers are self-contained.
It never falls back to producer checkout/build paths. The template lives at
`${vinc_DATA_DIR}/ribosome/message_sample.txt`, built-ins at
`${vinc_DATA_DIR}/messages`. Generation output belongs in the consumer's build
directory, never inside the SDK. Registration helpers provide one merged
built-in/custom message list in the consumer build.

安裝版 Ribosome 生成桌機訊息時必須明確帶入 `--input`、`--output`、`--template`，
不回退到 SDK 製作者的舊路徑。生成 [Link Codec 1](../ribosome/README.md#link-codec)
時以 `--link-codec` 指定容量清單，取代 `--template`。請另用專屬輸出資料夾。
模板位於 `${vinc_DATA_DIR}/ribosome/message_sample.txt`，內建訊息位於 `${vinc_DATA_DIR}/messages`。
生成檔只放使用者的 build，不寫回 SDK；登記 helper 統一生成內建／自訂訊息清單。

`vinc_add_app()` supplies the application identity and its own OS-reported executable
path through the designated framework seam. Low-level `ModuleManager::create()`
requires explicit limits and an absolute Host path; no generated-path fallback
remains. Applications must use framework-owned composition, not a custom main.
The installed App links the prebuilt Module Runtime as well as central services;
no standalone Host tool is included in the package.
Python typed bindings use that same consumer message list. No dynamic message interpreter is added.

`vinc_add_app()` 經指定的框架接線傳入應用身分與 OS 查得的自身路徑。
底層 `ModuleManager::create()` 必須明確傳入 limits 與 Host 絕對路徑，不再有生成路徑預設。
應用必須由框架入口組裝，不支援自訂 main。安裝式 App 同時連結預編譯 Module Runtime 與
中央服務；套件不包含獨立 Host 執行檔。
Python 綁定使用同一組應用訊息清單，不新增動態訊息直譯器。

The bundled source App now uses this same constructor. Current migration and
validation evidence is maintained in the [App composition report](../../../apps/vinc/README.md#app-composition-unification--app-組裝統一).
內建 App 已統一組裝，最新遷移與驗證結果見上述主紀錄；下方保留各階段的歷史證據。

## Validation / 驗證

<a id="app-output-validation"></a>

### Centralized App output (2026-11-06) / App 輸出集中驗收

The default App package root is now `<CMAKE_BINARY_DIR>/output/<App>/<configuration>`.
`multi_app.py` asserts the exact target-file parent for three Apps declared in
sibling directories, using both source integration and a newly installed SDK.
It then exercises native/Python Modules, official resources, concurrent Apps,
installation/relocation, failure isolation, resource repair and owned-file cleanup.

預設 App 集中到上述目錄；測試直接核對三個不同子目錄宣告的 App 實際執行檔位置，
再驗證 C++／Python Module、官方資源、並行、安裝搬移、故障隔離及資源回收。

| Environment / 環境 | Source multi-App / 來源 | Fresh installed SDK / 全新安裝 SDK |
| --- | --- | --- |
| Windows x64, MSVC 19.51.36257, CMake 4.3.2, CPython 3.13.12, Debug | Passed / 通過 | Passed / 通過 |
| WSL Ubuntu 24.04, GCC 13.3.0, CMake 3.28.3, CPython 3.12.3, Release | Passed / 通過 | Passed / 通過 |

The Windows producer reused its existing build; the WSL producer reused the
previous clean producer. Each multi-App run used fresh source/consumer trees;
installed runs also used new SDK prefixes. The bundled Windows App was rebuilt
at `output/Vinc/Debug/Vinc.exe`. Its old `params.toml` remained in place and was
not copied to the new package. Logs remain local under `build/app-output-*.log`
and WSL `/home/vinc-test/python-module-deploy-20261105/output-*.log`.

Windows／WSL producer 重用既有建置；各次使用端及 SDK 安裝位置皆為全新目錄。
Windows 內建 Vinc 已於新路徑建置成功；舊參數檔仍保留，沒有自動移轉。

A separate WSL installed-SDK configure check passed for the default root and
an explicit custom output directory, including generated deployment manifests.
This was configuration-only. Multi-configuration probes were rejected by the
existing SDK single-config contract and source Tcl integration guard; they did
not reach build/runtime validation. This change does not add multi-config support.
Debug and Release continue to use separate build trees. Full-project CTest,
Windows Release, Linux Debug and native macOS were not rerun; macOS acceptance
is tracked in the root TODO.

另以 WSL SDK 驗證自訂輸出位置及部署清單，僅做配置檢查。
Ninja Multi-Config 受到既有 SDK／Tcl 單組態契約拒絕，未進入建置或執行驗收；
本輪沒有新增多組態支援。未重跑完整 CTest、Windows Release、Linux Debug 或原生 macOS；
macOS 待驗項目見根目錄 TODO。

新版 Plugin entry 13／Param wire v3 的 Mac 乾淨 SDK producer、搬移 consumer／App／Python
已通過 Debug／Release 各三套；見 [Mac SDK 報告](MACOS_PARAM_VALIDATION.md)。
以下退出修復／FD／舊 SDK 數字保留其原始受測版本，不代表本輪重跑完整框架。

Latest Mac exit-repair results are in the [step 3 report](../osal/MACOS_EXIT_VALIDATION.md).
Original Python-enabled full CTest is Debug **151/153**, Release **152/153**;
the SDK subset passed **14/14** each. The report separately records clean
Python-disabled producers, downstream handoff, and retained integration failures.

最新退出修復的 macOS 驗證由上方報告維護；SDK 子集通過不等於原始全套全綠，
乾淨 producer／下游矩陣亦分開記錄，不沿用舊版本結果代替。

Earlier native Mac FD-repair acceptance at `a19c0d4`: the default C++ producer's
Debug/Release full CTest passed **132/132** each, including installed SDK/Python/App
checks; additional clean SDK consumer and relocated App acceptance also passed.
That revision's independent exit stress reproduced an observation gap; see the [Mac FD report](../osal/MACOS_FD_VALIDATION.md). Subsequent repair and acceptance are recorded above, without replacing that baseline failure evidence.
This configuration does not register the older Python-enabled example fixture below.

該輪 FD 修復補驗與退出調查見上述歷史報告；當時的一般整合通過不代表退出問題已修復，
也不代表下方已知的範例部署 fixture 已解決。

Earlier macOS follow-up at `627c409`: Debug/Release source and clean installed-SDK
acceptance passed within the [recorded scope](MACOS_VALIDATION.md). Original full
CTest is **125/126** per configuration; the example fixture's deployment omission
was unresolved at that time. External corrected-deployment evidence is
reported separately, not counted as an original-suite pass. The subsequent
[maintained fixture repair](../../../examples/userExampleModule/README.md#macos-deployment-fixture-gap)
passed focused native Mac Debug/Release checks; historical full-suite counts remain unchanged.

先前 `627c409` 的 macOS 補驗見相應報告；兩組乾淨 SDK 下游矩陣通過，但該輪原始全套各保留一項
範例 fixture 失敗。下方歷史結果保留其原始版本與環境範圍。

The native-only `sdk.installed_application` fixture inventories both the moved SDK
and the build/install App trees. It rejects retired Host binaries, test Hosts,
generated Host-path headers and unexpected native images, and writes sorted
SHA-256 manifests outside the inspected trees. The SDK may contain the Ribosome
build tool; an App contains its single process executable and native Plugin
libraries. `sdk.package_inventory` checks that this guard accepts valid trees and
rejects both a leftover Host and an unrelated executable.

`sdk.installed_application` 的純原生 fixture 會盤點搬移後 SDK，以及 build／install App
目錄；拒絕舊 Host、測試 Host、生成 Host 路徑標頭與非預期原生映像，在盤點目錄外輸出
排序後的 SHA-256 清單。SDK 可以含 Ribosome 建置工具；App 則只有一個程序執行檔及
原生 Plugin 庫。`sdk.package_inventory` 以正常樹、遺留 Host、額外執行檔驗證檢查器。

For a clean producer with `BUILD_TESTING=OFF`, run the application fixture directly
after building the SDK. `APPLICATION_WORK` must be a new absolute directory; it
keeps validation outputs outside the producer so that producer outputs can also
be temporarily hidden during a separate relocation check. Use the same compiler,
configuration and UI capability as the producer. The test uses the fixed central
identity `sdk-package-app`; do not run two copies concurrently on the same OS.

乾淨 SDK producer 使用 `BUILD_TESTING=OFF` 時，可在 SDK 建置後直接執行下列 fixture。
`APPLICATION_WORK` 必須是尚不存在的絕對路徑，將測試輸出放在 producer 外，方便另行
暫時移開 producer 做獨立部署檢查。編譯器、組態及 UI 能力須與 producer 一致。
此測試使用固定中央身分 `sdk-package-app`，同一 OS 上不要同時跑兩份。

```sh
cmake -DSDK_BUILD=/absolute/path/to/sdk-build -DAPPLICATION_WORK="/absolute/path/to/new package test" -DFIXTURE=/absolute/path/to/open-vinc/src/vinc/sdk/tests/installed_application -DGENERATOR=Ninja -DMAKE_PROGRAM=/absolute/path/to/ninja -DCOMPILER=/absolute/path/to/cxx -DCONFIG=Release -DWITH_UI=ON -P /absolute/path/to/open-vinc/src/vinc/sdk/tests/installed_application.cmake
```

This builds real custom-message Plugins, requires two distinct Module PIDs and
checks their OS-reported image path against the central App path. The existing
Bus/Bag/UI, orderly-shutdown, incremental-generation and feature-toggle checks
remain in the fixture. Python execution is tested separately.

fixture 建置真正自訂訊息 Plugin，要求兩個不同 Module PID，並將 Module 的 OS
執行檔路徑與中央 App 路徑比對；保留既有 Bus／Bag／UI、正常關閉、增量生成與功能切換
驗證。Python 執行由另一組測試負責。

`sdk.installed_consumer` installs to a temporary prefix, moves it, builds an
independent consumer, runs installed Ribosome, accesses generated message data,
initializes Tcl, creates/shuts down Manager services with an explicit Host path,
and verifies license copies. Negative cases cover wrong version/configuration,
Windows CRT/Linux libstdc++ ABI mismatch, changed config headers, wrong install
configuration and incompatible prefix overwrite. A consumer-header edit must
rebuild and change the executable's output, including localized MSVC builds.
The fixture deliberately calls internal Tcl initialization only to validate the
archive/resource closure; this is not a recommended user startup API.

The moved consumer also rebuilds the maintained OSAL coordination fixture against
installed targets only: one executable and two independently linked libraries.
It checks shared ownership/exclusion, deadlines, cancellation, invalid/late binding
and unloading while the owner remains alive. Test sources are copied into the
consumer workspace; they are not installed as SDK APIs or linked from producer outputs.
Current FD/spawn repair acceptance and platform limitations are recorded in the
[stage 4 evidence](../osal/FD_SPAWN_VALIDATION.md#stage-4-acceptance).

`sdk.installed_consumer` 會安裝、搬移 SDK、獨立建置外部專案，執行安裝版 Ribosome、
存取生成訊息、初始化 Tcl，並以明確 Host 路徑建立／關閉 Manager 服務及比對授權檔。
負向測試涵蓋版本／組態不符、Windows CRT／Linux libstdc++ ABI 不符、config 標頭遭修改、
錯誤安裝組態，以及禁止覆蓋不同 profile；修改使用者標頭後也須實際重編並改變程式輸出，
包含本地化 MSVC 的增量相依追蹤。
測試直接呼叫 Tcl 內部初始化僅為驗證庫與資源是否完整，不是使用者啟動框架的建議 API。

搬移後的使用端另以安裝式 target 重建既有 OSAL 協調測試：一個執行檔與兩個獨立連結庫，
驗證共用互斥、期限／取消、錯誤／過晚綁定與 owner 存活期間的卸載。
測試來源複製到使用端工作目錄，不作為 SDK API 交付，也不連結製作者的產物。

Platform results are recorded after running the tests; a successful package
configure alone is not execution evidence. macOS requires native validation.

平台結果須依實際測試記錄；套件配置成功不代表執行已通過。macOS 仍須原生驗證。

For manual `installed_consumer.cmake` runs on slow mounted filesystems,
`-DSDK_TEST_COMMAND_TIMEOUT=600` raises its per-command limit in seconds; the
default stays 90. It also reports the process result, including timeout, on failure.
This does not change production waits or CTest's separate outer timeout. Prefer a
native filesystem for large SDK resource copies; record any increased test limit
with the result.

在較慢的掛載檔案系統手動執行 `installed_consumer.cmake` 時，可明確指定
`-DSDK_TEST_COMMAND_TIMEOUT=600`（秒）；預設仍為 90，失敗會顯示包含逾時在內的執行結果。
不改正式程式等待或 CTest 外層期限；大型 SDK 資源建議使用原生檔案系統，調高測試期限
須隨驗證結果記錄。

<a id="static-python-sdk-validation"></a>

### Static Python SDK validation (2026-11-02) / Python 靜態庫交付驗證

Fresh Windows SDK producers use MSVC 19.44.35229, CMake 4.3.2, Ninja 1.13.2 and
Node 24.19.0, with UI enabled and Apps/examples/tests/Python binding disabled.
Downstream Python Apps select unmodified official CPython 3.13.12 x64 with its
original VCRUNTIME 14.42.34438.0. An isolated WinRT 3.2.1 MSVCP 14.29.30157.0 is
deliberately loaded before Vinc in external-import and Module bootstrap tests;
no system/interpreter DLL is replaced. `PYTHONMALLOC=debug` and faulthandler are enabled.

Windows SDK 由上述工具鏈全新建置，製作者不啟用 Python 綁定，使用端才選擇 Python。
測試刻意先載入舊 MSVCP，再使用 Vinc 自訂訊息、Context 服務；不替換系統或 Python DLL。

| Environment / 環境 | Result / 結果 |
| --- | --- |
| Windows Release installed Python | Full `installed_python.cmake` fixture passed (500.17 s). / 完整安裝式 Python 驗收通過。 |
| Windows Debug installed Python | Full `installed_python.cmake` fixture passed with `/MTd`, including old-DLL preloading, relocation, rejection, repair and cleanup. / Debug 完整安裝式 Python 驗收通過。 |
| Windows Release native C++ | `installed_consumer.cmake` passed: relocation, generated messages, execution, ABI/version/header rejection and incremental header rebuild. / 原生 C++ 安裝回歸通過。 |
| WSL2 Ubuntu 24.04, GCC/libstdc++ 13.3.0, Release | `installed_consumer.cmake` passed with `SDK_TEST_COMMAND_TIMEOUT=600`; the original 90-second install attempt stopped during Tcl resource copying on `/mnt/d`. / 原生 SDK 安裝、搬移與拒絕測試通過；記錄提高的測試期限，不改 Runtime 等待。 |
| WSL2 Ubuntu 24.04, GCC/libstdc++ 13.3.0, CPython 3.12.3 | Independently installed Python recipe built a shared extension and passed custom `SdkPacket` creation/serialization/deserialization. No Node/UI App fixture was used. / 安裝式 Python 接線與自訂訊息通過；未跑 Linux UI App 全流程。 |

The Python fixture moves the SDK, builds downstream with Git discovery disabled,
installs/moves the App, hides the SDK/consumer build paths, and starts from an
unrelated working directory. A native Module and Python Module exchange custom
messages and RPC/Param updates, then shut down. Schema addition/removal/failure/
recovery, Python ABI refusal, corrupted Runtime metadata isolation, missing
deployment repair and Python-disable cleanup are checked. Installed static/native
CRT mixing and a missing static archive must fail configuration; no `/MD` fallback
is permitted. User Module sources and unowned files survive managed cleanup.

測試搬移 SDK 與 App、暫藏 SDK／使用端 build 路徑，從無關工作目錄執行；驗證自訂訊息、
RPC／Param、退出回收、schema 增刪與失敗復原、ABI／metadata 拒絕、補檔與停用清理。
混用 CRT 或缺少靜態庫時須配置失敗；使用者檔案與 Module 原始碼須保留。

Artifact inspection verified 20 Python static archives per SDK configuration,
with no producer source/build path in the exported targets. Their combined size
is 21.83 MiB in Release and 52.83 MiB in Debug. These archives are SDK build inputs,
not additional App deployment files. The custom-message fixture's Python extension
is 2.09 MiB in Release and 11.72 MiB in Debug; these are current artifact sizes,
not a matched `/MD` size comparison. Its imports contain only Python and reviewed
Windows system DLLs, while the central App retains dynamic MSVC CRT imports.

產物檢查確認每個 SDK 組態含 20 個 Python 靜態庫，匯出 target 不含製作者路徑。
上述靜態庫只供 SDK 建置使用，不隨每個 App 額外部署；Python 擴充不依賴動態 MSVC CRT，
中央仍維持原本的動態 CRT。大小是本輪產物實測，並非與 `/MD` 的同條件差額比較。

Evidence is in ignored `build/runtime-policy/stage3-*.log`,
`build/runtime-policy/stage3-audit.json` and each
`sdk-{release,debug}/sdk-python-test/*.log`. Native macOS, full Linux UI/Python App
integration and repeat Application Verifier qualification are not covered here.
The earlier [static-CRT experiment](../module_system/python/MT_VALIDATION.md) and
[source-binding validation](../module_system/python/README.md#runtime-policy-rollout)
remain separate evidence, not substitutes for this installed-package test.

本輪未驗證 macOS 實機、完整 Linux UI／Python App，也未重跑 Application Verifier。
先前靜態 CRT 實驗及來源版結果另存，不把它們當成本輪 installed SDK 驗證。

<a id="macos-clean-sdk-acceptance"></a>

### Clean macOS SDK acceptance (2026-11-02) / macOS 乾淨 SDK 交付驗收

Source: `50a88325245a02ce93d33f985e763284ed3f56bc` plus the uncommitted
`codex/notification-snapshot-mutex` repair. No production implementation changed
in this acceptance round. Environment: macOS 26.3.1(a), build 25D771280a, arm64;
Apple Clang 21.0.0 (`clang-2100.1.1.101`), Apple libc++ 21.1.6, SDK 26.5,
CMake 4.4.4, Ninja 1.13.2, GIL-enabled CPython 3.12.14, Release.

A fresh producer used `VINC_INSTALL_SDK=ON`, `VINC_BUILD_UI=ON`,
`VINC_BUILD_PYTHON=OFF`, `VINC_BUILD_APPS=OFF`, `VINC_BUILD_EXAMPLES=OFF`
and `BUILD_TESTING=OFF`. Configuration and the complete build passed. Its 92
compile commands contain no Python adapter sources or `_python_runtime`
variants. The downstream Apps build their own Python extension using a venv
whose path contains Chinese characters and a space.

使用全新 SDK-only producer，關閉 Python binding、App、examples 與測試，只在下游
才啟用 Python；不是沿用先前 Python-enabled producer 的產物。上述完整建置通過，
使用端以中文／空白路徑的 CPython venv 驗證。

| Check / 檢查 | Result / 結果 |
| --- | --- |
| `installed_consumer.cmake` | Passed: moved SDK, generated messages, native execution, ABI/version/header refusal and incremental rebuild. / 原生 C++ SDK 交付通過。 |
| `installed_python.cmake` | Passed (157.13 s): Custom Kconfig default without `--python`, moved SDK/App, hidden SDK/consumer build, unrelated cwd, custom Bus/RPC/Param, distinct central/native/Python PIDs, schema add/edit/remove/failure/recovery, ABI rejection, missing override, resource repair and Python-disable cleanup. / Python-OFF 製作者、下游啟用 Python 的完整流程通過。 |
| `installed_application.cmake` | Passed (90.00 s): single process executable inventory, self-host Modules, moved deployment, custom Bus/Bag/UI, embedded/plain startup, schema regeneration and rejection checks. / 單一執行檔交付通過；SDK 清單 1233 檔、App 清單 873 檔，各只有一個程序執行檔。 |
| Installed `multi_app.py` | Passed (142.16 s): three Apps, System/Custom sharing one venv, real Host/Python execution, concurrent isolation, relocation, official Module failure handling, bounded stalled-loader test, repair and selection cleanup. / 安裝式多 App 完整流程通過。 |
| Source `multi_app.py --source` | Passed (203.75 s): the same complete multi-App fixture through source integration, using the same Chinese/space-path venv. / 來源版多 App 同一套完整流程通過。 |
| Deployment interpreter probes | **6/6 passed:** source and installed Third Apps each use a different deployment venv from PATH, reject an empty Python PATH, and accept explicit `--python` despite that empty PATH. / 兩種來源各三項通過，證明 System 未記住建置時直譯器。 |

The extra probes install Third into a fresh directory, hide its consumer build,
and, for the installed case, also hide the SDK and producer build. They run from
an unrelated cwd and verify actual `sys.executable`, native `SELF_HOST_OK`, Python
message access and complete Module shutdown. Hidden directories are restored in
`finally`. The missing-Python case must report failure while central still completes
normal shutdown; the installed-Python fixture separately verifies a native peer
remains commandable after missing-Python and wrong-ABI failures.

補充探測移開 consumer build；安裝式案例另移開 SDK 與 producer build，直接核對
新部署 venv 的 `sys.executable`。正向案例驗證 Python 訊息存取與原生 self-host，
缺 Python 案例驗證錯誤與正常收尾。原生 peer 在 Python 啟動失敗後仍可接受命令的
證據由上表 `installed_python.cmake` 提供。

**Runtime audit:** downstream `_native.cpython-312-darwin.so` imports only
`/usr/lib/libc++.1.dylib` and `/usr/lib/libSystem.B.dylib`, with no `LC_RPATH`.
The 24 installed CMake package files contain no checkout/build path reference.
The extension's deployment minimum is 26.0. The
[confirmed macOS runtime policy](../common/README.md#macos-system-runtime-decision)
is unchanged.

**Evidence and limits:** ignored `build/macos-sdk-acceptance-20261102/` contains
`run_acceptance.py`, exact commands/timings in `acceptance-results.json`, fixture
logs, `probe_runtime_selection.py`, `runtime-selection-results.json`, runtime
audits and `validation.json` with 694 source/configuration hashes.
The initial sandboxed native consumer/source multi-App attempts failed with
`OpenFileLock: Operation not permitted`; native IPC-enabled reruns are recorded
separately, without weakening framework permissions. Existing fixture timeouts
were retained. ABI refusal modifies test metadata; missing-development and
version-floor selection checks use the documented test doubles. This round
does not by itself establish Debug SDK delivery; that coverage was added by the
[Debug follow-up](#macos-debug-sdk-acceptance). Intel Mac, older macOS, other CPython minors,
arbitrary third-party extension coexistence, interactive browser/editor behavior
and benchmark results remain outside these records.

原始沙箱失敗紀錄保留，不算產品通過證據；允許原生 IPC 後的結果另存，未修改正式
權限或放寬測試期限。這是上述 arm64／Release／CPython 3.12 的功能驗收，其他平台、
組態、版本及效能不由本輪結果推論。

<a id="macos-debug-sdk-acceptance"></a>

### Native macOS Debug SDK acceptance (2026-11-02) / macOS Debug SDK 驗收

Source: `599e7af11147a0c2e678799b7b31507e1c24d663`, branch
`codex/macos-debug-acceptance`. Same macOS 26.3.1(a) arm64, Apple Clang 21.0.0 /
libc++ 21.1.6, SDK 26.5, CMake 4.4.4, Ninja 1.13.2 and GIL-enabled CPython
3.12.14 environment as the Release record above; this round uses **Debug**
framework libraries, Plugins, Apps and Python bindings, not a Py_DEBUG interpreter.
No production code, test implementation or fixture deadline changed.

The Python-enabled full Debug build and all 126 suites have passing evidence
across the initial run and its one rerun; the sleep-overlapped initial failure
and exact counts are owned by the
[Python Debug record](../module_system/python/README.md#macos-full-debug-validation).
The separate clean producer below disables Python, Apps, examples and tests,
enables SDK/UI, and builds with `CMAKE_BUILD_TYPE=Debug`. Benchmarks are disabled.

| Clean producer / downstream check | Result |
| --- | --- |
| Producer configure / complete build | Passed, 2.33 s / 43.76 s. |
| `installed_consumer.cmake` | Passed, 9.45 s: native SDK relocation, execution, ABI/version/header rejection and rebuild. |
| `installed_python.cmake` | Passed, 112.95 s: downstream-only binding, Custom venv default, custom Bus/RPC/Param, schema changes, relocation, wrong ABI/missing Python isolation, repair and cleanup. |
| `installed_application.cmake` | Passed, 81.50 s: one executable per App, real self-host Modules, Bus/Bag/UI, moved package and generation/rejection checks. |
| Installed `multi_app.py` | Passed, 129.61 s: complete multi-App fixture with a Chinese/space-path venv. |
| Source `multi_app.py --source` | Passed, 175.59 s: same fixture through source integration. |
| Deployment Python probes | **6/6 passed**, 19.29 s total: source/installed Apps each use a different deployment PATH venv, reject missing Python and accept explicit overrides. |

Debug 完整建置／CTest 與乾淨 SDK-only producer 分開驗證。上表所有交付流程通過，
包含中文／空白 venv、搬移與暫藏 SDK／build 後執行，以及 Python／原生 Module 混合
通訊、故障隔離、補檔及停用清理。沿用既有 fixture 的完整斷言，沒有為通過而修改期限。

**Audit:** the clean producer has 92 compile commands, no Python adapter build
and no MSVC Python CRT variants. Its C++ commands contain `-g` without `NDEBUG`.
Both the full-build and clean-SDK downstream Debug extensions import only system
libc++/libSystem, with no `LC_RPATH`. All 24 installed CMake package files are free
of checkout/build path references. Source/configuration hashes remained unchanged;
temporarily hidden directories were restored and no task-path child processes
remained. Temporary sleep-prevention assertions were released after testing.

Evidence is under ignored `build/macos-debug-acceptance-20261102/`:
`run_sdk_debug.py` records the exact producer/fixture commands and existing
deadlines; `acceptance-results.json` records all eight successful stages;
`probe_runtime_selection.py`, `runtime-selection-results.json`, fixture logs,
`runtime-dependencies.log` and `validation.json` preserve deployment, dependency,
source and environment evidence. Reproduce the existing installed fixtures with
`CONFIG=Debug` and source/installed `multi_app.py` with `--config Debug`; on this
Mac, tests ran under temporary `caffeinate -i -s` protection after the first full
CTest run encountered idle sleep. No persistent power setting was changed.

This closes the full macOS Debug Python/App/SDK functional-coverage gap for this
arm64/CPython 3.12 environment. It does not establish Intel Mac, older macOS,
other Python minors, arbitrary third-party extension coexistence, interactive
GUI/curses/browser acceptance or performance. No benchmarks were run.
本輪已補齊此環境的完整 Debug 功能驗收；不把結果推論到其他平台、版本或效能。

<a id="runtime-final-acceptance"></a>

### Runtime final acceptance (2026-11-02) / Runtime 整合驗收

**Native macOS follow-up:** the notification snapshot repair subsequently enabled
the Python-enabled Release producer and installed SDK/App tests on macOS arm64.
Exact results and the Python services test-path correction are maintained in the
[Mac validation record](../module_system/python/README.md#macos-snapshot-repair-validation).
The separate Python-OFF producer has now passed the
[clean macOS SDK acceptance](#macos-clean-sdk-acceptance) above.
The subsequent [Debug SDK acceptance](#macos-debug-sdk-acceptance) also passed;
the [full Debug CTest record](../module_system/python/README.md#macos-full-debug-validation)
preserves the sleep-related initial failure and unchanged rerun.
The Windows/WSL matrix below remains its original evidence, not a rerun of the
mutex repair on those platforms.

This acceptance uses the formal root `build.py` entry for fresh Release builds
with Python, UI, Bag, Apps, examples and tests enabled. Windows uses MSVC
19.44.35229, CMake 4.3.2, Ninja 1.13.2 and unmodified official CPython 3.13.12 x64.
WSL2 uses Ubuntu 24.04.5 x86_64, GCC/libstdc++ 13.3.0, CMake 3.28.3, Ninja 1.11.1
and CPython 3.12.3. Both frontend builds use Node 24.19.0.

本輪由正式根目錄 `build.py` 全新建置 Release，啟用 Python、UI、Bag、Apps、範例與測試。
Windows 保留官方 Python 原附的 Runtime DLL；Linux 使用一般非 root 帳號與原生檔案系統，
沿用系統 Runtime，沒有套用 Windows `/MT`。Linux 來源快照核對了本輪 691 個非 Markdown
第一方檔案，與 Windows 驗收來源一致。

| Environment / 環境 | Result / 結果 |
| --- | --- |
| Windows and WSL2 / Windows 與 WSL2 | Fresh formal-entry builds passed. / 正式入口全新完整建置成功。 |
| Windows Release regression | **120/120** CTests passed, run as two disjoint groups (96 + 24) to serialize UI port use with Linux validation. Includes source Python, OSAL, Bus, Module, RPC, Shell, external SDK consumer, App lifecycle, fault isolation, UI and Bag. / 來源建置的全部 120 項回歸通過，分組只為避免 UI port 干擾。 |
| Windows build/setup tooling | `python -B -m unittest discover -s tools/tests -v`: 97 passed, 22 skipped (platform-specific or opt-in integration cases), no failures. / 建置與 setup 工具測試 97 項通過、22 項跳過，無失敗。 |
| Windows installed multi-App | `multi_app.py` passed: per-App Python selection, shared binding, relocation, concurrent distinct Apps, same-name rejection, startup faults, resource repair and managed cleanup. / 多 App 組裝、Python 選取、並行隔離及部署回歸通過。 |
| Windows installed System Modules | `system_apps.py` passed: real UI bind failure, restart rate limiting, recovery after releasing the port, isolated graphs/recording and orderly shutdown. / UI 真實綁定失敗、限流恢復、錄製與關閉隔離通過。 |
| WSL2 Release integration | **13/13** selected CTests passed (674.85 s): installed Python, multi-App, System Modules, Python lifecycle/messages/services/Shell/RPC and UI graph/topics/server/Module/Shell. / Linux 本輪整合測試全數通過，不代表重跑所有元件測試。 |

The Linux installed-Python fixture also passed custom-message schema changes,
invalid-schema recovery, ABI refusal, relocation, deployment repair and
Python-disable cleanup. It kept the existing per-command test bounds on the
native filesystem. Windows-only CRT metadata/import checks are covered by the
Windows stages, not counted as Linux coverage.

Linux 安裝式 Python 另通過自訂訊息 schema 變更、錯誤復原、ABI 拒絕、搬移、部署修復
與停用清理；原生檔案系統上的重驗沿用既有各指令期限。Windows 專用 CRT metadata／
匯入檢查由 Windows 階段提供證據，不列為 Linux 已驗項目。

The Windows installed tests use the stage-three SDK producer with Python disabled;
downstream Apps enable it. Tests exercise HTTP and real subprocesses, not an
interactive browser or debugger. Elapsed test times include fixture builds and
other concurrent validation work; they are not comparative build-cost benchmarks.
The earlier WinRT/OCR and Application Verifier experiments remain separate evidence.

Windows 安裝式測試沿用第三階段「製作者關閉 Python、使用端才啟用」的 SDK。
本輪驗證 HTTP 與真實子程序，沒有操作互動瀏覽器或 debugger；測試耗時包含建置 fixture
與同期驗證負載，不用來比較 `/MD`／`/MT` 效能。先前 WinRT／OCR 與 Application Verifier
實驗另存，不把先前結果描述為本輪重跑。

An initial Linux build succeeded under `/tmp`, but WSL service startup later
removed that temporary directory. Acceptance was rebuilt under a persistent
non-root home directory. This was lost test state, not an observed framework
failure. No production waits or existing test timeouts were relaxed for that retry.

首次 Linux 建置雖成功，但 WSL 服務啟動清除了 `/tmp` 測試目錄，因此改用持久的使用者
家目錄重新建置與驗收；這是測試狀態遺失，不是已證實的框架故障，也未因此放寬正式等待
或既有測試期限。

Evidence is under ignored `build/runtime-policy/final-*.log` and
`final-windows-*.json`. The subsequently completed
[native Mac acceptance](../osal/MACOS_EXIT_VALIDATION.md#current-acceptance-status)
retains each round's scope; the [root TODO](../../../TODO.md) tracks remaining
cross-platform checks. Passing this matrix does not promise arbitrary CPython minor ABI,
third-party native-library or cross-toolchain compatibility.

證據位於上述 Git 忽略的檔案。後續 macOS 實機驗證已完成，見上述驗收總結；
根目錄 TODO 保留跨平台補驗，既有 Mac 結果維持各輪原適用範圍。不因本輪通過就承諾任意 Python minor ABI、第三方原生庫
或不同工具鏈可以混用。

### Stage-one results (2026-10-29) / 第一輪實測結果（2026-10-29）

| Environment / 環境 | Build / 建置 | Results / 結果 |
| --- | --- | --- |
| Windows 11 x64, MSVC 19.51.36257, CMake 4.3.2, Ninja 1.13.2 | Debug + Release | Installed-consumer test **1/1 each**, related regression suites **21/21 each** / 安裝測試各 1/1、相關回歸各 21/21 |
| Same Windows environment / 同上 | Release | Existing source `sdk.external_consumer` **1/1**, including custom messages/Modules/embedded startup / 原始碼外部專案 1/1，含自訂訊息、Module 與啟動腳本 |
| WSL Ubuntu 24.04.5 x86_64, GCC/libstdc++ 13.3, CMake 3.28.3, Ninja 1.11.1 | Release | Installed-consumer test **1/1**, related regression suites **21/21** / 安裝測試 1/1、相關回歸 21/21 |

The SDK build profiles disabled central apps, examples, UI and Python, and enabled
tests. This is not a rerun of the entire application/UI/Python test matrix.
Related suites cover Common, Ribosome, generated messages, Bus/Module process
integration, RuntimeServices, Shell and SDK/license delivery.

SDK 建置設定關閉中央 apps、範例、UI、Python，開啟測試；這不代表重跑整個應用／UI／Python
測試矩陣。相關回歸涵蓋 Common、Ribosome、生成訊息、Bus／Module 程序整合、RuntimeServices、
Shell、SDK 與授權交付。

An additional Linux check installed and moved the SDK, moved both producer source
and build directories out of their original locations, then configured/built/ran
a fresh external consumer successfully (**1/1**). Those temporary producer paths
were restored afterward. Windows tests relocate the SDK and remove its original
install prefix; they do not hide the full Windows source/build trees.

Linux 另將 SDK 安裝搬移，再把製作者的 source 與 build 目錄移離原位置；全新外部專案仍可
配置、建置、執行（**1/1**），驗證後已還原暫存來源。Windows 測試搬移 SDK 並移除原安裝位置，
沒有移開整個 Windows source／build。

Local evidence (ignored by Git): `build/sdk-package-{debug,release}-test.log`,
`build/sdk-package-{debug,release}-regression.log`,
`build/sdk-package-source-external.log`, `build/sdk-package-linux-final.log`,
and `build/sdk-package-linux-isolated.log`. Usable Windows SDKs were installed at
`build/sdk-stage/Debug` and `build/sdk-stage/Release`. They are local build outputs,
not published release assets. That first pass did not cover native macOS package
validation or complete application deployment; stage-two results are recorded below.

本機證據位於上述 Git 忽略的 logs；可用 Windows SDK 放在 `build/sdk-stage/Debug` 與
`build/sdk-stage/Release`，僅為本機產物，沒有發布 Release assets。
第一輪未涵蓋 macOS 原生套件驗證及完整應用部署；第二輪紀錄另列於下方。

### Stage-two validation (2026-10-29) / 第二輪驗證（2026-10-29）

The same native toolchains above built SDK profiles with UI enabled, central apps,
examples and Python disabled, and tests enabled. Node 24.19.0 built the packaged
frontend; installed consumers used neither Node nor Python. This is scoped package
and regression coverage, not the full project/platform test matrix.

沿用上表工具鏈，SDK 設定啟用 UI 與測試，關閉中央 apps、examples、Python。
Node 24.19.0 建置 SDK 的前端資源；安裝式使用端不使用 Node 或 Python。
以下是套件與相關回歸範圍，不代表重跑整個專案的所有平台測試。

| Environment / 環境 | Results / 結果 |
| --- | --- |
| Windows 11 x64 / MSVC 19.51, Debug + Release | Installed core **1/1 each**, application **1/1 each**, related regression **21/21 each**, OSAL path + UI **4/4 each** / 安裝核心、應用各 1/1，相關回歸各 21/21，路徑與 UI 各 4/4 |
| Windows Release source integration / 原始碼接線 | Existing `sdk.external_consumer` **1/1**, including embedded startup / 舊外部專案含內嵌腳本通過 |
| WSL Ubuntu 24.04.5 x86_64 / GCC 13.3, Release | Installed core **1/1**, application + path/UI **5/5**, related regression **21/21** / 安裝核心 1/1，應用加路徑／UI 5/5，回歸 21/21 |

The application fixture installs and moves a complete bundle, hides its SDK and
consumer build directories, and starts from an unrelated cwd. Two real ModuleHost
processes exchange a nested custom message via copied publication and loans, with
callback/get_last verification. Recorder writes that type; UI authenticates a local
session and decodes its preview through HTTP. Shutdown confirms all Module exits.
It also tests changed/deleted/invalid/recovered schemas, late cross-directory
registration, an edited embedded script, a plain `-S` app, no-official-Module mode,
duplicate types/second-app rejection, resource repair, and preservation/exclusion
of user files during rebuild/install. Deployment filename collisions are rejected
before any destination files are written.

應用 fixture 安裝並搬移整包，再移開 SDK 與使用者 build 目錄，從不相干的 cwd 啟動。
兩個真正的 ModuleHost 以複製及 loan 發布巢狀自訂訊息，驗證 callback／get_last。
Recorder 寫入該型別，UI 經本機 session 驗證後由 HTTP 回傳解碼預覽；關閉時確認所有 Module 退出。
另測試 schema 修改／刪除／無效／復原、延後跨目錄登記、內嵌腳本修改、一般 `-S` 應用、
排除官方 Module、拒絕重名／第二個應用、補回部署資源，以及重建／安裝保留或排除使用者檔案。
部署檔名衝突會在寫入目的地前拒絕。

Evidence is under ignored `build/sdk-stage2-*.log`. The tests exercise HTTP, not
an interactive browser session. At that stage, native macOS validation of this packaging
path and `osal::executable_path()` was pending; subsequent evidence is in
[MACOS_VALIDATION.md](MACOS_VALIDATION.md). At this historical stage, low-level Manager source defaults and installed
Python were still limited; the current composition section and Python README describe
their subsequent updates. SDK artifacts were not published as a Release in this stage.

本機證據為 Git 忽略的 `build/sdk-stage2-*.log`。UI 本輪驗證 HTTP，未操作互動瀏覽器。
該歷史輪次的套件及 `osal::executable_path()` 尚待 Mac 原生驗證；後續證據見上述 Mac 報告。
該歷史輪次仍有底層 Manager source 預設與安裝式 Python 的限制；後續更新見目前組裝段落
及 Python README。本輪次沒有發布 SDK Release 產物。
