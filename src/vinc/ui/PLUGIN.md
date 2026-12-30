# UI Plugin API v1

UI plugin 是瀏覽器 ES module，與 C++ 的 Module DLL／ModuleHost 無關。
它取得 DOM container 與有限的 PanelContext；第一版不提供中央操作 API。
信任、路徑、大小與重啟契約見 [README](README.md)。

## 套件

在 App 執行檔旁建立 `extensions/ui/your.plugin/`，把下列內容存成 `plugin.json`，
連同 `index.js` 放入該目錄。若使用明確指定的 UI `--root`，改放到該 root 下的
`plugins/your.plugin/`。重啟 UI 後重新整理瀏覽器。

```json
{
    "id": "your.plugin",
    "name": "My tools",
    "version": "1.0.0",
    "apiVersion": 1,
    "entry": "index.js",
    "panels": [
        { "id": "status", "title": "My status", "multiple": true }
    ]
}
```

ID 為 ASCII 字母數字、`_- .`（不含空白、斜線、`..`）；`apiVersion` 必須是整數 1。
未知版本拒絕，無相容猜測。`entry` 是套件內存在的 `.js` 檔。
標題／內容字串可用 UTF-8，檔名限 README 的 ASCII 路徑規則。
不要帶 node_modules；自行 build 成可在瀏覽器直接 import 的 JS，相對 import／CSS／資源與 manifest 一起部署。
不支援 npm bare import、遠端 CDN scripts、TypeScript 原始檔或 `.vue` 原始檔直接執行。
`multiple: false` 再次開啟時切到現有面板；true 每次建立新實例。

`index.js`：

```js
export function createPanel(panelType, container, context) {
    const text = document.createElement("p");
    text.textContent = `Hello from ${context.instanceId}`;
    container.append(text);

    const button = document.createElement("button");
    button.textContent = "Notify";
    container.append(button);
    const notify = () => context.notify("Hello!");
    button.addEventListener("click", notify);
    context.onDispose(() => button.removeEventListener("click", notify));

    return {
        setVisible(visible) {
            // Pause expensive rendering while the tab is hidden.
        },
        dispose() {
            text.remove();
            button.remove();
        },
    };
}
```

`createPanel` 必須同步回傳含 `setVisible`／`dispose` 的物件。
非同步資料初始化由 plugin 啟動並用 `context.signal` 取消；不能回傳 Promise 當 PanelInstance。
工作區在建立完成後呼叫一次 setVisible，其後切換再呼叫；不要假設建立後一定還是目前分頁。

## SDK 邊界

型別來源：`web/sdk/index.ts`。TypeScript plugin 可以 `import type` 它，編譯後不產生 runtime 相依。

| API | 契約 |
| --- | --- |
| instanceId | 當前頁面的唯一 panel 身分，不是 Module MID |
| signal | 關閉或 lifecycle 失敗時 abort；plugin 必須讓自己的非同步工作觀察它 |
| setTitle(text) | 更改此實例分頁名稱，截至 80 字元；銷毀後無作用 |
| notify(text) | 工作區的單一通知列，後訊息取代前訊息，最多 240 字元；不是 Vinc Log |
| onDispose(fn) | 登記資源清理，按反序執行；一筆拋出不阻擋其餘清理 |
| setVisible(bool) | 暫停／恢復繪圖等昂貴工作；隱藏分頁不自動銷毀 |
| dispose() | 一次釋放自己擁有的資源；工作區同時清除 container 子節點 |

勿把 DOM、Vue instance、callback 等保存到 module-wide cache 造成面板關閉後仍被引用。
若使用 Vue，plugin 自己 createApp(container) 並於 dispose 呼叫 app.unmount()。
CSS 放在自己的 container／ShadowRoot 範圍，可用相對 URL 的 stylesheet；SDK 不提供全域 UI 元件庫。

JavaScript import cache 以整頁為生命週期，關閉分頁不等於卸載 JS。
plugin 有完整同 origin JavaScript 能力，Shadow DOM **不是 sandbox**；不可信程式碼不能靠這個介面安全執行。

## Theme tokens / 主題變數

The workspace owns the following `--vinc-ui-*` CSS custom properties. They inherit
through Shadow DOM, including nested roots. Official plugins consume them rather
than force a color scheme. Third-party plugins may opt in; the workspace does not
rewrite their CSS. This adds no PanelContext method or plugin API version change.

工作區維護下列 CSS 變數，透過一般繼承穿過 Shadow DOM（含巢狀 root）。官方 Plugin
共用它們，不固定暗色；第三方可自願採用，框架不覆寫其 CSS。不增加 PanelContext 方法
或變更 Plugin API 版本。

| Properties / 變數（prefix: `--vinc-ui-`） | Purpose / 用途 |
| --- | --- |
| `bg`, `surface`, `raised`, `hover` | Page, panels, controls and hover backgrounds / 背景層次 |
| `text`, `muted`, `border` | Primary/secondary text and separators / 文字與分隔線 |
| `brand`, `brand-hover`, `on-brand` | Brand button backgrounds and foreground / 品牌按鈕 |
| `accent-text`, `focus`, `selected` | Readable accents, focus outlines, selected backgrounds / 強調、焦點、選取 |
| `success`, `warning`, `danger`, `inactive` | Diagnostic foregrounds/borders; accompany with text or icons / 診斷語意 |
| `warning-bg`, `grid`, `shadow`, `backdrop` | Warning surfaces, graph dots, dialog shadow/overlay / 輔助表面 |

```css
:host {
    color-scheme: inherit;
    color: var(--vinc-ui-text, #292929);
}
.panel {
    background: var(--vinc-ui-surface, #faf9f6);
    border: 1px solid var(--vinc-ui-border, #d8d7d2);
}
```

Use fallbacks for standalone previews outside this workspace. Do not redefine the
inherited tokens on `:host` unless deliberately choosing a custom theme: doing so
blocks updates from the workspace. CSS resolves system changes for styled elements.
Bitmap layers such as the Graph canvas repaint from these tokens on a theme change
and remove their listener on unmount. Color is not a substitute for status text.

獨立預覽時使用 fallback；不要在 `:host` 重新指定繼承變數，除非刻意自訂主題，否則會
擋住工作區更新。一般元素由 CSS 處理系統切換。Graph 的畫布會在切換時重讀色彩並重繪，
卸載時移除監聽器，無須輪詢或重建面板。
狀態不能只依賴顏色辨認。

## Read-only query APIs / 唯讀查詢 API

PanelContext remains version 1. Topic data is API 4 and Graph data is API 6.
These version numbers describe different interfaces. Obtain `/api/session` with
`X-Vinc-UI: 1`, keep its token only in memory, and use Bearer authorization.
See the [UI paging contract](README.md#paged-browsing) for exact routes, fields,
cursors, limits and failure behavior. `HEAD` validates without collecting data.

PanelContext 仍為 v1。Topic 資料 API 4 與 Graph 資料 API 6 各自編版。
先取得記憶體內的 session token，再帶 Bearer 查詢；完整路由／游標／錯誤契約見上述連結。
隱藏／銷毀面板時取消本地請求，拒絕舊回覆，不把失敗當空資料或綠燈。
Graph 逐頁收集必須標記尚未完成／中途失敗；Topic 無匹配頁仍可能帶下一頁游標。
64-bit ID／hash／計數維持十進位字串；preview text 是有界純文字，不是 HTML，
也不是可重新發布的完整訊息編碼。這些能力不授予中央管理權限。
