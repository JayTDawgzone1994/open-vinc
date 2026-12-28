# Multiple App composition / 多 App 組裝契約

One project can register shared Modules/messages and compose multiple independent
Apps. Source builds and installed SDK consumers use the same constructor.
一個專案可共用 Module／Message，組成多個有自己設定、腳本與部署目錄的 App。

```cmake
vinc_add_app(CameraStation
    INSTANCE_NAME camera-station
    VINC_BUILD_CONFIG camera-station.config
    STARTUP_SCRIPT startup.tcl
)
```

## Composition / 組裝

- Each App selects registered Modules through its Kconfig file. User Modules are
  not selected implicitly; unknown selections are errors. Generated symbols must
  be stable and collision-checked.
- The App always includes UI, Bag Recorder, Network and Control. Only UI and
  Recorder start by default. Python is optional and disabled by default.
- Relative config/script paths resolve against the caller's CMake source directory;
  explicitly requested missing files fail configuration. An embedded startup script
  cannot be replaced with the runtime `-S` option.
- Each App owns its catalog, generated configuration, startup script and deployment
  manifest. Compatible native Module targets compile once and are copied into each
  App that selects them. UI retains a thin App-specific Plugin target.
- Messages share the build's registered schema set; there is no per-App schema pruning.
  Python-enabled Apps share one binding and must resolve the same build interpreter.
  Different ABIs require separate build directories.

各 App 的設定與部署獨立；共用編譯產物仍須符合 ABI。未選入 Module 不需要建置，
但框架不會替使用者跳過其 CMake 已執行的相依搜尋。Python 選擇方式見
[設定工具](../../tools/configure/README.md)。

<a id="app-build-targets"></a>

## Build targets and launch paths / 建置目標與啟動路徑

Build the complete App with `cmake --build build --target CameraStation`.
This target links the internal entry and waits for all selected Modules and
resources before publishing. A subsequent build also repairs missing resources
when no relink is needed. Use the helpers below after `vinc_add_app()`.

上方指令建置完整 App。主程式在中間目錄連結，所有選用的 Module 和資源備妥後才發布。
即使無須重新連結，重跑建置也能補回缺檔。在 `vinc_add_app()` 後可使用下列函式。

```cmake
# Optional. Use the exact absolute directory supplied, including the configuration
# in the path when multiple configurations should coexist.
vinc_set_app_output_directory(CameraStation "${CMAKE_BINARY_DIR}/station/$<CONFIG>")

# Configure the native compilation separately from the published App path.
vinc_get_app_target(CameraStation entry)
target_compile_definitions(${entry} PRIVATE CAMERA_STATION_BUILD)

vinc_get_app_directory(CameraStation app_dir)
vinc_get_app_path(CameraStation app_exe)
add_test(NAME camera.help COMMAND "${app_exe}" --help)
set_tests_properties(camera.help PROPERTIES WORKING_DIRECTORY "${app_dir}")
```

The path helpers return generator expressions for tests and build commands.
Use `CameraStation` for dependencies and build it before running CTest.
`vinc_get_app_target()` is for compiler and linker settings only.

路徑查詢會回傳 CMake 生成器運算式，供測試與建置指令使用。相依目標與 CTest 前的建置都要
指定 `CameraStation`。原生目標只用來調整編譯或連結選項。自訂輸出目錄使用絕對路徑，
不自動附加組態，多組態共存時請明列 `$<CONFIG>`。

## Startup and service ownership / 啟動與服務所有權

1. Check deployment identity and completion, admit the central instance and initialize Param and Log.
2. Register ModuleTypes and start enabled official services. Wait for Ready or failure.
3. Run the App's startup script, with failures explicitly reported.

Official-Module failure does not terminate the central process or unrelated Modules.
System Module supervision and retry limits follow the
[Module System policy](../../src/vinc/module_system/README.md#system-modules).
Users control UI/recording through Shell commands, not ordinary Module stop commands.
UI disable stops its interface; it does not remove the protected System Module.
Recorder starts idle and does not resume recording automatically after a restart.

先完成官方 Module 的啟動結果，再執行 Tcl。某個服務失敗時仍繼續提供其他服務；
腳本若使用不可用功能，會收到錯誤。參數是否需要重啟依其註冊契約，不能假定
在 startup.tcl 修改的值會重新套用到已初始化的服務。

## Identity, paths and isolation / 身分、路徑與隔離

- The same `INSTANCE_NAME` cannot run twice in the applicable user/OS identity scope.
  Different names can run concurrently, with separate control endpoints and owned resources.
- Each complete App defaults to `<build>/output/<App>/<configuration>/`.
  The bundled App's CMake workspace is `<build>/intermediate/vinc/`.
- Once ownership is established, deployment can replace the entire `runtime/` tree.
  Manual extensions, live data and adjacent programs remain outside that tree.
  See the [deployment contract](../../src/vinc/sdk/DEPLOYMENT.md).
- Different instance names do not reserve different TCP ports. Current defaults are
  Socket Shell `127.0.0.1:31410` and UI port `31411`; concurrent Apps need compatible
  listener settings. Shell listener failure aborts startup; UI listener failure is
  isolated to its System Module.

已確認歸屬的 `runtime/` 可以完全重建，手動擴充放在 `extensions/`。
同名排他與不同 App 的資源隔離，不代表 TCP port 自動分配。
網路設定與套用時機見 [Network parameters](../../src/vinc/shell/NETWORK_PARAMS.md)。

## Validation / 驗證

- [Windows／WSL 原始組裝及隔離驗收](MULTI_APP_VALIDATION.md)。
- [macOS 既有來源、乾淨 SDK、兩 App 與搬移紀錄](../../src/vinc/sdk/MACOS_RECORDER_CONTROL_VALIDATION.md)。
- [SDK 使用方式](../../src/vinc/sdk/INSTALL.md)。
