# Shared-memory budget / 共享記憶體預算

`vinc.message_bus_max_shared_bytes` is a per-App **uint64 byte budget**, default
**0 = no aggregate quota**, with `Limited` permission and `RestartHint::None`.
Central registers it after loading Param persistence and before starting Modules.
Standalone Bus uses `Limits::max_shared_bytes` with the same zero semantics.

這是每個 App 自己的 Bus 活躍共享區額度，並非整個程序的 RAM 上限。
預設 0 不限制總額度；非零值（包含很小的值）都合法，不會偷偷放大或改寫。
使用既有 Param 載入及保存流程，不新增 CMake／Kconfig 入口。

```tcl
param set vinc.message_bus_max_shared_bytes 1073741824
param save
# Disable the aggregate quota again; save separately if this should persist.
param set vinc.message_bus_max_shared_bytes 0
```

The test-only [notification flag](DESIGN.md#notification-flag) is outside this
payload quota. It costs 24 logical bytes per participating receiver generation,
plus page rounding, native handles, mappings and an App journal reservation.
正式版不主動申請旗標。候選版配置失敗時繼續直接通知，仍受系統資源限制。

## Admission and release / 登記與釋放

- The serialized Bus worker copies the committed budget once per allocation
  request. All rings and the counter for one activation share the same snapshot. No Param
  reads are added to publish, commit or pump's message-copy path.
- A limit reduction retains existing rings and communication. Only requests
  adding shared bytes can fail for exceeding the budget; the first subscription
  to an idle Lazy Publisher can activate several rings in one transaction.
  Additional readers reuse the active rings. Raising the limit or setting
  zero lets subsequent requests retry.
- An unreadable setting rejects new allocation with its cause; it never silently
  becomes unlimited. Release, rollback and exit cleanup do not read this setting.
- Zero disables only the quota comparison. Alignment, layout, platform-size and
  accounting overflow checks still apply. Native failures remain Result failures;
  allocator/exception policy is unchanged.

- 既有 Bus worker 在需要新增共享配置時讀一次獨立副本；同次登記共用這份額度。
  Param 修改成功不代表正在進行的舊登記會重新判斷；下一次登記才採用新值。
- 降額不縮小或撤銷既有 Ring，也不停止收發；新增配置若超額就拒絕。
  首位 Subscriber 會一次啟用同 Topic 的所有 Idle Lazy 來源，額度不足就整批拒絕。
  後續訂閱不新增共享 bytes，仍受 Reader 名額限制。
- 參數讀取失敗回報原因，不回退成 0。釋放／回滾／退出回收不依賴 Param 可讀。
- 0 不略過尺寸與算術檢查，也不保證 OS 永遠能配置成功，或 OS OOM kill 後仍可存活。

## Ownership and accounting / 所有權與記帳

Accounting includes active ring controls, aligned payloads and one 8-byte counter
per Topic with a live ring or a subscription. Idle-only registrations hold no shared bytes. It excludes OS rounding, local containers/copies and retired mappings
still held by another process. See [Bus accounting](README.md) for the existing
statistics and [resource recovery](../module_system/INSTANCE.md) for journal ownership.

Publisher dimensions are validated independently of this quota. Valid dimensions
over quota fail when allocation is requested with `ResourceExhausted`; they do not trigger
[Publisher-default correction](PUBLISHER_DEFAULTS.md). On failure, confirmed-clean
reservations are retired; uncertain cleanup remains recorded for restart recovery.

[Lazy 來源](LAZY_PUBLISHER.md)退役後不再計費，舊映射和新世代可短暫並存，實體用量可能高於額度。
合法尺寸超過額度會在實際申請配置時失敗，不是非法參數，不得修正 Publisher 預設值。
失敗後不登記成功端點、不虛占活躍額度；確認可清理的預留撤銷，清理不確定的名稱保留。

Module System owns the Param consumer; Bus receives a designated value source and
does not depend on Param. Teardown joins Bus before destroying that consumer and
Param. Wire formats and message layouts are unchanged by this setting.

Module System 負責接線，Bus 不反向依賴 Param；先停止 Bus 再銷毀參數消費端。
本輪不改協定或訊息布局。驗證與平台缺口見 [stage 2 report](../ui/TOPIC_CAPACITY_VALIDATION.md#stage-2)。
