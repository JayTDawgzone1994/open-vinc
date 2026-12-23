# Python peers / 雙向跨 App 驗收

使用 [installed SDK](../../../sdk/README.md) 在兩端各自建置、安裝並搬移
App。兩端使用相同的 `.msg`，各自載入與當地 CPython 相符的 binding。
下表為改用 OSAL 群播端點前的紀錄。Windows／WSL 為 2026-12-17 的 Release，macOS 為 2026-12-21 分開群播收發後的
Debug／Release。各輪版本及完成筆數見[網路驗收](../../VALIDATION.md#macos-discovery)。

| 實測組合 | 僅 UDP 探索 | 加上 `network connect` |
| --- | --- | --- |
| Windows，MSVC 19.51，CPython 3.13.12，loopback | 通過 | 通過 |
| WSL Ubuntu 24.04，GCC 13.3，CPython 3.12.3，loopback | 通過 | 通過 |
| Windows ↔ WSL，兩端各自的 NAT 虛擬介面 | 通過 | 通過 |
| macOS arm64，Apple Clang 21、CPython 3.12.16，loopback | 兩組通過 | 兩組通過 |

兩端都收到 9 bytes UTF-8 與 77,058 bytes 二進位正文，callback 序號遞增，
`get_last()` 不落後。未要求零遺失。兩端也拒絕訂閱自己與巢狀 `@` 位址，
結束時均確認所有 Module 程序退出。跨介面測試曾發現 Winsock 在連線未完成時
設定 `TCP_NODELAY` 會回 10022，延至連線建立後設定，重新安裝 SDK 後通過。
未測實體 LAN 或跨子網，未變更防火牆。表內 Windows／WSL 結果僅適用於 12 月 17 日的版本。
收發分離版本在 NAT 介面出現探索與 TCP 單向連入問題，見 [12 月 22 日對照](../../VALIDATION.md#windows-wsl-discovery)。
改用 OSAL 端點後的結果分見 [Windows／WSL 驗收](../../VALIDATION.md#multicast-endpoint)
與 [macOS Debug／Release 雙向完成筆數](../../VALIDATION.md#macos-multicast-endpoint)。
WSL 主動連入 Windows 的原埠複測與雙 App 重跑見 [12 月 23 日入站對照](../../VALIDATION.md#tcp-inbound)。

## 最小重跑方式

在獨立目錄建立以下 `CMakeLists.txt`。`messages/PeerReading.msg` 依序放
`uint32_t serial;`、`string origin;`、`string body;`，各一行。`python.conf`
將 `CONFIG_VINC_APP_PYTHON`、`CONFIG_VINC_PYTHON_SYSTEM`、`CONFIG_VINC_MODULE_PyLink`
逐行設為 `y`。確保 [Python](../../../module_system/python/README.md) 與開發檔就緒。

```cmake
cmake_minimum_required(VERSION 3.20)
project(peer_python LANGUAGES CXX)
find_package(vinc CONFIG REQUIRED)
add_message_dir(messages)
add_python_module(python_link MODULE_TYPE_NAME PyLink SOURCES PyLink.py)
vinc_add_app(PyEast INSTANCE_NAME py-v2v-east VINC_BUILD_CONFIG python.conf)
vinc_add_app(PyWest INSTANCE_NAME py-v2v-west VINC_BUILD_CONFIG python.conf)
```

`PyLink.py` 的最小收發檢查如下。保留 Python 斷言，讓兩端持續送到都驗證完成。

```python
import vinc

Schema = vinc.messages.PeerReading
body = ["小訊息".encode(), bytes(range(256)) * 301 + b"\x00\xff"]

class Module(vinc.BaseModule, mode=vinc.RunMode.FrameworkLoop):
    def on_start(self, args):
        self.local, self.peer, self.publisher = args
        self.remote = f"@{self.peer}/bridge/python"
        self.sent = 0
        self.seen = []
        self.reported = False
        options = vinc.message_bus.PublisherOptions()
        options.allocation = vinc.message_bus.Allocation.Lazy
        options.max_message_bytes = 256 * 1024
        options.slots = 4
        self.pub = self.context.advertise(Schema, "bridge/python", options)
        self.sub = self.context.subscribe(Schema, self.remote, self.receive)

    def validate(self, message):
        assert message.topic_name() == self.remote
        assert message.publisher_name() == self.publisher
        assert message.publisher_instance() > 0
        assert message.get_message_timestamp() > 0
        assert message.get_message_monotonic_timestamp() > 0
        data = message.data()
        assert data.origin.decode() == self.peer
        assert data.body.to_bytes() == body[data.serial % 2]
        return data.serial

    def receive(self, message):
        serial = self.validate(message)
        assert not self.seen or serial > self.seen[-1]
        self.seen.append(serial)

    def module_interface(self, args):
        self.sent += 1
        sample = vinc.make_message(Schema)
        sample.data().serial = self.sent
        sample.data().origin.assign(self.local)
        sample.data().body.assign(body[self.sent % 2])
        self.pub.push(sample)
        if not self.reported and len(self.seen) >= 4 and len({s % 2 for s in self.seen}) == 2:
            assert self.validate(self.sub.get_last()) >= self.seen[-1]
            print("PY_LINK_VERIFIED", self.local, self.seen[-4:], flush=True)
            self.reported = True
        return 0
```

1. 以 `cmake -S . -B out -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<SDK>`、
   `cmake --build out`、`cmake --install out --prefix stage` 建置，將 `stage` 搬至新位置。
2. 執行 `PyEast/PyEast` 和 `PyWest/PyWest`（Windows 加 `.exe`），皆加 `--shell-port 0`。
   在各自 Shell 用 `param set` 設定 `ui.port 0`、`vinc.network_enabled true`、
   `vinc.network_name east` 或 `west`、`vinc.network_port` 為各自可用的不同 TCP 埠、
   `vinc.network_interface` 為 `127.0.0.1`。跨系統改用 Windows 的 WSL 介面和
   WSL `eth0` 的實際 IPv4。只在受信任隔離網路操作。各執行 `param save`、`exit`。
3. 各自用 `--shell-port 0 -S flow.tcl` 重啟。以下是 East 腳本，West 對調 `east` 和
   `west`（含 Node 名稱）。兩端在一秒內先後啟動。第二輪在腳本開頭各加
   `network connect <對端名稱> <對端IPv4> <對端埠>`，仍保留探索。

```tcl
PyLink --name eastNode east west westNode
for {set i 0} {$i < 360} {incr i} {
    eastNode publish
    after 50
}
network peers
exit
```

每輪限 50 秒。兩端各需看到 `PY_LINK_VERIFIED`、正常退出及 `All module processes exited`。
另驗非法位址可於 `on_start` 嘗試 `@east/bridge/python`（East 自己）與
`@west/@other/bridge/python`，兩次 `context.subscribe` 均應拋出 `vinc.VincError`。
