# Control 與 MCP 的 Topic 查詢驗收

[#67](https://github.com/JayTDawgzone1994/open-vinc/issues/67) 的重現案例只命中一筆卻要查 35 頁。
目錄按完整名稱排序，包含搜尋無法在第一筆命中後排除後面的名稱。原本每掃完 128 筆就交回游標，
MCP 每頁又需重新連線並核對 App 身分。這是查詢往返成本，沒有發現遺失資料。
對外行為見 [Control 契約](README.md#topics)。

## 查詢成本

在同一台 Ryzen 7 5700X3D 上比較 Open-VINC `183144b`、vinc-mcp `d17afcb` 與本輪改動。
使用 Release 搬移 SDK 建置獨立 TopicLab，登記 `lab/100000` 至 `lab/104364` 共 4,365 個 Lazy Publisher。
直接 Control 沿用一條連線。MCP 維持一個 stdio session，每次呼叫工具都向 App 重新確認身分。
每次走到 `next: null`，核對完整名稱、順序、筆數與游標進度。

下表以「總頁數／其中空頁數」記錄兩平台的對照。Control 一頁為一次清單請求，MCP 一頁為一次工具呼叫。

| 條件 | 筆數 | 原版 1 批 | 採用 4 批 | 實驗 8 批 | 改用 4 批版的前綴 |
| --- | ---: | ---: | ---: | ---: | ---: |
| `lab/100019` | 1 | 35／34 | 10／9 | 6／5 | 1／0 |
| `104364`（前綴用 `lab/104364`） | 1 | 35／34 | 9／8 | 5／4 | 1／0 |
| `lab/none` | 0 | 35／35 | 9／9 | 5／5 | 1／1 |
| `lab/` | 4,365 | 273／0 | 273／0 | 273／0 | 273／0 |

另查 `prefix="lab/1043"` 的 65 筆結果，兩平台皆為 5 頁。前綴查找直接使用有序目錄，
沒有新增常駐索引。若另指定 schema，仍須檢查範圍內每個候選。續查有時間預算，負載升高時頁數可能增加。
搬移 SDK 複驗時，Windows MCP 查詢末筆的包含搜尋出現過 9 與 10 頁。完整走訪的結果相同。

### 時間與公平性

下表單位為 ms。前四欄為查完 `lab/100019` 的中位數，直接 Control 各 5 輪、MCP 各 3 輪。
另用一條連線連續走完 45 次零命中搜尋，原連線同步查 `app.info`，最後一欄取 3 輪 p99 的中位數。

| 平台與批數 | Control 包含 | Control 前綴 | MCP 包含 | MCP 前綴 | 並行 app.info p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows 1 | 180.79 | — | 523.84 | — | 27.37 |
| Windows 4 | 10.10 | 0.90 | 137.90 | 12.56 | 28.27 |
| Windows 8 | 4.66 | 0.73 | 36.59 | 4.39 | 22.77 |
| WSL 1 | 19.96 | — | 78.36 | — | 0.96 |
| WSL 4 | 7.54 | 0.54 | 24.12 | 2.19 | 1.25 |
| WSL 8 | 5.54 | 0.53 | 15.91 | 2.40 | 1.54 |

採用 4 批。8 批減少更多往返，但並行管理請求在 WSL 的 p99 較高。Windows 時間波動大，
例如另一次原版 Control 包含搜尋中位數為 51.02 ms。頁數比單次加速倍率更可重現。
以上數值包含用戶端處理，沒有將兩條路徑的時間差解讀為單一元件的成本。

### MCP 分段追蹤

另在 SDK 回歸期間，於測試子程序量測讀公告、開連線、`control.discover`、`topic.list` 及關閉。
每欄是查完 `lab/100019` 的 3 次累計時間中位數，單位 ms。各欄獨立取中位數，不宜相加。
其餘時間也包含 stdio、工具與用戶端處理。此組加了計時，與上表分開判讀。

| 平台與方法 | 頁數 | 公告、開連線及確認身分 | 清單請求 | 關閉 | 完整走訪 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Windows 原版 | 35 | 407.74 | 183.99 | 1.20 | 656.80 |
| Windows 包含 | 10–12 | 106.67 | 57.77 | 0.36 | 183.87 |
| Windows 前綴 | 1 | 2.21 | 1.05 | 0.03 | 6.63 |
| WSL 原版 | 35 | 9.43 | 23.31 | 0.95 | 92.65 |
| WSL 包含 | 10 | 2.66 | 8.50 | 0.26 | 28.24 |
| WSL 前綴 | 1 | 0.27 | 0.67 | 0.03 | 2.78 |

Windows 原版反覆建立連線並確認身分的累計時間高於清單請求。減少頁數即可降低兩項成本，
每個 MCP 工具呼叫仍會核對 App 實例。未引入連線池。Windows 的其中一輪包含搜尋用了 12 頁，
因此 10 頁是實測結果，不能當作呼叫次數上限。

## 可重跑的案例

兩端都使用 Ninja、C++23、Python MCP 1.30.0，設定 `BUILD_TESTING=ON`、`VINC_INSTALL_SDK=ON`。

| 環境 | 編譯器與標準庫 | CMake／Ninja | Python |
| --- | --- | --- | --- |
| Windows x64 10.0.26300 | MSVC 19.51.36257、MSVC STL 14.51 | 4.3.2／1.13.2 | 3.13.12 |
| WSL2 Ubuntu 24.04.5 x86_64，Linux 6.18.58.1 | GCC 13.3、libstdc++ | 3.28.3／1.11.1 | 3.12.3 |

在兩個獨立的建置目錄分別執行 Debug 與 Release，以下以 Release 為例。

```sh
ctest --test-dir BUILD -C Release -j 1 --no-tests=error --output-on-failure -R '^(message_bus[.].+|module[.]management|control_api[.].+|app[.]control_.+|sdk[.](consumer|package_inventory|installed_consumer|installed_application|external_consumer))$'
```

- `message_bus.topic_queries` 在真實 Bus 驗排序、整頁結尾、schema 未命中仍計入掃描、跨條件游標拒絕。
  兩頁之間移除已消費的鍵並插入較早的鍵，續查不漏後方資料，重新查詢可見新鍵。
  4,365 個 Lazy Topic 的兩輪面板操作核對需求 0 → 14 → 0 → 14 → 0 與配置紀錄。
- `app.control_replies` 登記 513 個 Lazy Publisher，最後一筆落在 4 批預算之外。
  包含搜尋必須先回空頁與游標，走完才能找到它。相同字串改用前綴必須一頁完成。
- 搬移 SDK 後，使用一個 Module 在 `on_start` 逐一註冊 `vinc::int3` Publisher，配置為 Lazy、2 槽、每槽 1,024 bytes。
  不推送訊息，不啟動訂閱者。在 `--control` 模式下對同一 App 執行上表的查詢。
  每輪前後核對 4,365 個 Publisher 的需求總數及末筆的 `ringActive`。
  MCP 端使用 `vinc_topic_list`，每次傳回原始篩選與游標。完整名稱可直接以 `vinc_topic_describe` 查端點。

## 整合驗收

2026-12-31 的指定 CTest 結果如下。每組態以測試名稱去重，包含三項 SDK 消費端測試，
不重複計入首輪選測或重跑。這次只統計相關元件。

| 平台 | Debug | Release |
| --- | ---: | ---: |
| Windows | 68/68 | 68/68 |
| WSL2 | 71/71 | 71/71 |

- Release SDK 搬移前後核對相對路徑與每檔 SHA-256，Windows 1,321 檔、WSL 1,299 檔全部相符。
  兩邊的外部 App 都正常退出，查詢前後皆為 4,365 筆登記且無訂閱需求，抽查的 Lazy Ring 未配置。
  CLI 前綴查出 65 筆，子字串查出 1 筆。完整名稱透過 Control 與 MCP 各一次取得單一發布者。
- 獨立 vinc-mcp 在 Windows、WSL 各通過 97/97，包含真實 stdio 啟停與資料收發。
  另以舊 App 配新 SDK、新 App 配舊 SDK，兩平台都明確拒絕前綴並回覆 `unsupported_feature`，
  原有包含搜尋仍可使用。API 1.1 的支援能力取決於 App 與 Python 用戶端，不能只看版本號。
- macOS 原生複驗仍待完成。此處 Linux 結果取自 WSL2。

## 首敗與排除

- 首次建立基準時，來源封裝缺少子模組的 Git 資訊，Windows SDK 也缺少未建置的 Python Runtime 靜態庫。
  補齊隔離來源與安裝目標後重建。WSL 的 MCP 子程序首次缺少套件 metadata，裝入隔離環境後再量測。
- WSL 初次由原版切到 4 批、Windows Release 由 8 批切回 4 批時，複製檔案保留較早的修改時間，
  Ninja 沿用前一版物件。前者被能力檢查擋下，後者由 513 筆測試抓到第一頁越界命中。
  比對時間與庫雜湊後更新隔離來源時間、重新連結和匯出。舊產物不列入正式驗收。
- WSL 的新斷言原先將 `schema="0"` 當成錯誤。獨立請求確認 Control 接受它作為不篩選，
  `"00"` 才是格式錯誤。測試分別覆蓋兩者，保留原有的 Control 和 MCP 輸入規則。
