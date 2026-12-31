<a id="ribosome-訊息產生器"></a>

# Ribosome message generator / Ribosome 訊息產生器

Ribosome compiles .msg into constructible/copyable C++ classes inheriting `GeneratedMessage<T>`/BaseMessage, with data/type_hash/msg_name_str/to_string and serialization. MessageArray fields share one message storage.

Ribosome 將 `.msg` 編譯成可直接建立、複製與操作的 C++ class。
每個生成 class 繼承 `GeneratedMessage<T>`／`BaseMessage`，保留 `data()`、
`type_hash()`、`msg_name_str()`、`to_string()` 與序列化介面。
陣列欄位使用 `MessageArray`，整筆訊息共同管理其儲存。

```text
# Detection.msg
uint32_t id;
float confidence;
float3 position;
uint8_t[] extra;
string label;
```

```text
# Frame.msg
uint64_t sequence;
Detection[] detections;
Detection[][] groups;
uint32_t protocol = 7;
```

```cpp
#include <vinc_messages/Frame.hpp>

auto msg = vinc::make_message<vinc::Frame>();
msg->data().sequence = 42;
auto result = msg->data().detections.resize(2);
if (result) {
    msg->data().detections[0].data().id = 10;
    auto named = msg->data().detections[0].data().label.assign("person");
    if (!named) {
        return;
    }
}
auto independent = msg->data().detections;
```

Link vinc_messages for generation/headers/Storage. Frame/Detection above are illustrative fixtures, not built-in production definitions. See [Storage](../components/message_storage/README.md) for capacity, loan, and copy contracts.

連結 `vinc_messages` 即取得生成依賴、標頭路徑及儲存 library。
Frame／Detection 是以上示例與測試 fixture，沒有加入專案的正式 `vinc_messages/messages`。
完整的容量、借用與複製契約見 [訊息儲存文件](../components/message_storage/README.md)。

<a id="語法與型別"></a>

## Syntax and types / 語法與型別

- One declaration/line, optional semicolon. // and # comments respect quoted strings.
- T[] name or T name[] supports nested dimensions, all brackets on one side; mixed/fixed[N] syntax is rejected.
- T name=value remains a **class constant**, not payload/default field. Numeric/bool/string constants only, not arrays/records.
- Type/field names start with ASCII letters, then letters/digits/underscore. Reject keywords, generated reserved names, double underscores, ribosome_ prefix.
- Empty messages are valid. Reject unknown types, duplicate fields/generated symbols/case-colliding filenames, and direct/indirect cycles including arrays.
- Limits: 1 MiB/file, 4096 bytes/line, 4096 declarations/message, 64 array dimensions. Dependency roots count 0; every record reference adds 1, max 64 along longest path independent of filename order. Storage initialization depth also max 64: root record 0, each payload field adds 1, recurse through nonarray records, stop at empty arrays/strings; constants add none. Errors include file/line.

- 一行一個宣告，分號可省略。支援 `//`、`#` 註解，字串常數內的註解字元不會截斷內容。
- `T[] name` 或 `T name[]` 表示可變陣列；可用多層 `[][]`。
  方括號需集中在型別或欄位名稱一側，不接受混用或固定長度 `[N]`。
- `T name = value` **保持既有語意：class 常數**，不占 payload，也不是欄位預設值。
  支援數值、bool 及字串常數；不接受陣列／訊息常數。
- 型別名稱與欄位名稱使用 ASCII 字母開頭，後接字母、數字、底線。
  拒絕 C++ 關鍵字、生成介面保留名、雙底線與 `ribosome_` 前綴。
- 支援空訊息。拒絕未知型別、重複欄位、生成符號衝突、大小寫檔名衝突、
  直接或間接循環引用（包括經過陣列的循環）。
- 每個定義檔上限 1 MiB、每行 4096 bytes、每個訊息 4096 個欄位／常數，
  陣列維度上限 64。相依深度以根訊息為 0、每次引用子訊息加 1，最長路徑上限 64，
  包含經過陣列的引用，不受檔名排序影響。另檢查 Storage 初始化深度：根 record 為 0，
  每個 payload 欄位加 1；非陣列子訊息繼續遞迴，空陣列／字串停止，常數不占 payload。
  此深度上限亦為 64；錯誤附來源檔及行號。

Fixed-width int8_t/uint8_t through int64_t/uint64_t generate std:: types. int8/uint8 etc are aliases. Float/double are IEEE 754 32/64-bit; bool is one byte.

固定寬度 `int8_t`／`uint8_t` 至 `int64_t`／`uint64_t` 生成 `std::` 版本。
`int8`、`uint8` 等為相同型別的輸入別名。float／double 使用 IEEE 754 32／64 bits，bool 為單 byte。

