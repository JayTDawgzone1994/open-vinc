# Link Codec 1 validation · 2026-12-20 / 線路驗證

Scope is [Ribosome's Link output](README.md#link-codec), shared with VINC Link
v0.2-r2. The generated header set was identical across native Windows, WSL and
a clean consumer of the newly installed Windows SDK. No board or macOS run.
The generator is a C++23 host tool. Only the device consumer disables RTTI
and exceptions.

| Release environment, Ryzen 7 5700X3D x86-64 | Result |
| --- | --- |
| Windows 11 build 26300, MSVC 19.51.36257, MSVC STL 145, Windows SDK 10.0.26100, CMake 4.3.2, Ninja 1.13.2 | Source 3/3, installed SDK 3/3, both generator scripts passed |
| WSL2 Ubuntu 24.04, GCC/libstdc++ 13.3.0, CMake 3.28.3, Ninja 1.11.1 | Source 3/3, both generator scripts passed |

From the VINC Link checkout with Open-VINC as sibling, use a native development
shell on each platform. The installed case additionally requires an ABI-matched
[SDK](../sdk/INSTALL.md). The three tests are `link.codec.cpp17`,
`link.codec.cpp23` and `link.codec.cross`.

```sh
cmake -G Ninja -S generation -B build/codec -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/codec
ctest --test-dir build/codec --output-on-failure

cmake -G Ninja -S generation -B build/installed -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DVINC_LINK_INSTALLED_SDK=ON -DCMAKE_PREFIX_PATH=<installed-sdk>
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

The first sandboxed Windows configuration failed during CMake's compiler probe,
before any project source compiled. MSVC reported `fatal error C1902` while
compiling `testCXXCompiler.cxx`. The same development environment outside the
sandbox completed the clean build. The first test builds also reported D9025
for overriding `/EHsc` and C4996 for the test harness's `fopen`. The final
consumer tests select exception flags per target and use `fopen_s` on MSVC.

## Results / 驗證結果

- 兩端各自從 `docs/vectors/VINC-Link-Vectors-v0.2.json` 讀取原始 13 筆正文。
  7 筆逐欄及逐 byte 往返。其餘 6 筆檢查超限路徑、拒絕的計數或布林值、偏移及原有完整內容。
  另驗 836 個截斷長度、尾端多餘資料、空容器與輸出空間不足。
- 三個桌機訊息的 schema 與線路型別相同。GimbalState、UserExampleItem、
  UserExampleFrame 的最大正文為 12／32／836 bytes，兩個 x86-64 平台的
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
