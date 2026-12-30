# Open-VINC

A C++23 framework for modular applications with isolated processes, shared-memory messaging, and a central control Shell. A reusable foundation for robotics, drones, games, automation, and other software.

以 C++23 開發的模組化應用框架，提供獨立程序、共享記憶體訊息交換與中央控制 Shell，作為機器人、無人機、遊戲、自動化及其他軟體的共同基礎。

For local automation, launch the App with `--control` and use [vinc-pytools](tools/vinc-pytools/README.md) from Python or the CLI.
Control is off by default. Anyone able to connect can operate the App. Rebuild every Module with the new
[`Result<CommandReply>` hook](src/vinc/control_api/README.md#reply).

需要本機自動化時，可用 `--control` 啟動 App，再用 [vinc-pytools 的 Python 介面或 CLI](tools/vinc-pytools/README.md)
連入。預設關閉，能連線的程序可操作 App。C++ Module 需改用
[`Result<CommandReply>` 簽名](src/vinc/control_api/README.md#reply)並重編。

Open-VINC prioritizes cross-platform operation, speed, low overhead, maintainability, and explicit lifecycle and failure contracts. It is under active development. This README describes the current source tree; use the documentation at your selected Git tag for a release.

Open-VINC 重視跨平台、速度、輕量、可維護性，以及明確的生命週期與失敗契約。目前持續開發中。本文件描述目前原始碼狀態，使用發行版時請閱讀對應 Git tag 的文件。

English and Traditional Chinese are paired below. Commands and code blocks are shared by both languages.

以下採英文與繁體中文上下對照，指令與程式碼共用。

## Contents / 目錄

- [Capabilities / 功能現況](#capabilities)
- [Architecture / 架構](#architecture)
- [Build and run / 建置與執行](#build-and-run)
- [Develop a Module / 開發 Module](#develop-a-module)
- [Messages and communication / 訊息與通訊](#messages-and-communication)
- [Operation and diagnostics / 操作與診斷](#operation-and-diagnostics)
- [Validation and limits / 驗證與限制](#validation-and-limits)
- [Repository and documentation / 目錄與文件](#repository-and-documentation)
- [License and attribution / 授權與署名](#license-and-attribution)

<a id="capabilities"></a>

## Capabilities / 功能現況

| Area / 項目 | Current behavior / 目前行為 |
| --- | --- |
| Module System | One process per instance, bidirectional heartbeat, shutdown supervision, restart policy, and debugger attachment support. / 每個實例獨立程序、雙向 heartbeat、關閉監督、重啟政策與 debugger 附加支援。 |
| C++ and Python | C++ Plugin libraries loaded by ModuleHost; optional system-Python Modules using native bindings. / C++ Plugin 動態庫由 ModuleHost 載入；可選用系統 Python 與原生綁定執行 Module。 |
| Context | FrameworkLoop or Manual mode; pump dispatches subscription, Param, RPC, and Shell callbacks. / FrameworkLoop 與 Manual 模式；pump 派送訂閱、Param、RPC 與 Shell callback。 |
| Messages | Ribosome compiles `.msg` definitions into typed classes with relocatable storage, strings, and nested arrays. / Ribosome 將 `.msg` 產生為具型別訊息類別，支援可重定位儲存、字串與巢狀陣列。 |
| Message Bus | Shared-memory pub/sub with multiple Publishers per ordinary Topic and [one-to-one borrowed reads](src/vinc/message_bus/DEDICATED_TOPICS.md). / 一般 Topic 支援多發布與多訂閱。專線提供一對一唯讀借用。 |
| RPC | Asynchronous typed request/response, bounded shared slots, queue-full reporting, and pump dispatch. / 非同步具型別 request／response、有界共享槽位、滿載回報與 pump 派送。 |
| Param | Typed registration, watched local caches, permissions, pump callbacks, protected A/B snapshots, and TOML persistence. / 具型別註冊、監聽快取、權限、pump callback、受保護的 A/B 快照與 TOML 保存。 |
| Shell and scripts | Console, Raw TCP Socket Shell, Tcl scripts, cancellation, and embedded startup scripts. / 互動終端、Raw TCP Socket Shell、Tcl 腳本、中斷與啟動腳本打包。 |
| Logging | Central capture of stdout/stderr and structured Error/Warn/Info/Debug records with time and Module identity. / 中央擷取 stdout／stderr，保存含時間與 Module 身分的 Error／Warn／Info／Debug 結構化紀錄。 |
| VINC to VINC | [Remote Topic subscriptions](src/vinc/VINC_TO_VINC.md) on trusted IPv4 networks. Built in and disabled by default. / 內建跨 App 訂閱，預設關閉，只適用於受信任的 IPv4 網路。 |
| Bag Recorder | SQLite recording of selected or all discovered topics, including validated images of unknown types. Player is not implemented. / 以 SQLite 錄製指定或探索到的全部 Topic，包含通過映像驗證的未知型別。Player 尚未實作。 |
| Web UI | Automatically started official Module, plugin workspace, manual-refresh Module Graph, and read-only Topic Monitor with Hz, collision/loss status, and latest-message previews. / 自動啟動的官方 Module、plugin 工作區、手動刷新 Module Graph，以及含 Hz、碰撞／漏資料狀態與最新訊息預覽的唯讀 Topic Monitor。 |

<a id="architecture"></a>

## Architecture / 架構

```text
Central Vinc / 中央
  ModuleManager + Shell/Tcl + Param + RPC + BusManager + Log
       |
       | Socket: identity, lifecycle, heartbeat, commands, control metadata
       | Socket：身分、生命週期、heartbeat、命令與控制資訊
       |
       +---- same App (Host role) ---- C++ Plugin + Context
       +---- system Python process ---- Python Module + Context

  Module <====== shared memory / 共享記憶體 ======> Module
                 Message Bus / RPC payloads
```

A C++ Module is a Plugin library, not a standalone executable. Vinc starts a separate ModuleHost process for each instance using the same App executable; the Host loads the Plugin and owns its process-level control services. Python Modules run in separate system-Python processes. Authors use the Context inherited from BaseModule instead of implementing sockets or heartbeat.

C++ Module 是 Plugin 動態庫，不是獨立執行檔。Vinc 使用同一份 App 執行檔，為每個實例啟動獨立的 ModuleHost 程序，由 Host 載入 Plugin 並持有程序級控制服務；Python Module 則在獨立的系統 Python 程序執行。開發者使用 BaseModule 繼承的 Context，不必自行實作 Socket 或 heartbeat。

Local control uses sockets. Each active Publisher writes to a shared RingBuffer. RPC uses fixed shared slots. Ordinary subscriptions deliver an independent copy. On a dedicated local Topic, a Publisher can fill a write loan directly and the receiver can read it in place during the callback.

本機控制指令走 Socket。每個已配置的 Publisher 使用自己的共享 RingBuffer，RPC 使用固定共享槽位。一般訂閱交付獨立副本。本機專線搭配發布端借寫與接收端借讀，兩端都能直接存取同一份資料。

OSAL provides general-purpose Process, Socket, Pipe, SharedMemory, SharedWord, FileLock, and path conversion facilities. Pipe is a separate byte-stream tool; Module control uses Socket. OSAL can be used independently with the standard-library-only common component.

OSAL 提供通用 Process、Socket、Pipe、SharedMemory、SharedWord、FileLock 與路徑轉換等能力。Pipe 是獨立的位元組串流工具，Module 控制使用 Socket。OSAL 可搭配只依賴標準函式庫的 common 獨立使用。

See [Module System](src/vinc/module_system/README.md), [Message Bus](src/vinc/message_bus/README.md), and [OSAL](src/vinc/osal/README.md) for ownership and failure contracts.

所有權與失敗契約詳見上述元件文件。

<a id="build-and-run"></a>

## Build and run / 建置與執行

### Requirements / 工具需求

Windows native MSVC builds require **19.44 or newer** (no patch pin). Installed SDK
ABI matching and the selected Python binding's Runtime policy still apply; see the
[toolchain contract](src/vinc/common/README.md#build-toolchain-policy).

Windows 原生 MSVC 建置最低為 **19.44**，不限制修補版；SDK 的 ABI 配對與所選 Python
綁定的 Runtime 政策仍須符合，詳見上述工具鏈契約。

- **C++23 compiler and standard library**, **CMake 3.21+**, and **Ninja**. C++23 is required, with language extensions disabled; newer toolchains may need newer CMake. / **支援所用 C++23 功能的編譯器與標準庫**、**CMake 3.21 以上**及 **Ninja**；要求 C++23 且關閉語言擴充，較新工具鏈可能需要較新 CMake。
- **Windows:** an x64 MSVC developer environment with NMAKE for Tcl. Keep build-directory paths free of spaces due to a known Tcl integration limitation. / **Windows：**使用含 NMAKE 的 x64 MSVC 開發環境；目前 Tcl 整合有已知限制，建置目錄路徑須避免空白。
- **Linux/macOS:** a suitable C++ toolchain, make, and zlib development files for Tcl. Ubuntu 22.04 is the minimum Linux target; its default GCC 11 is not the C++23 baseline. / **Linux／macOS：**適用 C++ 工具鏈、make 與 Tcl 所需 zlib 開發檔。Linux 最低目標為 Ubuntu 22.04，不以預設 GCC 11 為 C++23 基準。
- **Default Web UI build:** Node.js and npm; local validation records use Node.js 24.19.0. These are build-time tools, not browser/runtime requirements. / **預設 Web UI 建置：**需要 Node.js 與 npm，本機驗證紀錄使用 Node.js 24.19.0；部署後的瀏覽器與執行環境不需要 Node.js。
- **Optional Python SDK:** compatible 64-bit, GIL-enabled CPython and Development.Module files. The deployment environment supplies Python. / **選用 Python SDK：**需要相容的 64 位元、含 GIL 的 CPython 與 Development.Module 開發檔，部署環境自行提供 Python。
- **Application configuration:** Python 3.11+ (Python 3 only) runs the bundled Kconfig tool at configure time, even when Python Modules are disabled. Plain SDK lookup/linking does not need it. / **應用功能設定：**配置時需要 Python 3.11+（限 Python 3）執行內附 Kconfig 工具，與是否啟用 Python Module 無關；單純查找／連結 SDK 不需要。

See [Tcl integration](library/tcl/README.md), [Python SDK](src/vinc/module_system/python/README.md), and [third-party dependencies](library/README.md) for detailed requirements.

詳細需求與部署限制見上述文件。

### Prepare dependencies / 準備相依環境

Run `tools\setup.bat` on Windows, or `bash tools/setup.sh` on Ubuntu/macOS.
These scripts install/check tools, restore pinned submodules and install UI npm
dependencies. They **do not configure or build your project**. UI and optional
Python SDK prerequisites are included by default; `--no-ui` omits UI dependencies,
while `--no-python` omits Module development files but still checks the build
interpreter. Use `--check` to inspect without installing. Standalone temporary
compiler probes check toolchain capabilities. See [setup instructions](tools/README.md)
for platform requirements, environment selection and validation limits.
Use `--recommended` for the recommended installation candidates. Successful setup
remembers local tool selections for this checkout's root build wrappers; see the
[toolchain selection contract](tools/README.md#remembering-selections--記住本機工具選擇).

Windows 執行 `tools\setup.bat`，Ubuntu／macOS 執行 `bash tools/setup.sh`。
腳本安裝／檢查工具、還原固定 submodule 並安裝 UI npm 套件，**不配置或編譯使用者專案**。
預設包含 UI 與選用 Python SDK 的相依；`--no-ui` 略過 UI，`--no-python` 略過 Module 開發檔，但仍檢查建置直譯器；
`--check` 僅檢查、不安裝。工具鏈能力由獨立暫存小程式驗證。
平台需求、環境選擇與驗證限制見 [setup 說明](tools/README.md)。
`--recommended` 使用建議安裝候選；setup 成功後會記住本機工具選擇，供本 checkout 的
根目錄 build 入口使用。已合格工具保留，檢查失敗不覆寫舊紀錄。

### Configure, build, test / 配置、建置、測試

All Apps use `vinc_add_app()`. The bundled Vinc selects its examples and Python
in [apps/vinc/vinc.conf](apps/vinc/vinc.conf); UI and Recorder are mandatory System
Modules. Python defaults off. Source and installed SDK applications follow the
same [composition contract](src/vinc/sdk/INSTALL.md).

所有 App 統一使用 `vinc_add_app()`；內建 Vinc 的範例與 Python 選擇放在上述設定檔。
UI／Recorder 固定包含，Python 預設關閉。來源與安裝式 SDK 共用組裝與部署流程。

After preparing dependencies, the root build entry configures and builds in one
command. Default is Debug; CMake also builds the UI frontend when selected. Tests,
installation and dependency setup remain separate actions.

相依準備完成後，可直接使用根目錄入口配置及建置；預設 Debug，UI 前端也由 CMake
接續建置。不自動執行測試、安裝產物或補裝相依。

```bat
build.bat --jobs 4
build.bat --config Release --jobs 4
```

```sh
sh build.sh --jobs 4
sh build.sh --config Release --jobs 4
```

The shared implementation is also at the root: `py -3 build.py` on Windows,
or `./build.py` / `python3 build.py` on Linux/macOS, with the same options.

共用實作也放在根目錄：Windows 可用 `py -3 build.py`，Linux／macOS 可用
`./build.py` 或 `python3 build.py`，參數與上述入口相同。

Windows automatically prepares an x64 MSVC environment for the child build.
Outputs default to `build/windows-msvc-debug` or the corresponding platform/profile.
Use `--source` for an external project's CMake entry and `--target` for selected
Apps. See [build options and safety boundaries](tools/README.md#build-entry--統一建置入口).
The direct CMake workflow below remains supported.

Windows 自動為本次建置準備 x64 MSVC 環境；預設輸出在 `build/windows-msvc-debug`
或對應平台／組態的目錄。外部專案用 `--source` 指定入口，`--target` 選擇 App；
詳見上述工具說明。下方直接執行 CMake 的方式仍可使用。

Fresh builds omit tests by default. To build tests explicitly, run
`build.bat -DBUILD_TESTING=ON` or `sh build.sh -DBUILD_TESTING=ON`, then run CTest
separately. Existing build directories retain their cached choice; use
`-DBUILD_TESTING=OFF` once to disable tests there. This does not delete old test binaries.

全新建置預設不編譯測試。需要測試時明確加上 `-DBUILD_TESTING=ON`，再另行執行 CTest。
既有建置目錄保留快取選擇；若原本已開啟，需指定一次 `-DBUILD_TESTING=OFF`，不會刪除舊測試執行檔。

To install a reusable SDK, explicitly run `py -3 build.py --install-vinc-sdk`
on Windows or `./build.py --install-vinc-sdk` on Linux/macOS. SDK mode defaults
to Release, verifies the installed package and registers it for CMake lookup.
Replacing an existing installer-owned SDK requires confirmation. See the
[SDK installation/update contract](src/vinc/sdk/INSTALL.md#sdk-install-command).

若要安裝可重複使用的 SDK，Windows 執行 `py -3 build.py --install-vinc-sdk`，
Linux／macOS 執行 `./build.py --install-vinc-sdk`。預設 Release，安裝驗證後登記供
CMake 查找；已有本工具安裝的 SDK 時，先詢問是否更新。完整契約見上述文件。

Run from the repository root in a configured compiler environment. Restore pinned submodules first; CMake does not install npm packages automatically.

在已配置編譯器的環境中，從儲存庫根目錄執行。先還原固定版本的 submodule；CMake 不會自動安裝 npm 套件。

```sh
git submodule update --init --recursive
npm ci --prefix src/vinc/ui/web
cmake -S src -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

Use a separate directory with `-DCMAKE_BUILD_TYPE=Release` for Release. Tcl currently requires a single-configuration generator. These commands run tests on your machine; they do not imply that every platform has passed the same suite.

Release 請另用建置目錄並指定 `-DCMAKE_BUILD_TYPE=Release`。目前 Tcl 整合要求單一組態產生器。上述指令是在你的環境執行測試，不表示所有平台均已通過相同套件。

| CMake option / 選項 | Default / 預設 | Purpose / 用途 |
| --- | --- | --- |
| `VINC_BUILD_APPS` | `ON` | Build the central Vinc application. / 建置中央 Vinc 應用。 |
| `BUILD_TESTING` | `OFF` | Build tests only when explicitly enabled; run them separately with CTest. / 明確啟用才建置測試，另用 CTest 執行。 |

Python bindings are selected with `CONFIG_VINC_APP_PYTHON` in App Kconfig (default `n`).
The old `VINC_BUILD_PYTHON` and `VINC_BUILD_BAG` CMake variables no longer affect VINC;
they are not rejected or deleted. See [configuration](tools/configure/README.md#build-integration--建置整合).

Python 綁定由 App Kconfig 的 `CONFIG_VINC_APP_PYTHON` 選擇（預設 `n`）。
舊 `VINC_BUILD_PYTHON`／`VINC_BUILD_BAG` CMake 變數不再影響 VINC，也不主動拒絕或刪除。

The full source build and official SDK always prepare UI libraries/assets; Node/npm
and frontend dependencies are required even for SDK production. Linking an installed
OSAL/Common target does not start or link the UI service. Native Plugin ABI matching
requirements are unchanged.

完整來源建置及官方 SDK 固定提供 UI 能力，製作時需要 Node／npm 與前端相依。
單獨連結安裝好的 OSAL／Common 不會啟動或連入 UI 服務；原生 Plugin 的 ABI 契約不變.

### First run / 第一次執行

Start Vinc from the repository root (paths below use the wrapper's default Debug
directories; direct CMake users substitute their `-B` directory):

從儲存庫根目錄啟動 Vinc（下方採 wrapper 的預設 Debug 目錄；直接使用 CMake 時，
請換成自己的 `-B` 目錄）：

```powershell
# Windows PowerShell
.\build\windows-msvc-debug\output\Vinc\Debug\Vinc.exe
```

```sh
# Linux / GCC
./build/linux-gcc-debug/output/Vinc/Debug/Vinc
# macOS: ./build/macos-clang-debug/output/Vinc/Debug/Vinc
```

Complete Apps live under `<build>/output/<App>/<configuration>/`. The bundled
Vinc App's compilation and test workspace is `<build>/intermediate/vinc/`;
the source directory `apps/vinc/` is unchanged.

完整 App 放在 `<build>/output/<App>/<組態>/`；內建 Vinc 的編譯與測試工作資料放在
`<build>/intermediate/vinc/`，原始碼目錄 `apps/vinc/` 維持原位。

Enter the following in the **Vinc Shell**, not the OS terminal. `exampleModule` must be selected in App Kconfig; `ui status` requires the included UI Module to have started successfully.

在 **Vinc Shell** 輸入下列命令，不是在作業系統終端。`exampleModule` 需在 App Kconfig 選入，`ui status` 需 UI Module 已成功啟動。

```text
help
exampleModule
exampleNode status
ui status
```

Open `http://127.0.0.1:31411/`, then select **Topics → Topic Monitor** or **Module Graph → Module Graph**. The included UI starts before startup Tcl; Bag also starts and stays idle until commanded. In the local Vinc Shell, `exit` or Ctrl+C requests complete shutdown and waits for managed processes.

開啟 `http://127.0.0.1:31411/`，選擇 **Topics → Topic Monitor** 或 **Module Graph → Module Graph**。包含的 UI 會在啟動 Tcl 前自動啟動；Bag 同時啟動待命，收到命令才錄製。在本機 Vinc Shell 使用 `exit` 或 Ctrl+C，要求完整關閉並等待受管理程序結束。

<a id="develop-a-module"></a>

## Develop a Module / 開發 Module

Start with the runnable [C++/Python API examples](examples/userExampleModule/README.md): lifecycle and command hooks, publish/subscribe, message containers, Param, Log, and both execution modes. Typed RPC has a separate [example](examples/rpc/README.md).

建議從可執行的 [C++／Python API 對照範例](examples/userExampleModule/README.md) 開始，涵蓋生命週期與命令 hook、發布訂閱、訊息容器、Param、Log 與兩種執行模式；具型別 RPC 另有[範例](examples/rpc/README.md)。

### C++

Use `<vinc/vinc.hpp>` and inherit `BaseModule`, explicitly choosing `RunMode::FrameworkLoop` or `RunMode::Manual`. FrameworkLoop runs the pump for you; Manual implements its own `main()` and decides when to pump. Heartbeat runs separately from user callbacks.

使用 `<vinc/vinc.hpp>` 並繼承 `BaseModule`，明確選擇 `RunMode::FrameworkLoop` 或 `RunMode::Manual`。FrameworkLoop 由框架執行 pump；Manual 實作自己的 `main()` 並決定何時 pump。Heartbeat 與使用者 callback 分開執行。

After adding Open-VINC to a parent CMake project, register message directories and Plugins with the public functions:

在父 CMake 專案加入 Open-VINC 後，使用公開函式登記訊息目錄與 Plugin：

```cmake
add_subdirectory(path/to/open-vinc/src open-vinc-build)

add_message_dir("${CMAKE_CURRENT_SOURCE_DIR}/messages")
add_module(camera_module
    MODULE_TYPE_NAME camera
    SOURCES camera.cpp camera_driver.cpp
)
```

`add_module()` creates a Plugin and links `vinc::sdk`/`vinc::messages`. `MODULE_TYPE_NAME` must match the C++ `REGISTER_MODULE` declaration. The Module source chooses its instance name; complete names must be unique, without automatic numeric suffixes. Other targets explicitly link `vinc::sdk` and, when consuming messages, `vinc::messages`.

`add_module()` 建立 Plugin 並連結 `vinc::sdk`／`vinc::messages`。`MODULE_TYPE_NAME` 須與 C++ `REGISTER_MODULE` 宣告一致。實例名稱由 Module 原始碼決定，完整名稱不得重複，不會自動加數字尾碼。其他 target 若使用 SDK 或生成訊息，分別明確連結 `vinc::sdk` 與 `vinc::messages`。

The umbrella header does not include generated messages. Include `<vinc_messages/Name.hpp>` or `<vinc_messages/all_messages.hpp>` separately. See the [SDK guide](src/vinc/sdk/README.md) for dependency, source-consumer, and CMake function contracts.

整合頭檔不包含生成訊息，需另外 include `<vinc_messages/Name.hpp>` 或 `<vinc_messages/all_messages.hpp>`。相依、原始碼整合與 CMake 函式契約詳見 [SDK 指南](src/vinc/sdk/README.md)。

### Python

Enable `CONFIG_VINC_APP_PYTHON=y` in the App's Kconfig file. Select System Python (PATH) or a Custom absolute executable path there; the App uses the same selection as its runtime default. `Vinc --python PATH` overrides one invocation. `Python_EXECUTABLE` does not select VINC's interpreter; other CMake consumers may still use it. Vinc does not embed Python or install packages. See [Python selection](tools/configure/README.md#module-python-selection--module-python-選擇).

在 App 的 Kconfig 啟用 `CONFIG_VINC_APP_PYTHON=y`，並選擇 System（PATH）或 Custom 絕對路徑，建置與執行預設共用此設定。`Vinc --python PATH` 僅覆寫本次執行；`Python_EXECUTABLE` 不再選擇 VINC 的直譯器，但不禁止其他 CMake 元件使用。Vinc 不嵌入 Python、不安裝套件。

Place Modules beside Vinc as `extensions/python/<ModuleType>/<ModuleType>.py`. Vinc scans once at startup; use the ModuleType name in the same Shell as C++ Modules. Python ABI must match the native extension. Current Windows bindings use static MSVC CRT; before loading, Vinc checks the metadata and selected extension's filename/SHA-256, without inspecting or preloading MSVC Runtime DLLs. See the [Python guide](src/vinc/module_system/python/README.md#windows-msvc-runtime-載入前檢查) for the current policy and retained legacy dynamic-mode guard.

將 Module 放在 Vinc 旁的 `extensions/python/<ModuleType>/<ModuleType>.py`。中央啟動時掃描一次，在同一個 Shell 以 ModuleType 名稱啟動，與 C++ Module 操作一致。Python ABI 必須符合原生擴充。目前 Windows 綁定使用靜態 MSVC CRT；載入前檢查 metadata 與所選擴充的檔名／SHA-256，不檢查或預載 MSVC Runtime DLL。現行政策與保留的舊動態防護見 [Python 指南](src/vinc/module_system/python/README.md#windows-msvc-runtime-載入前檢查)。

<a id="messages-and-communication"></a>

## Messages and communication / 訊息與通訊

Ribosome generates typed classes from [`.msg` definitions](vinc_messages/README.md). `add_message_dir()` collects additional directories before consumers compile. Rebuild typed consumers and Python bindings for new types. Network forwarding and Recorder share validated images. Neither loads type definitions at runtime.

Ribosome 從 [`.msg` 定義](vinc_messages/README.md) 產生具型別訊息類別。`add_message_dir()` 在建置配置時收集額外目錄，生成步驟先於使用端編譯。新增型別需重建具型別的使用端及 Python 綁定。網路轉送與 Recorder 共用經驗證的映像，不會在執行期載入訊息定義。

Create local messages with `vinc::make_message<MessageType>()` and publish through Context. Local push copies into bounded shared storage; loan/commit fills it directly. Messages support MessageArray fields and nested arrays. Recoverable capacity failures return Result; invalid contract-based `[]` access is a programmer error.

使用 `vinc::make_message<MessageType>()` 建立本地訊息，透過 Context 發布。本地 push 會複製到有界共享空間，loan／commit 則直接填共享空間。訊息支援 MessageArray 與巢狀陣列。可恢復的容量失敗使用 Result，違反 `[]` 存取契約則屬於 programmer error。

Publishers set slot count and byte capacity. Subscribers report overwritten messages. A writer waits indefinitely by default while a reader protects the next slot. An optional `reader_wait_timeout` lets the writer skip a publication and report `ReaderTimeout`. A heartbeat timeout cannot release a live reader's protection.

每個 Publisher 設定槽數和單筆容量。訂閱端會回報已覆蓋的訊息。下一格受保護時，發布端預設無限等待並記錄碰撞與等待時間。設定 `reader_wait_timeout` 後，到期會略過本次發布並回 `ReaderTimeout`。心跳逾時不能解除仍在執行的讀者保護。

The framework stamps publications with publisher identity, Unix nanoseconds for calendar tracing, and a separate same-host monotonic timestamp for Bus ordering. `vinc::format_utc()` and Python `vinc.format_utc()` format the calendar timestamp. Topic names may use `/` but not `.`; Param names use `module.param` and cannot contain `/`.

框架替發布資料填入發布者身分、供日期追查的 Unix 奈秒時間，以及供 Bus 排序的同主機單調時間。可用 `vinc::format_utc()` 或 Python `vinc.format_utc()` 顯示 UTC。Topic 名稱可用 `/`，不能用 `.`；Param 使用 `module.param`，不能含 `/`。

See [Ribosome](src/vinc/ribosome/README.md), [Storage](src/vinc/components/message_storage/README.md), [Message Bus](src/vinc/message_bus/README.md), [Bus design](src/vinc/message_bus/DESIGN.md), and [RPC](src/vinc/rpc/README.md) for schema, ordering, delivery, and ownership contracts. Generator failure/recovery and isolated regression instructions are in the Ribosome guide.

Schema、排序、交付、所有權，以及生成器失敗／復原與獨立回歸測試方式，詳見上述元件文件。

<a id="operation-and-diagnostics"></a>

## Operation and diagnostics / 操作與診斷

### Shell and startup / Shell 與啟動

Vinc initializes Tcl and starts Socket Shell automatically at `127.0.0.1:31410` by default. PuTTY can connect in Raw mode. There is no authentication or encryption. Use `--shell-ip`/`--shell-port` for configuration; see [Socket Shell](src/vinc/shell/SOCKET.md) before exposing it beyond localhost.

Vinc 自動初始化 Tcl 並啟動 Socket Shell，預設為 `127.0.0.1:31410`，可用 PuTTY Raw 模式連入，目前沒有登入驗證或加密。以 `--shell-ip`／`--shell-port` 調整位址與埠；對 localhost 以外開放前，請閱讀 [Socket Shell 契約](src/vinc/shell/SOCKET.md)。

Use `Vinc -S startup.tcl` for startup scripts, `srun file.tcl` within Shell, and Ctrl+D to cancel the foreground script. `vinc_add_app(MyApp INSTANCE_NAME my-app VINC_BUILD_CONFIG app.config STARTUP_SCRIPT startup.tcl)` embeds an application's default startup script; those applications reject `-S`. See [Shell](src/vinc/shell/README.md) and [application packaging](apps/vinc/README.md).

使用 `Vinc -S startup.tcl` 執行啟動腳本，Shell 內用 `srun file.tcl` 執行其他腳本，Ctrl+D 中斷前景腳本。`vinc_add_app(MyApp INSTANCE_NAME my-app VINC_BUILD_CONFIG app.config STARTUP_SCRIPT startup.tcl)` 可內嵌應用預設啟動腳本，此類應用不接受 `-S`。詳見 [Shell](src/vinc/shell/README.md) 與[應用打包](apps/vinc/README.md)。

### Param and Log / 參數與紀錄

Modules register and watch typed parameters through `context.param`; pump updates local caches and callbacks. Shell provides `param list/get/set/save/status`. Saved values and registration defaults live in `vinc_data/<INSTANCE_NAME>/params.toml` beside Vinc. Live changes require explicit save. Existing `vinc::config` settings have not all moved to Param.

Module 透過 `context.param` 註冊與監聽具型別參數，由 pump 更新本地快取與 callback。Shell 提供 `param list/get/set/save/status`。保存值與註冊預設值位於 Vinc 旁的 `vinc_data/<INSTANCE_NAME>/params.toml`，即時調整須明確 save 才保存。既有 `vinc::config` 設定並未全部搬到 Param。

Use `context.log.error/warn/info/debug` for structured records. Existing `printf`/stdout/stderr are centrally captured without structured severity. Logs default to `vinc_data/<INSTANCE_NAME>/logs/<date>/`, 16 MiB per file and 128 MiB total. `log status` shows diagnostics; `log show on` enables structured display in the current Shell. Bounded queues can lose records under overload; accepted writes do not guarantee persistence.

使用 `context.log.error/warn/info/debug` 寫結構化紀錄；既有 `printf`／stdout／stderr 也由中央擷取，但沒有結構化等級。預設路徑為 `vinc_data/<INSTANCE_NAME>/logs/<日期>/`，單檔 16 MiB、總量 128 MiB。`log status` 查看狀態，`log show on` 開啟目前 Shell 的結構化顯示。佇列有上限，過載可能遺失紀錄；接受寫入不代表保證持久保存。

See [Param](src/vinc/param/README.md), [Log](src/vinc/log/README.md), and [OutputHub](src/vinc/output_hub/README.md) for permissions, persistence, and output contracts.

權限、保存與輸出契約詳見上述文件。

### Topic Monitor and recording / Topic 監看與錄製

The [Topic Monitor](src/vinc/ui/README.md) shows publication Hz, Publisher/Subscriber counts, collisions, lost messages, and bounded previews of compiled-in types. Unknown types still show schema and statistics. Green means no recent observed issue; yellow means collision/loss or recovery; red means prolonged Writer waiting or a preview error; gray means unavailable/stale data. These are not general application-health guarantees. Previewing creates a real Subscriber and can affect contention.

[Topic Monitor](src/vinc/ui/README.md) 顯示發布 Hz、Publisher／Subscriber 數、碰撞、漏資料與建置時已知型別的有界預覽；未知型別仍可看 schema 與統計。綠燈表示近期未觀察到問題，黃燈表示碰撞／漏資料或恢復觀察，紅燈表示 Writer 長時間等待或預覽錯誤，灰燈表示資料不可用／過期。燈號不代表所有應用功能健康；預覽會建立真正的 Subscriber，也可能增加競爭。

Use `recorder record session01 --all`, then `recorder status` and `recorder finish` in Shell. The default main SQLite database limit is 16 GiB; transaction temporary files take additional space. Capacity exhaustion or disk failure stops recording and reports the cause without shutting down Vinc. Recording can drop data when it cannot keep up. Player is not implemented. See [Bag Recorder](src/vinc/bag/README.md).

在 Shell 使用 `recorder record session01 --all` 開始錄製，以 `recorder status` 與 `recorder finish` 查看及結束。主 SQLite 資料庫預設上限為 16 GiB，交易暫存檔另占空間。達上限或磁碟失敗會停止錄製並回報原因，不關閉中央。跟不上時可能丟資料；Player 尚未實作。詳見 [Bag Recorder](src/vinc/bag/README.md)。

<a id="validation-and-limits"></a>

## Validation and limits / 驗證與限制

Windows, Linux, and macOS are target platforms with OS-specific backends. Verification varies by component and revision. Windows x64/MSVC has extensive Debug/Release records; do not infer identical Linux/macOS or compiler coverage. Component READMEs record environments, test scope, results, and remaining issues. Linux deployment also requires glibc/libstdc++ compatibility checks.

Windows、Linux、macOS 都是目標平台並有各自後端，驗證範圍依元件與版本而異。Windows x64／MSVC 有較完整的 Debug／Release 紀錄，不能推論 Linux／macOS 或各編譯器均有相同覆蓋。各元件 README 記錄環境、測試範圍、結果與待辦；Linux 部署還需核對 glibc／libstdc++ 相容性。

For example, the [Topic Monitor validation recorded on 2026-10-25](src/vinc/ui/README.md#topic-monitor-實際驗證) covers 12 related CTests in each Windows Debug/Release build, frontend type checking, and 5 Chromium tests. This is not full-project or cross-platform certification.

例如上述 2026-10-25 的 Topic Monitor 驗證包含 Windows Debug／Release 各 12 項相關 CTest、前端型別檢查與 5 項 Chromium 測試，不是全專案或跨平台認證。

<a id="windows-validation"></a>

**Validated Windows environment (2026-10-27) / Windows 已驗證環境（2026-10-27）**

| Item / 項目 | Validated version / 已驗證版本 |
| --- | --- |
| OS / 作業系統 | Windows, build **26200**, x64 |
| Compiler and standard library / 編譯器與標準函式庫 | MSVC **19.51.36257.0**, toolset / 工具集 **14.51.36231** |
| Windows SDK | **10.0.26100.0** |
| Build tools / 建置工具 | CMake **4.3.2**, Ninja **1.13.2** |
| Configuration / 組態 | Debug and Release; apps, examples, Python and Web UI enabled / 啟用 apps、examples、Python 與 Web UI |
| Source / 原始碼 | Commit **`ab236857480bdf85e81129361f517fc72fcd6935`** |

Full Debug and Release project builds succeeded. The selected OSAL, OutputHub and Log suites passed **23/23 in each configuration** (11.76 s / 8.72 s). Coverage includes Process, Pipe, submission-error wrapping, four Pipe contract cases, Socket, SharedMemory, FileLock, OutputHub integration/faults, and Log unit/process/transport. The deterministic `osal.pipe_attach_failure` test also passed separately in both configurations; it does not establish actual Windows IOCP failure injection. These were selected regression suites, not full-project CTest runs. Local logs: `build/windows-macos-followup-debug-ctest.log` and `build/windows-macos-followup-release-ctest.log`.

Debug／Release 全專案建置成功；選定的 OSAL、OutputHub 與 Log 測試兩種組態各 **23/23 通過**（11.76／8.72 秒）。範圍包含 Process、Pipe、提交錯誤包裝、四個 Pipe 契約案例、Socket、SharedMemory、FileLock、OutputHub 整合／故障，以及 Log 單元／程序／傳輸。確定性 `osal.pipe_attach_failure` 亦於兩種組態分別重跑通過，但不代表已注入 Windows IOCP 的真實失敗。這是選定套件的回歸，並非全專案 CTest。上述本機 log 保存完整結果。

<a id="linux-validation"></a>

**Validated Linux environment (2026-10-27) / Linux 已驗證環境（2026-10-27）**

| Item / 項目 | Validated version / 已驗證版本 |
| --- | --- |
| Distribution / 發行版 | Ubuntu **24.04.5 LTS**, WSL 2, x86_64 |
| Kernel / 核心 | **6.18.54.1-microsoft-standard-WSL2** |
| Compiler / 編譯器 | GCC / G++ **13.3.0** (`13.3.0-6ubuntu2~24.04.1`) |
| C library / C 函式庫 | glibc **2.39** |
| C++ standard library / C++ 標準函式庫 | libstdc++ headers / 標頭 **13.3.0**; runtime package / 執行時套件 **14.2.0-4ubuntu2~24.04.1** |
| Build tools / 建置工具 | CMake **3.28.3**, Ninja **1.11.1** |
| Configuration / 組態 | Standalone OSAL Debug, non-root user, build directory on the WSL Linux filesystem / 獨立 OSAL Debug、非 root 帳號，建置目錄位於 WSL Linux 檔案系統 |
| Source / 原始碼 | Commit **`ab236857480bdf85e81129361f517fc72fcd6935`** plus the descriptor test fix / 加上 descriptor 測試修正 |

The OSAL library and four selected test targets built successfully; **`osal.descriptor`, `osal.process`, `osal.shared_memory` and `osal.file_lock` passed 4/4**. Direct descriptor execution, an inherited-fd-3 launcher, and 20 consecutive descriptor CTest runs passed. `strace` verified real low-fd acquisition, `EMFILE` during relocation, cleanup of new names, and preservation of existing names after failed open. Five deliberately broken variants in isolated source copies were detected, and the restored copy passed. See the [descriptor findings](src/vinc/osal/README.md#待處理事項) for the original CTest fixture defect and negative controls. Logs and traces are under `build/wsl-ubuntu2404-descriptor-review/`.

OSAL library 與四個選定測試目標建置成功；**`osal.descriptor`、`osal.process`、`osal.shared_memory`、`osal.file_lock` 共 4/4 通過**。descriptor 直接執行、繼承 fd 3 的啟動方式，以及連續 20 次 CTest 均通過。`strace` 確認真正的低 fd 建立、搬移時 `EMFILE`、新建名稱回收與 open 失敗保留既有名稱；隔離副本中五個刻意破壞的版本均被攔下，還原後通過。原始 CTest fixture 問題與負向對照詳見 [descriptor 紀錄](src/vinc/osal/README.md#待處理事項)，本機 log 與 trace 保存於上述目錄。

This Linux report covers the stated OSAL paths. It does not establish a full-project Linux build, Release results, Ubuntu 22.04 deployment compatibility, or resolution of the separately deferred fd creation/spawn race. Earlier Ubuntu 22.04 / GCC 12.3 execution evidence was reported separately; it is not counted as part of this four-suite WSL run.

此 Linux 報告涵蓋上述 OSAL 路徑；全專案 Linux 建置、Release、Ubuntu 22.04 部署相容性與另列的 fd 建立／spawn 競爭問題，不在這四套 WSL 結果的範圍內。先前另有 Ubuntu 22.04／GCC 12.3 的執行驗證回報，不併入本輪測試數。

<a id="macos-validation"></a>

**macOS arm64 · 2026-12-28** — [Entry 34 / Bus v12](src/vinc/sdk/MACOS_ENTRY34_VALIDATION.md)
covers Control API 1.1, Module lifecycle, Health, Graph v5 and relocated SDKs.
最終版 Debug／Release 各 279/279，另見 [Python 部署複驗](src/vinc/sdk/MACOS_ENTRY34_VALIDATION.md#python)
與[已知大小寫限制](src/vinc/sdk/MACOS_ENTRY34_VALIDATION.md#case)。

**macOS arm64 · 2026-12-21** — See the [entry 31 / Bus v11 report](src/vinc/sdk/MACOS_ENTRY31_VALIDATION.md)
for Debug and Release results, relocated Apps, Python selection and the original failures.
本輪涵蓋[跨 App 自動探索](src/vinc/network/VALIDATION.md#macos-discovery)及
[Ribosome 與 VINC Link 互讀](src/vinc/ribosome/LINK_VALIDATION.md#macos-2026-12-21)。
下表保留最初的驗證環境。

**Validated macOS environment (2026-10-27) / macOS 已驗證環境（2026-10-27）**

| Item / 項目 | Validated version / 已驗證版本 |
| --- | --- |
| macOS | **26.3.1(a)**, OS build `25D771280a` |
| Architecture / 架構 | Apple Silicon / `arm64` |
| Compiler / 編譯器 | Apple Clang **21.0.0** (`clang-2100.1.1.101`) |
| Standard library / 標準函式庫 | libc++ **21.1.6** (`_LIBCPP_VERSION=210106`) |
| macOS SDK | **26.5** |
| Build tools / 建置工具 | CMake **4.4.4**, Ninja **1.13.2** (`1.13.2.git.kitware.jobserver-pipe-1`) |
| Web UI build tools / Web UI 建置工具 | Node.js **24.22.0**, npm **11.19.1** |
| Configuration / 組態 | Debug; apps, examples and Web UI enabled; Python disabled / 啟用 apps、examples、Web UI；停用 Python |
| Source / 原始碼 | Base commit `13204c20a361` plus local macOS fixes and Pipe contract tests / 基礎 commit 加上本機 macOS 修正與 Pipe 契約測試 |

This records a tested configuration, not a minimum macOS deployment version or a released version of Open-VINC. Minimum macOS compatibility and Intel/x86_64 support have not been established by this run.

此表記錄實際通過驗證的組合；macOS 最低部署版本仍未確立，也不代表已發布的 Open-VINC 版本。本次未驗證 Intel／x86_64 Mac。

The initial clean default Debug build including the Web UI succeeded. All 82 CTests passed across the full run (79 passed) and the corrected Socket/Log test rerun (3 passed). Frontend type checking also passed. Manual Vinc execution verified example Module commands, Web UI HTML/JS/CSS HTTP 200 responses, enabled file logging, and complete shutdown. Logs are under `build/macos-debug-fixed-*.log`.

初次乾淨的預設 Debug 建置（含 Web UI）成功；完整 CTest 首輪通過 79 項，修正 Socket／Log 測試情境後重跑其餘 3 項通過，合計 82 項均通過。前端型別檢查亦通過。另實際啟動 Vinc，確認範例 Module 命令、Web UI HTML／JS／CSS 的 HTTP 200 回應、檔案 Log 啟用及完整關閉。紀錄位於 `build/macos-debug-fixed-*.log`。

After the Pipe submission-error wrapping and contract-test additions, the full Debug project rebuilt successfully and **24/24 OSAL and OutputHub CTests passed**, including 9 new tests. This follow-up did not rerun the full project suite; do not add the two runs' counts together. [Pipe validation details](src/vinc/osal/PIPE.md#斷管與提交失敗契約測試2026-10-27) record the scope and negative controls. Local logs: `build/macos-pipe-contract-final-build.log` and `build/macos-pipe-contract-final-ctest.log`.

補齊 Pipe 提交錯誤包裝與契約測試後，完整 Debug 專案再次建置成功，**OSAL 與 OutputHub 的 24/24 項 CTest 通過**，包含新增 9 項測試。此後續回歸沒有重跑全專案套件，兩輪測試數不可直接相加；範圍與反向驗證詳見 [Pipe 驗證紀錄](src/vinc/osal/PIPE.md#斷管與提交失敗契約測試2026-10-27)。本機紀錄為 `build/macos-pipe-contract-final-build.log` 與 `build/macos-pipe-contract-final-ctest.log`。

Release, optional Python bindings, browser automation, and other operating systems were not tested in these macOS runs. Use a fresh build directory when upgrading from the original `vinc/` binary-tree layout, which collided with `Vinc` on case-insensitive filesystems; intermediate framework artifacts now live under `framework/`.

上述 macOS 驗證未涵蓋 Release、選用 Python 綁定、瀏覽器自動化或其他 OS。原本 `vinc/` 中間產物目錄與 `Vinc` 在不區分大小寫的檔案系統衝突，現改放 `framework/`；從舊布局升級時請使用新的建置目錄。

- **ABI and deployment:** native Plugins require matching toolchain, standard library, configuration, layout, and Windows CRT. The [installed C++ SDK](src/vinc/sdk/INSTALL.md) provides `find_package(vinc CONFIG REQUIRED)` and custom message/Module helpers. Multi-App stage 2 supports per-App composition with official UI/Bag and shared optional Python bindings; [stage 3](apps/vinc/MULTI_APP.md) adds independent deployment/install and automatic official startup. / **ABI 與部署：**原生 Plugin 須匹配工具鏈、標準庫、組態、布局及 Windows CRT。安裝式 SDK 提供套件查找與自訂訊息／Module helper；多 App 第二階段已接上各 App 組裝、官方 UI／Bag 與選用的共用 Python 綁定，第三階段已接上獨立部署／安裝及官方 Module 自動啟動。
- **UI scope:** Read-only Topic Monitor and a manually refreshed Module Graph are available. Module control, Param editing, Log panels, 3D panels, and browser management RPC are not wired. Trusted plugins share page privileges, not a sandbox. / **UI 範圍：**已提供唯讀 Topic Monitor 與手動刷新的唯讀 Module Graph；Module 控制、Param 編輯、Log 面板、3D 面板與瀏覽器管理 RPC 尚未接線。受信任 plugin 共用頁面權限，不是隔離沙箱。
- **Future capabilities:** native Plugin hot discovery/loading, dynamic message schemas, Bag Player, and framework-to-framework multi-machine transport are not implemented. / **未來能力：**尚未實作原生 Plugin 熱探索／載入、動態訊息 schema、Bag Player 與框架對框架的多機傳輸。
- **Failure isolation:** process boundaries limit crash propagation, but do not promise security sandboxing or hard real-time behavior. Heartbeat detects only limited liveness; resource bounds and shared-memory recovery remain explicit contracts. / **故障隔離：**程序邊界可限制 crash 連帶影響，不等於安全沙箱或硬即時保證；heartbeat 只能有限度偵測存活，資源上限與共享記憶體回收仍依明定契約。

Framework C++ APIs use `vinc::Result<T>`/`vinc::Error` for expected recoverable failures, with `vinc::error_to_string()` for diagnostics. Contract violations terminate the offending process. This does not eliminate STL, allocator, third-party, or user-code exceptions. Python API failures use Python exceptions. See [Common](src/vinc/common/README.md) and component/language guides.

框架 C++ API 以 `vinc::Result<T>`／`vinc::Error` 回報預期可恢復失敗，用 `vinc::error_to_string()` 查診斷文字；違反契約會終止違規程序。這不會消除 STL、配置器、第三方或使用者程式的例外；Python API 失敗使用 Python exception。詳見 [Common](src/vinc/common/README.md) 與元件／語言指南。

<a id="repository-and-documentation"></a>

## Repository and documentation / 目錄與文件

```text
open-vinc/
├── apps/vinc/              # Central application / 中央應用
├── examples/               # Runnable examples / 可執行範例
├── library/                # Pinned third-party dependencies / 固定版本第三方相依
├── vinc_messages/          # Built-in .msg definitions / 內建訊息定義
└── src/vinc/
    ├── common/             # Result, Error, time, contracts, config
    ├── osal/               # General-purpose OS facilities / 通用 OS 能力
    ├── components/         # concurrency, message_storage
    ├── module_system/      # BaseModule, Context, Host, Manager, Python
    ├── control_channel/    # Control sessions and heartbeat / 控制通道
    ├── message_bus/        # Shared-memory publish/subscribe / 共享記憶體發布訂閱
    ├── rpc/                # Typed request/response / 具型別請求回覆
    ├── param/              # Typed parameters and persistence / 參數與保存
    ├── output_hub/         # Process-output capture / 程序輸出擷取
    ├── log/                # Structured logging and storage / 結構化紀錄
    ├── shell/              # Console, Socket Shell, Tcl
    ├── ribosome/           # Build-time message generator / 建置時訊息產生器
    ├── bag/                # SQLite Recorder
    ├── ui/                 # Web UI Module and plugins
    └── sdk/                # <vinc/vinc.hpp> and vinc::sdk
```

Each component owns headers, implementation, tests, CMake targets, and contracts. Headers live in `include/`, internal integration headers in `include/.../detail/`, and implementation files in `src/`. Header visibility does not make detail APIs supported user interfaces.

各元件自己維護標頭、實作、測試、CMake target 與契約。標頭放在 `include/`，內部接線標頭放在 `include/.../detail/`，實作放在 `src/`；編譯器看得到 detail，不代表它是受支援的使用者 API。

| Read next / 後續閱讀 | Guide / 指南 |
| --- | --- |
| First Module and API comparison / 第一個 Module 與 API 對照 | [C++ / Python examples](examples/userExampleModule/README.md) |
| SDK integration and CMake / SDK 整合與 CMake | [SDK](src/vinc/sdk/README.md) |
| Business health / 業務健康 | [Module Health](src/vinc/module_system/MODULE_HEALTH.md) · [Control API](src/vinc/control_api/README.md#health) · `shell health NAME` · Module Graph |
| Lifecycle, Context, debugging / 生命週期、Context 與除錯 | [Module System](src/vinc/module_system/README.md), [debugging](src/vinc/module_system/DEBUGGING.md) |
| Python environment and bindings / Python 環境與綁定 | [Python SDK](src/vinc/module_system/python/README.md) |
| Definitions and containers / 定義與容器 | [Messages](vinc_messages/README.md), [Ribosome](src/vinc/ribosome/README.md), [Storage](src/vinc/components/message_storage/README.md) |
| Publication and requests / 發布與請求 | [Message Bus](src/vinc/message_bus/README.md), [RPC](src/vinc/rpc/README.md), [VINC to VINC](src/vinc/VINC_TO_VINC.md) |
| Configuration and diagnostics / 設定與診斷 | [Param](src/vinc/param/README.md), [Log](src/vinc/log/README.md), [OutputHub](src/vinc/output_hub/README.md) |
| Control and startup / 控制與啟動 | [Shell](src/vinc/shell/README.md), [Socket Shell](src/vinc/shell/SOCKET.md), [application](apps/vinc/README.md) |
| Recording and visualization / 錄製與視覺化 | [Bag](src/vinc/bag/README.md), [Web UI](src/vinc/ui/README.md), [UI plugins](src/vinc/ui/PLUGIN.md) |
| OS and synchronization / OS 與同步工具 | [OSAL](src/vinc/osal/README.md), [Concurrency](src/vinc/components/concurrency/README.md), [Control Channel](src/vinc/control_channel/README.md) |
| Development conventions / 開發規範 | [AGENTS.md](AGENTS.md), [WORKING_STYLE.md](WORKING_STYLE.md), [NAMING.md](NAMING.md) |

Third-party sources and wrappers live in [library/](library/README.md). Upstream code is kept unmodified; retain required licenses and notices when distributing dependencies and generated UI assets.

第三方原始碼與封裝集中於 [library/](library/README.md)，維持上游原樣；散布相依套件與生成 UI 資源時，請保留各自要求的授權及聲明。

<a id="license-and-attribution"></a>

## License and attribution / 授權與署名

Unless otherwise noted, Open-VINC's original source code and documentation are licensed under the **Apache License, Version 2.0** (`Apache-2.0`). See [LICENSE](LICENSE) for the complete terms and [NOTICE](NOTICE) for author attribution and project contact information.

除另有標示外，Open-VINC 的原創原始碼與文件採用 **Apache License, Version 2.0**（`Apache-2.0`）。完整條款見 [LICENSE](LICENSE)，作者署名與專案聯絡資訊見 [NOTICE](NOTICE)。

Commercial use, modification, and redistribution are permitted subject to the license terms. The software is provided on an "AS IS" basis, without warranties, as specified in LICENSE.

依授權條款允許免費商用、修改及再散布；軟體依 LICENSE 所載以「現狀」提供，不附帶保證。

Third-party dependencies and vendored files retain their own licenses and notices. See [library/](library/README.md) and the license and notice files supplied with each dependency; the Open-VINC license does not replace them.

第三方相依套件與納入的第三方檔案維持各自的授權及聲明。請參閱 [library/](library/README.md) 與各套件附帶的授權、聲明檔案；Open-VINC 的授權不取代這些要求。

[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) collects complete dependency terms and incorporated-code attributions. Apps carry it with LICENSE/NOTICE in `runtime/licenses/open-vinc/` (standalone tools use `licenses/open-vinc/`). Retain that directory when redistributing. Python and Web UI packages also carry their own copies. See [SDK license delivery](src/vinc/sdk/README.md#license-delivery).

[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) 集中保存完整相依條款及內含作品署名。
App 會連同 LICENSE／NOTICE 放入 `runtime/licenses/open-vinc/`（獨立工具使用 `licenses/open-vinc/`），再散布時一併保留；
Python 與 Web UI 套件亦各自攜帶。詳見 [SDK 授權交付](src/vinc/sdk/README.md#license-delivery)。