| Legacy input alias | Normalized message type |
| --- | --- |
| char | int8_t |
| short | int16_t |
| int | int32_t |
| long | int64_t |
| size_t | uint64_t |

| `.msg` 舊別名 | 正規化後的訊息型別 |
| --- | --- |
| char | int8_t |
| short | int16_t |
| int | int32_t |
| long | int64_t |
| size_t | uint64_t |

These are fixed schema rules, **independent of host sizeof(long)**. Native assignments use ordinary conversions with caller-managed narrowing. String generates MessageString bytes, never std::string pointers. No mandatory UTF-8 validation; explicit runtime lengths can preserve NUL.

這是訊息語言的固定規則，**不依 host 的 `sizeof(long)` 改變**。
原生 C++ 數值可透過一般轉換指定給欄位，呼叫端仍須注意自己的縮窄轉換。
string 生成 `MessageString`，以 byte 序列表示，沒有把 `std::string` 的內部指標放入映像。
目前不強制 UTF-8 驗證；嵌入零 byte 的執行期字串可用明確長度指定。

Floating constants parse as declared float/double, reject overflow/underflow, and emit scientific literals with round-trip precision, retaining negative zero/the existing nan special case. Leading zero is not octal. String escapes support newline/CR/tab/NUL/quote/backslash; NUL consumes no following digits. Byte escapes plus explicit string_view length preserve NUL, UTF-8, and literal ${...}.

浮點常數以宣告的 float／double 解析，拒絕超出可表示範圍（含解析下溢）的輸入，
再輸出具有足夠往返精度的科學記號 literal；保留負零與既有 `nan` 特例。
前導零沒有八進位含義。字串常數支援 `\n`、`\r`、`\t`、`\0`、`\"`、`\\`；
`\0` 只表示一個零 byte，不吞入後面的數字。生成器使用逐 byte escape 與明確長度
建立 string_view，保留內嵌零、UTF-8 bytes 及 `${...}` 文字。

<a id="布局識別與相容性"></a>

## Layout, identity, compatibility / 布局、識別與相容性

Schema includes field order, normalized types/dimensions/nested identities. Length-delimited SHA-256 input includes format version/name/fields/constants/dependency hashes, using its first 64 bits with within-run collision checks. Comments/aliases do not change hash; child changes propagate. This identifies compatibility, not cryptographic authentication or a guarantee against 64-bit collisions across builds.

生成 schema 包含欄位順序、正規化型別、陣列維度與巢狀訊息識別。
SHA-256 輸入採長度分隔，包含格式版本、訊息名、欄位、常數及相依訊息 hash，
取前 64 bits 作為識別；同次生成檢查碰撞。
註解及型別別名不影響 hash，子訊息變更會影響所有引用它的父訊息。
這是相容性識別，不是密碼學認證；不承諾不同建置間絕對無 64-bit 碰撞。

