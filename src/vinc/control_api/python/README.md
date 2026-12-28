# vinc-control

A local Python 3.11+ client and CLI for the Open-VINC Control API 1.x.
管理已啟動的 App，不需要安裝 Module SDK、`vinc._native` 或開啟 Python Module。
只在信任本機使用者與程式的環境啟用。能連入的程序也能修改參數、發送命令及要求 App 關機。

## Install / 安裝

Start in this directory. Install the wheel on the management machine.
An SDK copy already includes the Windows transport. When building a Windows
wheel from a source checkout, first build the `vinc_control_socket` CMake
target and set `VINC_CONTROL_TRANSPORT` to the absolute path of its DLL.
The DLL architecture must match the controller's Python. Linux and macOS
use Python's `socket.AF_UNIX`. There is no TCP fallback.

```sh
python -m pip install .
vinc-control --help
```

The build uses setuptools 70.1 or newer. With the build tools already installed,
`python -m pip wheel --no-build-isolation --no-deps .` creates a distributable
wheel offline. Install that wheel with `python -m pip install path/to/package.whl`.
From source, `python -m vinc_control` runs the same CLI. The App and controller
must use the same OS and state directory. A Windows controller cannot attach
to a WSL App through the local socket.

## Try the example / 使用範例

Launch the standard example App once with `Vinc --control`. In another terminal:

```sh
vinc-control list
vinc-control open-vinc discover
vinc-control open-vinc types
vinc-control open-vinc start userExampleModule --name camera --topic demo/frames
vinc-control open-vinc modules
vinc-control open-vinc health camera
vinc-control open-vinc describe camera
vinc-control open-vinc command camera status
vinc-control open-vinc param get camera.gain
vinc-control open-vinc param set camera.gain double 1.5
vinc-control open-vinc command camera push 42
vinc-control open-vinc topic demo/frames
vinc-control open-vinc stats demo/frames
vinc-control open-vinc stop camera
```

`command` forwards each remaining argument separately. For example,
`vinc-control mmdd command camera sensor calibration status` forwards three tokens.
Use `modules --system` to inspect system services. Use `topics --search frames`
to list matching Topics. `param save` persists all committed settings.
`shutdown` requests normal shutdown. The launcher must verify process exit.

With the example stopped, the same flow is available from Python:

```python
from vinc_control import connect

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
`unknown`，可用 `changedAgoMs` 區分。詳見[查詢契約](../README.md#health)。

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
| `topic.list` | `app.topics(search=..., schema=...)` | `topics [--search TEXT] [--schema HASH]` |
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
vinc-control --app-instance-id a7c5ef12 open-vinc operation op-001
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
