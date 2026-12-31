# vinc-pytools

Python 3.11+ client and CLI for the local Open-VINC Control API.
The package version follows Open-VINC. Discover the protocol version and available
methods on each connection. The current protocol is 1.1.

管理已啟動的 App，不需要安裝 Module SDK、`vinc._native` 或開啟 Python Module。
工具與框架共用版號。連線時依 App 公告的方法判斷能力，Control API 另有自己的協定版本。
只在信任本機使用者與程式的環境啟用。能連入的程序也能修改參數、發送命令及要求 App 關機。

## Install / 安裝

Copy the entire `<SDK>/share/vinc/tools/vinc-pytools/` directory to a writable
location, enter the copy, and run the following in your chosen environment.
The SDK includes the Windows transport. Its architecture must match the Python
running these tools. Linux and macOS use Python's `socket.AF_UNIX`.

將 SDK 的 `share/vinc/tools/vinc-pytools/` **整個目錄**複製到可寫位置，在副本內安裝。
安裝 SDK 不會代替你安裝 Python 套件。建議使用獨立虛擬環境。

```sh
python -m pip install .
vinc-pytools --help
```

For offline installation with setuptools 70.1+ and the build backend's prerequisites
already available, use `python -m pip install --no-index --no-build-isolation --no-deps .`.
Run `python -m vinc_pytools` for the same CLI. When working from the Open-VINC
checkout instead, use `tools/vinc-pytools/`. On Windows first build the
`vinc_control_socket` CMake target and set `VINC_CONTROL_TRANSPORT` to its absolute
DLL path. Leave that override unset when using the SDK copy.

管理端和 App 必須使用相同 OS 與狀態目錄。Windows 無法直接透過此本機通道管理
WSL 內的 App。沒有 TCP 後備連線。若從原始碼安裝，請在完整儲存庫的
`tools/vinc-pytools/` 執行。Windows 需先建置上述 DLL 並指定絕對路徑。

## Try the example / 使用範例

Launch the standard example App once with `Vinc --control`. In another terminal:

```sh
vinc-pytools list
vinc-pytools open-vinc discover
vinc-pytools open-vinc types
vinc-pytools open-vinc start userExampleModule --name camera --topic demo/frames
vinc-pytools open-vinc modules
vinc-pytools open-vinc health camera
vinc-pytools open-vinc describe camera
vinc-pytools open-vinc command camera status
vinc-pytools open-vinc param get camera.gain
vinc-pytools open-vinc param set camera.gain double 1.5
vinc-pytools open-vinc command camera push 42
vinc-pytools open-vinc topic demo/frames
vinc-pytools open-vinc stats demo/frames
vinc-pytools open-vinc stop camera
```

`command` forwards each remaining argument separately. For example,
`vinc-pytools mmdd command camera sensor calibration status` forwards three tokens.
Use `modules --system` to inspect system services. Use `topics --prefix demo/`
to list names starting with `demo/`. `param save` persists all committed settings.
`shutdown` requests normal shutdown. The launcher must verify process exit.

With the example stopped, the same flow is available from Python:

```python
from vinc_pytools import connect

with connect("open-vinc") as app:
    print(app.info()["startupScript"])
    start = app.start("userExampleModule", ["--name", "camera", "--topic", "demo/frames"]).wait()
    if start.state != "succeeded":
        raise RuntimeError(start.result)
    camera = next(app.modules(mid=start.mid))
    print(camera.mid, camera.state, camera.ready)
    if "module.health" in app.methods:
        print(camera.health())
    print(camera.describe()["commands"])
    reply = camera.command("status").wait()
    if reply.state == "succeeded":
        print(reply.data)
    print(app.param.get("camera.gain"))
    print(app.topic("demo/frames").stats())
    print(camera.stop().wait().result)
```

`app.module("camera")` resolves a running Module once. Hold the returned
object to keep targeting that MID after a name is reused. Its attributes
are a snapshot. Refresh through `app.modules(mid=...)`. Descriptions may
be partial. Ready only confirms framework readiness. Zero traffic alone
does not identify a business failure.

### Module health / 業務健康

Control API 1.1 adds `module.info["health"]` to the list snapshot.
Use `module.health()` for a fresh query on that exact MID. The CLI's
`health NAME` selects a running user or System Module. In Python, use
`app.module(name, include_system=True)` to include system services.
For retained history, use `next(app.modules(mid="7", include_system=True))`.
The App must still have that record. Reconnect with the original App ID
before looking up a saved MID.