Current [v2 images](../components/message_storage/README.md) reject legacy raw-field/v1-array formats. Serialize/deserialize return `Result<void>`; serialization appends one image, failed deserialization preserves payload/binding/offset with specific errors. No-offset decode rejects trailing bytes; offset decode advances only on success. See [decode migration](../components/message_storage/README.md#解碼介面收尾2026-10-05). from_bytes is the normal one-copy receive path; deserialize also replaces existing content to preserve binding and is not that fast path.

新版使用 [v2 訊息映像](../components/message_storage/README.md)，與舊逐欄位 raw 序列化及 v1 陣列映像不相容。
`serialize()` 與 `deserialize()` 均回傳 `Result<void>`；前者成功時附加完整映像到 vector，
後者失敗保留目標 payload、binding 與 offset，並保留具體錯誤分類。
無 offset 版本拒絕尾端多餘資料；帶 offset 版本支援串接訊息，成功才推進 offset。
錯誤分類與原生布局 helper 的移除見 [Message Storage 解碼介面收尾](../components/message_storage/README.md#解碼介面收尾2026-10-05)。
正常接收路徑用 `T::from_bytes()` 複製一次，`deserialize()` 為保留目標 binding
還需要內容替換，不是單次複製的接收快速路徑。

Scalar fields use bindable `Scalar<T>`, not native members; assignment/conversion work, but exact-type templates should use get(). Generated classes/Data_t do not promise aggregate initialization or old object layout.

純量欄位目前為可綁定的 `Scalar<T>`，不是原生 T 成員；一般賦值與轉換可用，
需要精確原生型別的模板呼叫使用 `.get()`。訊息類別／Data_t 已不保證 aggregate 初始化或舊的記憶體布局。

<a id="容器契約與生成代理2026-10-04"></a>

## Container contracts and generated proxies (2026-10-04) / 容器契約與生成代理（2026-10-04）

- MessageArray [] allocates nothing; nested elements are lightweight values, record.data builds `Data_tRef<ReadOnly>`, without owning messages/caches.
- Use auto element or range-for auto, retaining borrowing on copy. Const/Snapshot proxies remain read-only when copied.
- at returns `Result<T>` independent local copies; set/assign return Result.
- Owning class/Data_t/String/Array whole copy/move assignment is deleted; owning copy/move construction remains. Data_t rvalues still copy locally, without a backing-transfer promise. Scalar assignment stays.
- Generated DataRef/ReadOnly/<Message>Data_tRef conflicts are rejected before output like existing reserved names.
- Invalid []/expired handles/iterators/revoked loans use Common fatal contracts, without AccessError. Recoverable capacity uses Result; ordinary allocation/user exceptions retain boundaries.

- `MessageArray::operator[]` 不配置資源；巢狀元素回傳輕量 proxy value，record 的
  `data()` 建立 `Data_tRef<ReadOnly>` 欄位集合，不建立 owning message／wrapper cache。
- 使用 `auto element = array[i]` 或 `for (auto element : array)`；複製 proxy 仍借用原資料。
  const／Snapshot 路徑產生唯讀 proxy，複製後不會取得寫入權限。
- `at()` 回傳 `Result<T>`，訊息／巢狀容器為獨立本機副本；`set()` 與 `assign()` 回傳 Result。
- owning class、Data_t、MessageString 及 MessageArray 的整筆 copy／move assignment 已刪除；
  owning class 的複製／移動建構保留；`Data_t` 的 rvalue 仍由 copy constructor
  建立獨立本機內容，不承諾移交 backing。純量欄位及純量元素 `=` 保留。
- 新增生成名稱 `DataRef`、`ReadOnly` 及 `<訊息名>Data_tRef` 的衝突檢查；
  與既有名稱檢查同樣在生成前拒絕，避免產生無法編譯的 C++。
- 越界 `[]`、失效 handle／iterator 與撤銷借用後存取走 common contract handler，沒有 AccessError。
  容量等預期失敗用 Result；一般 C++ 配置／使用者例外政策維持既有邊界。

That change did not alter hashes/v2/schema syntax; consumers regenerate/adapt APIs. message.access uses real generated types to check first-access zero allocation, read-only propagation, proxies, and copies.

生成 schema hash、v2 映像及 `.msg` 語法未改；消費端需重新生成標頭並適配上述 API。
`message.access` 使用實際生成的 class 驗證首次存取零配置、唯讀、代理與獨立副本。

<a id="生成流程"></a>

## Generation workflow / 生成流程

Only data/message_sample.txt is the template; DO_INCLUDE_DEPENDENT_MESSAGES and DO_MESSAGE_CLASS each occur exactly once. The old include/ribosome/message_sample.hpp is only a redirect. Unknown/duplicate/unterminated/missing tags fail before insertion; generated constants are never reparsed as template tags.

唯一模板是 `data/message_sample.txt`，必要標籤為 `DO_INCLUDE_DEPENDENT_MESSAGES`
與 `DO_MESSAGE_CLASS`。舊 `include/ribosome/message_sample.hpp` 只留下導向說明。
原模板的兩個必要標籤各需出現一次；未知、重複、未結束或缺少標籤立即失敗。
驗證在插入生成內容之前完成，不重新解析訊息常數中的文字。

Default input vinc_messages/messages, output build-local generated/include/vinc_messages. CMake supplies explicit UTF-8 C++ defaults; Windows CLI uses UTF-16 and POSIX native bytes. No ANSI path conversion; generator diagnostics are UTF-8 without OSAL runtime dependency. Tool/test CLI is also supported:

預設輸入為 `vinc_messages/messages`，輸出為本次建置目錄的 `generated/include/vinc_messages`。
路徑由 CMake 設定：預設值使用明確的 C++ UTF-8 字面值，Windows CLI 使用原生
UTF-16 參數，POSIX CLI 保留原生 path bytes。Windows 路徑不經 ANSI code page，
生成器自有的路徑診斷輸出 UTF-8；不新增 OSAL runtime 相依。也支援測試／工具使用：

```text
ribosome --input PATH --input OTHER_PATH --output PATH --template PATH
```

Reserve the output directory for generated files. Each build validates all inputs
and renders all message headers, including the catalogs. Ribosome moves the prior
tree into private staging before validation. It reuses a standalone regular file
only when the new bytes match exactly, preserving its modification time. It replaces
changed, missing or linked files and drops obsolete entries. Only a complete set is
published. Invalid messages or templates leave no fallback. This reuse policy
applies to message classes and catalogs. Link Codec generation is unchanged.

輸出目錄只放生成檔。每次建置都會重新驗證所有輸入、計算訊息標頭及清單。
驗證前，Ribosome 先把舊輸出移入本次暫存目錄。獨立的一般檔案只有在內容逐位元組
相同時才沿用，保留原修改時間。內容改變、遺失或連結的檔案會重新產生，多餘檔案
會移除。整組成功後才發布，訊息或模板有誤時不使用舊輸出。Link Codec 生成流程不變。

Reject symlink outputs and outputs containing inputs or the template. A sibling
`.ribosome-stage` directory blocks another run. Check that the original generator
has stopped before cleaning up an interrupted run.

輸出目錄不可為符號連結，也不可包含輸入或模板。同層已有 `.ribosome-stage`
暫存目錄時會拒絕執行。若生成中斷，請先確認原程序已結束再清理。

<a id="程式碼閱讀入口"></a>

### Implementation entry points / 程式碼閱讀入口

- load sorts inputs/checks names/sizes; parse_fields/declaration handle syntax, names, dimensions, normalization.
- validate_constant separates string/bool/float/integer with dedicated numeric range helpers.
- resolve tracks VisitState and longest dependency/initialization depths, retaining field/length-prefix/child-hash ordering.
- generate calls emit helpers for includes/schema/Data_t/metadata/construction/assignment/access/text, producing expanded C++ functions.
- `make_ligand()` validates paths, acquires staging, resolves the input schemas and publishes the complete set. `stage_header()` compares each rendered header against the prior file. `StagingDirectory` cleans only its own directory.
- sha256.hpp handles updates/padding/schedule/compression/digest. Conventional a–h working names remain; other state/capacity is named.

- `Ribosome::load()`：排序輸入、檢查訊息名稱／檔案大小；`parse_fields()` 讀取宣告，
  `parse_declaration()` 處理欄位名稱、陣列維度與型別正規化。
- `validate_constant()`：區分字串、bool、浮點與整數；數值範圍檢查由
  `floating_constant()`／`integer_constant()` 負責。
- `Ribosome::resolve()`：使用 `VisitState` 呈現相依遍歷狀態；保留原本逐欄位、
  長度前綴、子訊息 hash 的輸入順序；快取最長相依與初始化深度。
- `Ribosome::generate()`：依序呼叫 `emit_*` helper，組合相依標頭、schema、Data_t、
  訊息 metadata、建構／指派、資料存取與文字表示。生成器直接產出展開後的 C++ 函式。
- `make_ligand()` 驗證路徑、取得暫存目錄、解析相依並發布完整輸出。
  `stage_header()` 逐檔比對新舊內容。`StagingDirectory` 僅清理本次取得的目錄。
- `sha256.hpp`：分段輸入、padding、message schedule、compression 與 digest 輸出。
  `a`～`h` 保留 SHA-256 慣用工作字名稱；其他狀態與容量使用具名值。

Build-time input/field/depth limits are named in ribosome.cpp, separate from runtime capacities/Param. SHA constants/rounds/shifts belong to the hash implementation. The readability pass preserved CLI/API/error/exception/schema policy.

編譯工具的輸入大小／欄位數／深度上限集中具名於 `ribosome.cpp`，數值維持原樣；
這些是建置時 `.msg` 的驗證限制，與執行期訊息容量及 Param 分開。
SHA-256 的區塊大小、輪數、位移與常數表仍由雜湊實作維護。
本輪保留既有 CLI、公開 API、錯誤回傳／例外政策與 schema 格式。

<a id="測試"></a>

## Tests / 測試

- ribosome.hash: standard vectors, chunked/reused updates,55/56/63/64/65-byte padding, NUL/high bytes.
- ribosome.schema covers syntax, aliases, dependencies, cycles, constants, incremental generation, repair and failure recovery.
- ribosome.link_codec: capacity profiles, wire limits, schema identity and output protection.
- ribosome.generated: compiled constants/names/static_asserts, negative zero/NaN, fields/assign/move.
- ribosome.names: name and hash lookups, including unknown entries.
- message.generated: real generated APIs/process data paths.
- tests/ribosome_generation.cmake: isolated source/build failure/recovery/header/nesting checks; its later stale assumptions are listed below.

- `ribosome.hash`：標準 SHA-256 向量、分段更新與重複使用，另含 55／56／63／64／65-byte
  padding 邊界及內含零 byte／高位元 byte 的輸入。
- `ribosome.schema` 驗證語法、別名、相依 hash、循環、常數範圍、增量生成、缺檔修復及失敗清理。
- `ribosome.link_codec`：容量清單、線路上限、schema 識別與輸出保護。
- `ribosome.generated`：實際編譯常數／名稱回歸 fixture，以 static_assert 驗證生成值，
  並執行負零、NaN、欄位操作、assign 與移動建構。
- `ribosome.names`：名稱與 hash 雙向查詢，含未知項目。
- `message.generated`：實際生成 class 的功能與跨程序資料驗證。
- `tests/ribosome_generation.cmake`：獨立來源副本中的建置失敗、復原、逐一標頭編譯與正式模板的巢狀訊息實例化。

See [incremental build validation](INCREMENTAL_VALIDATION.md), the [platform reports](../../../README.md#validation-and-limits) and
[Link Codec 1 validation](LINK_VALIDATION.md) for source and installed SDK coverage.

各平台的驗證範圍見[平台報告](../../../README.md#validation-and-limits)。
來源版與搬移 SDK 的互讀及成本見 [macOS Debug／Release 驗收](LINK_VALIDATION.md#macos-2026-12-21)。

<a id="可讀性整理驗證2026-10-04"></a>

### Readability validation (2026-10-04) / 可讀性整理驗證（2026-10-04）

- Windows x64/MSVC full Debug/Release builds, generated consumers/SDK headers passed.
- Hash/schema/generated-message/Bus Module/SDK/Bus Shell passed **6/6** each (12.11 s/6.85 s).
- 13 headers had equal C++ tokens after common formatting/braces/comment exclusion; 11 hashes matched.
- Isolated Debug generation script passed 13 steps: individual headers, regeneration, missing/empty templates, missing/invalid inputs, cleanup/recovery, full build/nested production template.
- No Linux/macOS validation; dependency-depth concern was subsequently fixed below.

- Windows x64／MSVC：Debug、Release 完整建置成功，包含生成標頭使用端及 SDK 標頭編譯。
- `ribosome.hash`、`ribosome.schema`、`message.generated`、`message_bus.module`、
  `sdk.consumer`、`message_bus.shell`：Debug 6/6 通過（12.11 秒），Release 6/6 通過（6.85 秒）。
- 比對整理前後的正式訊息與 fixture：13 份生成標頭在統一排版、補齊既有單行 if 的
  大括號並排除註解後，C++ token 相同；11 個 schema hash 全數保持相同。
- `tests/ribosome_generation.cmake`：獨立 Debug 來源副本的 13 個步驟全部通過，包含
  逐一標頭編譯、重複生成、缺失／空模板、缺失／無效輸入、失敗清理及復原、完整建置、
  正式模板的巢狀訊息編譯與還原。
- Linux／macOS 當輪未驗證；相依深度疑慮當時未修正，現已於下方 2026-10-05 重審工作處理。

<a id="重審修正2026-10-05"></a>

## Review fixes (2026-10-05) / 重審修正（2026-10-05）

Seven reproduced issues were fixed:

七項已重現問題已修正：

**English**

1. Floating`010`/`08` emit decimal 10/8, parsed by declared type with round-trip normalization, range/subnormal/negative-zero tests.
2. Strings preserve embedded NUL and following digits; input escape parsing is separate from C++ escaping/length rules.
3. Case-normalized output names reserve all_messages, rejecting case variants that previously overwrote headers on Windows.
4. Reject collisions with shared vinc symbols such as Result/Error. Reserved ribosome_Base avoids Base constants; Result/message field types are fully qualified. Actual headers test Result/b/access fields and Point Point.
5. Cache longest dependency/initialization depth rather than current DFS stack. Both traversal directions reject 70-node cases, allow 65 empty records/reject 66; scalar leaves allow 64/reject 65 records to match Storage initialization.
6. Parse only the original template; literal VALUE/DO_MESSAGE_CLASS/DO_INCLUDE_DEPENDENT_MESSAGES substitutions in constants remain text.
7. Windows wmain/u8 defaults, native suffixes, and UTF-8 diagnostic capture avoid ANSI path conversion.

**繁體中文**

1. **浮點值：** `010`／`08` 分別生成十進位浮點值 10／8，消除原 C++ 八進位解讀；
   直接依宣告型別解析、正規化輸出，測試精度、最大值、次正規最小值、負零及範圍拒絕。
2. **字串長度：** `"a\0b"` 保留三個 bytes，`"\0127"` 保留零 byte 與三個數字；
   escape 解析與 C++ 輸出分開，避免標準庫的 C 字串長度及 C++ escape 規則改變內容。
3. **輸出名稱：** 在大小寫正規化的輸出名稱集合中預留 `all_messages`，拒絕
   `ALL_MESSAGES.msg`／`All_Messages.msg`，避免 Windows 覆蓋 class 標頭後仍回報成功。
4. **C++ 符號：** 訊息名稱另檢查其共用的 vinc 命名空間；拒絕 `Result`、`Error` 等
   既有型別／符號。內部基底別名改用已保留前綴 `ribosome_Base`，`Base` 常數仍可使用；
   Result 回傳型別與自訂訊息欄位型別使用完整限定名稱。`Result`、`b`、`access` 欄位及
   `Point Point` 均由實際生成標頭編譯／執行驗證。
5. **深度：** 保存最長相依鏈與初始化深度，不再僅依 DFS 當下堆疊判斷。
   兩種檔名／遍歷方向皆測試 70 節點拒絕、65 個空訊息節點接受、66 個拒絕；
   有純量葉欄位時 64 個訊息節點接受、65 個拒絕，對齊 Storage 的初始配置計數。
6. **模板：** 僅驗證原模板，生成內容不當成待解析標籤；常數內的 `${VALUE}`、
   `${DO_MESSAGE_CLASS}` 與 `${DO_INCLUDE_DEPENDENT_MESSAGES}` 保留原文字。
7. **Unicode 路徑：** Windows 改用 wmain，CMake 預設值改用 u8 字面值；staging 名稱
   直接在 native path 上附加後綴，診斷不經 `.string()` 的 ANSI 轉換。
   CMake 測試擷取 generator 診斷亦明確指定 UTF-8。

<a id="相容性"></a>

### Compatibility / 相容性

Approved normalization can change hash input text and affected parent hashes; regenerate/rebuild all connected consumers, rejecting old hashes without compatibility mode. Images remain v2, with no manual version field/runtime error catalog. Six built-in message hashes happened to remain unchanged, not a promise for user schemas.

已獲使用者同意：常數正規化會影響參與 hash 的文字，含相關常數的訊息及父訊息
可能改變 schema hash。所有相連程式須重新生成並建置；舊 hash 依既有契約拒絕，
不提供相容模式。訊息映像仍為 v2；沒有新增手動版本欄位或 runtime error catalog。
此次比對專案六個正式 `.msg` 的生成 hash 均未變；不代表所有使用者 schema 都不變。

<a id="驗證"></a>

### Recorded validation / 驗證

Windows x64/MSVC 19.51.36257/SDK 10.0.26100/CMake 4.3.2/Ninja 1.13.2: full Debug/Release builds/SDK headers/Vinc/examples and **14/14** related suites passed (three Ribosome, four Storage, six Bus, SDK). Existing Debug allocation-injection skips remain in Storage.

Windows x64／MSVC 19.51.36257、SDK 10.0.26100、CMake 4.3.2、Ninja 1.13.2：
Debug／Release 完整建置成功，包含 SDK 標頭獨立編譯與 Vinc／範例。
三個 `ribosome.*`、四個 `message.*`、六個 `message_bus.*` 及 `sdk.consumer`
相關 CTest 各 **14/14** 通過。`message.access` 的既有 Debug 配置注入限制維持原狀，
詳見 Message Storage README。

Real generator tests check cleanup/recovery, parent hashes after normalization, depth edges, Unicode input/output/template/error paths. Real generated headers compile/run. A standalone Ribosome-only Release build under Chinese/emoji source/build paths ran default Unicode paths with no CLI overrides or runtime-library dependency.

`ribosome.schema` 使用真實 generator 檢查失敗清理／復原、常數正規化的父 hash、
深度邊界及 Unicode 的輸入／輸出／模板路徑與錯誤檔名；`ribosome.generated`
編譯及執行真正的生成 class。另於獨立的中文＋emoji 來源／建置路徑，建置僅含
Ribosome 的 Release target，使用含 Unicode 的 CMake 預設輸入／輸出路徑，
不帶 CLI 參數執行成功。此獨立驗證未引入 runtime library 相依。

No full-project rerun or isolated-script rerun in that round; Linux/macOS/MinGW unverified. Added cases are in production component tests.

未重跑全專案所有 CTest 或 `tests/ribosome_generation.cmake` 的完整來源副本流程；
後續平台證據見[平台驗證報告](../../../README.md#validation-and-limits)；MinGW 仍無本次原生驗證紀錄。新增案例已納入元件正式測試。

<a id="編譯期訊息清單2026-10-12"></a>

## Compile-time message list (2026-10-12) / 編譯期訊息清單（2026-10-12）

`message_types.hpp` provides `visit_types(visitor)` for typed consumers such as
Python bindings. Recorder instead includes `message_names.hpp`: a generated
standard-library-only `std::array` of hash/name entries, with `name_for_hash()` and
`hash_for_name()` lookup (linear scan; unknown returns empty/zero). It includes no
message class, schema factory or runtime registry. All three catalog filenames
(`all_messages`, `message_types`, `message_names`) are reserved, case-insensitively.
This changes neither schema hashes nor image layouts.

Recorder 改用輕量 `message_names.hpp`，只含 hash／名稱及查詢，不再展開 typed visitor。
未知 hash 回空名稱，未知名稱回零；線性查詢用於探索／資訊，不在逐筆正文處理路徑。
三個 catalog 檔名均為保留名稱，大小寫碰撞也拒絕。原本 typed visitor 保留給其他用途。

Python also uses this list plus generated ribosome_visit_fields/constants for compile-time field/index and constant metadata. These integration APIs introduce no Python runtime dependency/hash/layout changes. Language/conversion/loan limits are in [Python](../module_system/python/README.md).

Python 綁定亦使用此清單；生成 class 提供 `ribosome_visit_fields(visitor)` 與
`ribosome_visit_constants(visitor)`，分別交付編譯期欄位型別／索引和常數名稱／值。
這些是生成器的接線介面，不加入 Python runtime 相依，也不改變 hash 或映像布局。
Python 的界線、轉型及借用生命週期見 [Python Module](../module_system/python/README.md)。

<a id="多目錄生成2026-10-12"></a>

## Multiple input directories (2026-10-12) / 多目錄生成（2026-10-12）

Repeat --input: first replaces the default, later inputs append, canonical duplicates merge. Direct .msg children resolve together across directories, rejecting name/case collisions/cycles. Check output against every input/template to avoid cleanup deleting definitions. One generation emits complete umbrellas/type lists without hash changes. cmake/VincMessages.cmake owns the registration helper; see [SDK](../sdk/README.md).

CLI 可重複 `--input`，第一個取代預設目錄、後續追加；同一 canonical 目錄去重。
將所有目錄的直接 `.msg` 合併後統一解析，相依可跨目錄；名稱／大小寫碰撞與循環仍拒絕。
輸出與所有輸入目錄、模板都檢查重疊，避免清理生成檔時移除使用者定義。
一次生成完整 all_messages.hpp／message_types.hpp／message_names.hpp；schema 格式與 hash 計算未改。
CMake 登記入口由本元件的 cmake/VincMessages.cmake 提供，見 [SDK](../sdk/README.md)。

<a id="待處理事項"></a>

## Outstanding issues / 待處理事項

Source review 2026-10-12 found the old isolated script still assumes message-count+1 headers, omitting message_types.hpp; it copies header_smoke but lacks newer tests/support. Its missing_input expects generation-time cleanup although the new CMake API rejects missing directories during configure. Update these assumptions before running again. That round used schema/external-consumer tests for multidirectory compilation, failure/recovery, and add/delete dependencies, not this script.

- 2026-10-12 檢查發現舊獨立腳本 `tests/ribosome_generation.cmake` 的標頭數量仍是
  訊息數 + 1，未納入既有 message_types.hpp，且只複製 tests/header_smoke，沒有完整
  複製目前正式測試引用的 tests/support 等內容。新 CMake 入口在配置時拒絕不存在目錄，
  該腳本的 missing_input 仍預期生成階段的錯誤及輸出清理；須同步更新這些測試假設。
  此腳本未納入本輪執行；本輪使用 ribosome.schema 與 sdk.external_consumer 驗證多目錄、
  真正的使用端編譯、生成失敗／復原及新增／刪除相依。後續修正獨立來源副本測試再執行。

<a id="雙時間-api-名稱2026-10-13"></a>

## Dual-time reserved names (2026-10-13) / 雙時間 API 名稱（2026-10-13）

Reserve get_message_monotonic_timestamp and shared vinc format_utc/unix_nanoseconds against generated shadowing. BaseMessage/Bus own times; payload layout/hash are unchanged.

新增保留成員名 `get_message_monotonic_timestamp`，以及 vinc 命名空間的
`format_utc`／`unix_nanoseconds`，避免生成名稱遮蔽正式 API。
時間由 BaseMessage／Bus 維護，生成 payload 布局與 schema hash 不變。

## Installed generator / 安裝版產生器

With `VINC_INSTALL_SDK=ON`, a separate tool built from the same source is installed as
`vinc::ribosome`. Supply `--input`, `--output` and one of `--template` (desktop
messages) or `--link-codec` (Link capacity profile) explicitly. It has no producer
machine defaults. Source-build desktop generation retains
its existing defaults and tests. See [installed SDK](../sdk/INSTALL.md).

`VINC_INSTALL_SDK=ON` 時，由同份來源建立獨立安裝工具 `vinc::ribosome`；
生成前必須明確指定 `--input`、`--output`，並選擇桌機的 `--template` 或線路的
`--link-codec`，不帶 SDK 製作者的預設路徑。原始碼建置的桌機生成預設行為與測試保持不變，
詳見 [安裝式 SDK](../sdk/INSTALL.md)。

<a id="link-codec"></a>

## VINC Link 02, Codec 1 / 線路編解碼

Both generators accept an explicit Link profile. The normal parser and resolver
produce the same schema hashes as the desktop classes. Only the roots listed
in the profile are emitted. The Link headers use C++17 without the desktop SDK,
dynamic allocation, exceptions, RTTI or a runtime registry. Copy the complete
generated directory, including `codec-1.hpp`, to a consumer. Keep the desktop
and Link output directories separate because each generation replaces its directory.

兩種建置都可用同一個指令。使用主機的 Ribosome 編譯 `.msg`。只為清單列出的根訊息
生成標頭。每份標頭沿用桌機解析及識別，獨立使用 C++17，無須在裝置上安裝 SDK 或執行
生成器。將整個輸出資料夾連同 `codec-1.hpp` 交給使用端。桌機與線路須用不同的專用輸出
資料夾，每次生成會取代整個資料夾。

```text
ribosome --input vinc_messages/messages --output build/vinc_link_wire --link-codec frame.limits
```

```ini
[UserExampleFrame]
note=64
samples=128
flags=32
items=2
items[].label=16
groups=2
groups[]=2
groups[][].label=16
```

Use one `[Message]` per root, including fixed-size messages. Follow with
`path=unsigned_decimal`, without spaces around `=`. Each `[]` descends one
array dimension. Limits count elements for arrays and raw bytes for strings.
Zero permits only empty values. Missing, duplicate, unknown or out-of-range
limits fail generation. A child can have different limits at different paths.
Constants remain part of the identity and consume no body bytes. Neither
deployment timings nor capacities are schema tokens.

每個根型別有自己的區段，固定長度也要列名。每個陣列維度和每個字串都要填上限，
分別以元素數及原始 byte 數計算。`[]` 表示往下一層，`=` 兩側不加空白。零只允許空值。
缺值、重複、未知路徑與超限都會拒絕生成。同一個子型別可在不同路徑使用不同上限。
常數參與識別、不占正文。容量與路由期限都不參與識別。

For `using Frame = vinc_link::wire::UserExampleFrame`, `Frame::Value` exposes
the declared fields. Variable fields have `.size`, `.values` and unchecked
`[i]` access. Set the logical size before encoding. The caller keeps the value
and buffers disjoint and stable during the call. `Frame::encode(value, out,
capacity, written)` preflights all lengths and preserves output and `written`
on failure. `Frame::decode(in, length, value)` uses one temporary `Value` on
the stack and commits only after consuming the whole body. Both return
`Frame::Status` with contextual bool conversion. Inspect `error`, schema
`path`, byte `offset` and `observed` (rejected count or bool byte).
`Frame::validate(in, length)` checks structure only. The application owns
domain constraints and the Link endpoint owns routing and freshness.

部署時先核對 `Frame::schema`、`Frame::max_body` 與 `Frame::limits`。
`receiver.accepts(sender)` 對兩份 `Frame::manifest` 逐欄比對路徑和上限，
另核對 hash 及整筆上限。未取得對端的實際清單就不能藉由 OPEN 的整筆上限
推定可變欄位相容。每個可變欄位的 `.size` 是實際長度，`.values` 是固定儲存。
呼叫端須確保索引有效、物件與緩衝不重疊，且執行中不被修改。編碼先檢查再寫入，
解碼在堆疊使用一份暫存值，完整驗證後才更新目標。結構錯誤可查 `error`、
`path`、`offset`、`observed`。應用另驗欄位語意。

The wire limit is 980 bytes. To bound zero-width records, this generator also
limits each root to 4,096 expanded declarations and 4,096 value nodes including
root, containers and their maximum element counts. The generated codec assumes
IEEE 754 binary32/binary64 with the native integer byte order for the floating
types used. The target must budget actual object size, stack depth and alignment.

正文最多 980 bytes。為限制空 record 的展開與走訪成本，生成器另限制每個根型別展開後
最多 4,096 個宣告及 4,096 個值節點，節點含根、容器及其最大元素數。使用的浮點型別須為
IEEE 754 binary32／binary64，位元組序與相同寬度的整數一致。請依平台實測物件大小與堆疊。
測試 `ribosome.link_codec` 使用合成巢狀定義驗證容量、上限、失敗清理、路徑保護及子型別變更。
See [host validation / 主機驗證紀錄](LINK_VALIDATION.md) for reproduction and platform coverage.
