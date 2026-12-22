# VINC to VINC / 網路服務

[使用方式與交付契約](../VINC_TO_VINC.md) · [啟動參數](../shell/NETWORK_PARAMS.md) · [驗收紀錄](VALIDATION.md)

The official `vincNetwork` System Module runs as `network`. Its supervised Host
owns the sockets, peer sessions and local Bus endpoints. The App ships the
Module even when disabled. Ordinary Modules use Context and never open a
network session to subscribe. Enable only on trusted IPv4 networks.

## 責任與資料路徑

- [App 入口](../../../apps/vinc/src/main.cpp) 讀取本次啟動設定。中央保管 VID、監督服務並核准當前服務的 Bus 權限。
- [Module](module/network_module.cpp) 在自己的 Manual 迴圈交替處理本機 pump 與網路工作。中央、一般 Module 及使用者的 callback 不負責等待 Socket。
- [Service](service.cpp) 處理名稱、探索、握手及 Shell 指令。[Transport](transport.cpp) 使用 [OSAL](../osal/SOCKET.md) 的非阻塞 Socket、群播及 SocketPoller。網路政策留在本元件。
- [Exchange](exchange.cpp) 依本機仍有效的需求對帳。[匯出](export.cpp) 完成讀者保護下的複製後，讓多個對端共用同一份自有映像。[匯入](import.cpp) 驗證分段及來源，使用 Bus 提供的受限寫入介面。服務不直接操作 RingBuffer。
- [報表](reports.cpp) 在本機合併統計快照。[丟棄率](../VINC_TO_VINC.md#statistics) 不替代 Subscriber 自己的覆蓋計數。

## Protocol v1 / 協定邊界

TCP starts each frame with a big-endian `u32` byte count excluding the prefix.
UDP announcements carry a single unprefixed beacon. Both start with `VINC`,
`u16` version and `u8` kind. All integers in the envelope use network byte order.
Strings have a `u16` byte length. A Hello also checks chunk and image limits.
The payload remains a [Message Storage image](../components/message_storage/README.md).

新連線第一幀須為 Hello。雙向同時連線時，較小 VID 保留其發起的連線。
訂閱使用需求 ID、schema hash 與本機 Topic。Status 確認狀態，Source 另列來源 ID、
容量、深度及名稱。Data 以需求 ID、來源 ID、序號、發布 UTC、完整長度及偏移量重組。
Retire 移除單一來源，Cancel／Cancelled 結束需求。斷線後重建目前需求，不沿用舊連線的分段。
見 [欄位編碼](protocol.cpp) 與 [控制處理](exchange.cpp)。

## Multicast discovery / 群播探索

每個啟用探索的 Transport 持有兩個 UDP Socket。接收端共用探索埠，依指定介面加入群組，
只有它登記到 SocketPoller。送端使用相同的介面設定，TTL 為 1，來源埠由 OS 分配。
兩端都啟用群播回送，讓不同平台能在同機接收。TCP 候選端點取自封包來源 IP 和
Beacon 內的服務埠，詳見[尋址規則](../VINC_TO_VINC.md#名稱探索與連線)。

任一端設定或接收登記失敗時，回收已取得的探索資源，保留診斷與手動 TCP。
接收錯誤除 `WouldBlock` 外會移除監看並釋放兩端，既有 TCP 仍可傳輸。
單次送出失敗會留下診斷並保留兩端，由 Service 於下一次公告週期重試。
因此 `network status` 的 `discovery=1` 表示探索端點已就緒，仍須查看最近故障與對端狀態。

## Limits / 容量與等待

預設值由 [config.hpp](../common/include/vinc/config.hpp) 管理，線上格式由
[protocol.hpp](protocol.hpp) 與 [transport.hpp](transport.hpp) 管理。

| 範圍 | 上限或間隔 |
| --- | --- |
| 服務 | 64 條 TCP 連線含握手、512 個探索名稱、16,384 組匯出 Topic 與 schema |
| 單一連線 | 每方向 16,384 條需求、256 個待送控制幀、128 筆待送正文 |
| 傳輸 | 64 KiB 一幀，單段正文最多 65,408 bytes，單筆完整映像最多 128 MiB |
| 待送與重組正文 | 每連線 256 MiB、服務合計 512 MiB。多端共用的待送映像在服務只計一次 |
| 匯入 | 每個 Publisher 至少 2 格。小映像沿用來源深度，最多 64 格，額外深度受 2 MiB 正文預算限制 |
| 預設排程 | 每輪檢查至多 32 個匯出來源組。活躍輪等待 1 ms，閒置輪 10 ms。需求與來源定期補查間隔 250 ms |
| 連線 | 握手、停滯與控制回覆使用 5 秒期限，重試間隔逐步增加至最多 10 秒 |

正文預算不包含 Socket 緩衝、控制表格、序列化暫存與本機 Bus 共享記憶體。
大映像仍需兩格，可由 [Bus 共享預算](../message_bus/SHARED_BUDGET.md) 拒絕配置。
來源名單有變時，每條需求只保留一個更新標記，傳輸可寫時才依最新狀態依序產生退場、狀態、來源公告。
跨 Topic 的同時變更不會一次展開成所有控制幀。滿載時可丟正文，無法保留必要的控制幀時斷開該連線，之後重新協商。
等待間隔是傳給 OS 的要求，無端到端延遲保證。

## Outstanding validation / 待驗

[macOS 回送驗收](VALIDATION.md#macos-discovery)已完成。Windows／Linux 的收發分離回歸、
Windows 跨 App 尾端延遲及三台實體主機互通見 [TODO](../../../TODO.md#vinc-to-vinc)。