The C++ example reports `healthy` with reason `waiting_for_source` before
its first frame, then `source_received` after the first callback.
`current` means a running Module has reported. `changedAgoMs` measures
time since the report changed, with no expiry. A successful query exits
with status 0 even if the Module reports `unhealthy`.

1.0 App 沒有健康欄位，可先檢查 `"module.health" in app.methods`。
不支援時呼叫會在本機引發 `ProtocolError`，不會改送命令。無可用回報與主動撤回都可能是
`unknown`，可用 `changedAgoMs` 區分。知道 MID 時用 `app.module_health("7")`
或 `app.module_describe_page("7")` 直接查詢，無須再列舉 Module。

## Finding Topics / 查找 Topic

| What you know | Python | CLI after the App name |
| --- | --- | --- |
| Full name | `app.topic("demo/frames").describe()` | `topic demo/frames` |
| Start of the name | `app.topics(prefix="demo/")` | `topics --prefix demo/` |
| Text anywhere in the name | `app.topics(search="frames")` | `topics --search frames` |

The list filters are case-sensitive. Choose either `prefix` or `search`. Both accept an
optional `schema` filter. A non-empty prefix lets the App seek directly into the ordered
directory. Include the slash to match `demo/frames` while excluding `demo2/frames`.
Substring search may scan the full directory even for one match.

已知完整名稱時可直接查端點。清單可用非空的 `prefix` 比對完整名稱開頭，也可用 `search`
查任意位置，兩者互斥，皆區分大小寫。可先檢查 `app.supports_topic_prefix`。
若 App 未在探索時宣告 `features.topicPrefix = true`，指定前綴會在本機回報
`unsupported_feature`，不會改送子字串查詢。

## Page by page / 按需分頁

Use the automatic readers for a full scan. To keep one tool call to one request,
use a page reader. The returned dictionary preserves the protocol fields.

| Automatic | One page | Rows |
| --- | --- | --- |
| `app.types()` | `app.types_page()` | `types` |
| `app.modules()` | `app.modules_page()` | `modules` |
| `module.describe()` | `module.describe_page()` | `commands` |
| `app.topics()` | `app.topics_page()` | `topics` |
| `topic.describe()` | `topic.describe_page()` | `publishers`, `subscribers` |
| `app.param.list()` | `app.param.list_page()` | `params` |

```python
from vinc_pytools import connect

with connect("mmdd") as app:
    generation = app.app_instance_id
    page = app.topics_page(prefix="camera/")
    print(page["topics"])

if page["next"] is not None:
    with connect("mmdd", app_instance_id=generation) as app:
        following = app.topics_page(prefix="camera/", cursor=page["next"])
        print(following["topics"])
```

Use the same App generation, method, filters and MID to resume. Only `next=None`
means the end. An empty page can have a continuation. Expired or evicted cursors
fail with `invalid_cursor`. Pages are live reads, not a frozen snapshot. For a
Module, `commandDescriptionsComplete` describes the author's catalog coverage,
independent of whether more pages remain.

自動列舉仍然可用。單頁只送一次查詢，原樣保留 `next` 與資料欄位。續查時帶回相同的
App 世代、條件、方法及適用的 MID，不自行拆解游標。遇到過期游標不會自動從頭重查。
查閱 Topic 不建立訂閱、不讀取正文，也不啟動閒置 Lazy Publisher。

### Deadlines and errors / 期限與診斷

`discover(timeout=1, total_timeout=5)` limits each connection to one second and the
scan to five seconds. Automatic readers also accept `total_timeout`. The monotonic
budget starts at first iteration, including pauses before requesting another page.
Already delivered rows remain valid. The limit cannot interrupt a blocking OS file
operation or cancel work already accepted by the App.

CLI 的 `--total-timeout` 放在 App 名稱之前，適用於 `list`、`types`、`modules`、
`topics`、`topic` 和 `param list`。指定 App 時只計入該次列舉，連線另受
`--timeout` 限制。省略總期限時，每筆仍有單獨期限。

Catch `ControlError` and read `reason` instead of parsing messages. Invalid Python
arguments may raise `ValueError` or `TypeError`. A failed name lookup raises
`LookupError`. The CLI reports malformed arguments as `invalid_params`.

