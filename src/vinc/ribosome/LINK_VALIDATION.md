# Link Codec 1 validation / 線路驗證

Scope is [Ribosome's Link output](README.md#link-codec), shared with VINC Link
v0.2-r2. Windows, WSL and [macOS](#macos-2026-12-21) produced identical headers.
The generator is a C++23 host tool. The C++17 device consumer disables RTTI
and exceptions. No physical board was tested.

## Windows and WSL · 2026-12-20

| Release environment, Ryzen 7 5700X3D x86-64 | Result |
| --- | --- |
| Windows 11 build 26300, MSVC 19.51.36257, MSVC STL 145, Windows SDK 10.0.26100, CMake 4.3.2, Ninja 1.13.2 | Source 3/3, installed SDK 3/3, both generator scripts passed |
| WSL2 Ubuntu 24.04, GCC/libstdc++ 13.3.0, CMake 3.28.3, Ninja 1.11.1 | Source 3/3, both generator scripts passed |

The first sandboxed Windows configuration failed during CMake's compiler probe,
before any project source compiled. MSVC reported `fatal error C1902` while
compiling `testCXXCompiler.cxx`. The same development environment outside the
sandbox completed the clean build. The first test builds also reported D9025
for overriding `/EHsc` and C4996 for the test harness's `fopen`. The final
consumer tests select exception flags per target and use `fopen_s` on MSVC.

## Reproduction / 重現方式

From the VINC Link checkout with Open-VINC as sibling, use a native development
shell on each platform. For the installed case, set `VINC_SDK_PREFIX` to the
absolute path of the relocated, ABI-matched [SDK](../sdk/INSTALL.md).
The three tests are `link.codec.cpp17`,
`link.codec.cpp23` and `link.codec.cross`.

```sh
cmake -G Ninja -S generation -B build/codec -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/codec
ctest --test-dir build/codec --output-on-failure

cmake -G Ninja -S generation -B build/installed -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DVINC_LINK_INSTALLED_SDK=ON -DCMAKE_PREFIX_PATH="$VINC_SDK_PREFIX"
cmake --build build/installed
ctest --test-dir build/installed --output-on-failure
```

The generator probes ran as CMake scripts with the just-built tool, equivalent
to `ribosome.link_codec` and `ribosome.schema`. Use `ribosome.exe` on Windows.
Use a dedicated build directory for the probe outputs.

```sh
cmake -DGENERATOR=build/codec/host-compiler/ribosome -DWORK=build/codec/link-test -P ../open-vinc/src/vinc/ribosome/tests/link_codec_tests.cmake
cmake -DGENERATOR=build/codec/host-compiler/ribosome -DWORK=build/codec/schema-test -DTEMPLATE=../open-vinc/src/vinc/ribosome/data/message_sample.txt -P ../open-vinc/src/vinc/ribosome/tests/schema_tests.cmake
```

## Results / 驗證結果

- 兩端各自從 `docs/vectors/VINC-Link-Vectors-v0.2.json` 讀取原始 13 筆正文。
  7 筆逐欄及逐 byte 往返。其餘 6 筆檢查超限路徑、拒絕的計數或布林值、偏移及原有完整內容。
  另驗 836 個截斷長度、尾端多餘資料、空容器與輸出空間不足。
- 三個桌機訊息的 schema 與線路型別相同。GimbalState、UserExampleItem、
  UserExampleFrame 的最大正文為 12／32／836 bytes，三個主機環境的
  `sizeof(Value)` 實測為 16／40／904 bytes。Linux 裝置側程式的 `nm -uC`
  無 malloc、operator new、RTTI 或例外符號。未量測板端堆疊及 RAM。
- 路由期限不進入生成器。調整巢狀上限時，合成 Packet 的最大正文從 115 變為
  133 bytes，hash 相同。子型別增添常數後父型別 hash 改變。缺漏、重複、
  未知路徑、超大計數、空 record 展開、980／981 bytes、輸出重疊與 staging
  占用均有對應案例。
- 另在共用測試目錄用 Windows 的 `link_codec_17.exe write win.bin` 搭配
  Linux 的 `link_codec_23 read win.bin`，再由 Linux C++17 寫出、Windows C++23
  讀入。兩方向都讀回修改過的 836-byte 巢狀正文，SHA-256 均為
  `6b2e2004914a5a5bb1fd76cfcbb6c69abd1bbf2495f73af86bc4cbec6c922197`。

Generated header SHA-256 values for `generation/fixtures.limits` and the r2 definitions:

```text
560d4199dc6a8ccd0b7959bbeef84359ec74d12ac0f11fc68243db3a210e6218  codec-1.hpp
0bc47d40c0d313c200b69990bc4013c95f144f2062d0ed9a950f8cfb638d0e33  GimbalState.hpp
b83c52de124d18ce3f611f4f340de24a4c8d22eb9de81b4ea896da972bfd8a7e  UserExampleFrame.hpp
9bcee0e8fd82ae4c2e5842b67349cc5114163c72206ee5035f7b121e297e2e75  UserExampleItem.hpp
```

<a id="macos-2026-12-21"></a>

## macOS arm64 與 VINC Link v0.2.0 · 2026-12-21

Open-VINC 原版 `77ebb0cd53c61460b6537a08768bdbae555f5084` 搭配
[VINC Link v0.2.0（c17fc9a）](https://github.com/JayTDawgzone1994/vinc-link/tree/c17fc9a92cc751fab369c66fa96be504e5831c17)。
Apple M1 Pro（8 核心、16 GiB），macOS 26.7.3（25G342）、SDK 26.5、
Apple Clang 21.0.0、libc++ 210106、CMake 4.4.4、Ninja 1.13.2、Python 3.12.16。

| 驗收項目 | Debug | Release |
| --- | ---: | ---: |
| Open-VINC 的 `ribosome.*` | 5/5 | 5/5 |
| Codec 來源版／搬移 SDK 版 | 各 3/3 | 各 3/3 |
| 獨立 C++17 核心／安裝搬移後的 consumer | 4/4、1/1 | 4/4、1/1 |
| Link 完整 CTest（含 Codec）／搬移後 Desktop 換源 | 11/11、2/2 | 11/11、2/2 |

兩組態均從全新安裝並搬移的 VincSDK 重新生成。完整 Link 建置指定搬移後的 `vinc_DIR`，
並開啟 `VINC_LINK_GENERATE`、`VINC_LINK_DESKTOP` 及 `BUILD_TESTING`。Debug 補驗時另移開
原始碼與建置目錄，確認下游編譯命令未引用原路徑。首次離線安裝缺少 vue-tsc 3.3.13，
沿用原鎖檔連線安裝後通過。
兩版產生器均通過 schema 與 Link 腳本。大小寫不敏感卷上的輸入與容量目錄別名、輸出
symlink、一般檔案及既有 staging 均遭拒，原檔未變。四份標頭與雙向互讀的 836-byte
正文均符合上列 SHA-256。Debug 另驗來源版與 SDK 版跨 C++17／23 互讀 4/4。

Link 核心通過 T01–T24 共 116 步、自動復原 20 案 185 步及 G1–G13。Debug 另跑
ASan＋UBSan 4/4。主機上 Endpoint 3,536 bytes，每條 Route 1,192 bytes，兩條路由合計
5,920 bytes（含 Endpoint，不含應用、傳輸及堆疊）。

Desktop Bridge 使用真實 Context 與 Message Bus。各組態從本機切換到 Link 來源時，
讀者二進位 SHA-256 不變。Release 桌面案例另重跑 3/3。
TCP 涵蓋雙流、短寫、逾時、斷線重連及關閉回收。

### TCP loopback 成本

以 Link 的 `transport/tests/measure.py` 分別執行 `active` 和 `idle`。每輪兩次工作階段、
兩條流，活躍時交付 256 筆，來源覆蓋 32 筆，`gaps`、`rejected`、`discarded` 均為零。
Release 取各輪數值的中位數，含各輪獨立計算的 p50 與 p99。CPU 為程序 CPU 時間除以含啟停的牆鐘時間。

| 組態與樣本 | 交付筆／秒 | p50／p99（µs） | CPU 活躍／閒置 | 峰值 RSS（bytes） |
| --- | ---: | ---: | ---: | ---: |
| Debug 各 1 輪 | 6,398.7 | 128.2／542.4 | 6.75%／1.46% | 1,638,400 |
| Release 各 5 輪 | 8,362.0 | 86.1／413.1 | 23.33%／1.29% | 1,458,176 |

短測未串接桌面 Bus，無法推論持續飽和吞吐量或硬即時保證。未測跨實機互通、實體
MCU／UART／DMA 或目錄查詢第二頁精確逾時注入。Linux 專屬 PTY 案例未在 macOS 註冊。