| Local reason | Meaning / 意義 |
| --- | --- |
| `app_unavailable` | No announcement or unreachable endpoint / 找不到目標公告或端點 |
| `app_instance_changed` | Different central generation / 中央已換代，停止使用舊 MID |
| `discovery_failed` | Cannot read local state / 狀態目錄或公告無法讀取 |
| `transport_unavailable` | Missing or unusable local transport / 本機傳輸不可用，檢查 DLL 與架構 |
| `timeout`, `connection_lost` | Deadline reached or stream closed / 等待逾時或連線中斷 |
| `protocol_mismatch`, `unsupported_method` | Check protocol or advertised methods / 核對版本及能力 |
| `unsupported_feature` | The App did not advertise the requested feature / App 未宣告該功能 |
| `invalid_response` | Malformed or inconsistent reply / 格式或識別不符 |
| `unconfirmed` | Write outcome unknown / 依原始識別碼查詢，勿重送 |

探索只列出握手成功的 App。損壞的殘留公告及已消失的端點會略過，無法讀取目錄、
傳輸失敗或逾時則明確回報。探索過程中的錯誤可能發生在已取得部分結果之後。

## Requests and recovery / 操作與復原

| API | Python | CLI after the App name |
| --- | --- | --- |
| `control.discover` | `connect(name)` then `app.discovery` | `discover` |
| `app.info` / `app.shutdown` | `app.info()` / `app.shutdown()` | `info` / `shutdown` |
| `module.types` / `module.list` | `app.types()` / `app.modules()` | `types` / `modules` |
| `module.health` (1.1) | `module.health()` | `health NAME` |
| `module.describe` | `module.describe()` | `describe NAME` |
| `module.start` | `app.start(type, args)` | `start TYPE [ARGS...]` |
| `module.command` / `module.stop` | `module.command(*args)` / `module.stop()` | `command NAME [ARGS...]` / `stop NAME` |
| `topic.list` | `app.topics(prefix=..., schema=...)` or `app.topics(search=...)` | `topics [--prefix TEXT \| --search TEXT] [--schema HASH]` |
| `topic.describe` / `topic.stats` | `app.topic(name).describe()` / `.stats()` | `topic NAME` / `stats NAME` |
| `param.list` / `param.get` | `app.param.list()` / `app.param.get(name)` | `param list` / `param get NAME` |
| `param.set` | `app.param.set(name, type, value)` | `param set NAME TYPE VALUE` |
| `param.save` / `param.status` | `app.param.save()` / `app.param.status()` | `param save` / `param status` |
| `operation.get` | `app.operation(id)` | `operation ID` with pinned App |

Each connection serializes requests. Use separate connections for concurrent work.
Queries return dictionaries or iterate over pages. The CLI collects the rows.
Integer fields with 64-bit wire types use decimal strings. `param.set` also
accepts Python integers for `int64` and `uint64`. For a nonfinite float use a
string (`"nan"`, `"inf"`, `"-inf"`). A committed value may still be corrected by
its owner or require a restart.

Each write returns an `Operation`. `.wait(timeout=30)` only polls, without
repeating the write. The returned snapshot retains `state`, `return_code`,
`data`, `error` and the full `result`. The CLI waits unless given `--wait 0`
or `shutdown`. `--timeout` (5 seconds by default) bounds each exchange.
Place these flags before the App name. Do not interpret an accepted
operation as completed.

- Exit 0 gives a query result, a successful operation or its current progress on stdout.
- Exit 1 gives a known failed operation on stdout. A nonzero Module return code is retained.
- Exit 2 indicates input, protocol, connection or request failure. `RequestError` exposes
  the server's `code`, `reason`, `retryable` and full `error`.
- Exit 3 indicates a terminal `outcome_unknown` on stdout, or an unconfirmed
  operation on stderr. `Unconfirmed` carries `app_instance_id` and `operation_id`.
  If a poll fails after acceptance, `.wait()` chains the original
  `RequestError` as `__cause__`. The CLI preserves it in `error.requestError`.
  Its `retryable` flag applies only to the status query. Never replay the
  write on that basis. A rejection of an explicit `app.operation(id)` query
  still raises `RequestError` directly.

For recovery use the recorded IDs, for example:

```sh
vinc-pytools --app-instance-id a7c5ef12 open-vinc operation op-001
```

```python
with connect("open-vinc", app_instance_id="a7c5ef12") as app:
    print(app.operation("op-001").wait().result)
```

If the original process might disappear, record both IDs before writing.
Python accepts `operation_id=` on each write. The CLI accepts `--operation-id`
together with `--app-instance-id`. A changed App generation rejects the connection.
An expired record (e.g. `{"code":-32007,"data":{"reason":"operation_unknown","retryable":false}}`)
does not establish whether the write ran. Check current state before deciding on a new operation.

工具不會因逾時、斷線或遺失紀錄重送寫入。重連請使用原 App 和操作 ID。
查詢不建立訂閱、不讀取正文，閒置的 Lazy Publisher 不會因管理查詢而配置 Ring。
