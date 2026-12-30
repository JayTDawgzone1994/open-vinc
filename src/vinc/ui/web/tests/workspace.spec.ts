import { test, expect, type Locator } from "@playwright/test";
import { spawn, type ChildProcessWithoutNullStreams } from "node:child_process";
import { cp, mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import path from "node:path";

const build = path.resolve(process.env.VINC_UI_BUILD ?? "../../../../build/windows-msvc-debug");
const executable = path.join(
    build,
    "framework/ui/vinc_ui_test_server" + (process.platform === "win32" ? ".exe" : ""),
);
let processServer: ChildProcessWithoutNullStreams;
let root: string;
let url: string;

async function start(): Promise<void> {
    processServer = spawn(executable, [root], { windowsHide: true });
    url = await new Promise<string>((resolve, reject) => {
        let stdout = "";
        let stderr = "";
        const timeout = setTimeout(() => reject(new Error("UI server start timeout")), 10000);
        processServer.stderr.on("data", (bytes) => {
            stderr += String(bytes);
        });
        processServer.on("error", reject);
        processServer.on("exit", (code) => {
            clearTimeout(timeout);
            reject(new Error(`Server exit ${code}: ${stderr}`));
        });
        processServer.stdout.on("data", (bytes) => {
            stdout += String(bytes);
            if (stdout.includes("\n")) {
                clearTimeout(timeout);
                resolve(`http://127.0.0.1:${Number(stdout.trim())}`);
            }
        });
    });
}

async function stop(): Promise<void> {
    if (!processServer || processServer.exitCode !== null) {
        return;
    }
    await new Promise<void>((resolve) => {
        const timeout = setTimeout(() => processServer.kill(), 5000);
        processServer.once("exit", () => {
            clearTimeout(timeout);
            resolve();
        });
        processServer.stdin.end("stop\n");
    });
}

async function addPlugin(id: string, source: string): Promise<void> {
    const directory = path.join(root, "plugins", id);
    await mkdir(directory, { recursive: true });
    await writeFile(
        path.join(directory, "plugin.json"),
        JSON.stringify({
            id,
            name: id,
            version: "1",
            apiVersion: 1,
            entry: "index.js",
            panels: [{ id: "main", title: id, multiple: false }],
        }),
    );
    await writeFile(path.join(directory, "index.js"), source);
}

test.beforeAll(async () => {
    root = await mkdtemp(path.join(build, "ui-browser-"));
    await cp(path.join(build, "framework/ui/dist/app"), path.join(root, "app"), { recursive: true });
    await cp(path.join(build, "framework/ui/dist/plugins"), path.join(root, "plugins"), { recursive: true });
    await addPlugin(
        "test.lifecycle",
        `
        window.pluginEvaluations = (window.pluginEvaluations || 0) + 1;
        export function createPanel(type, root, context) {
            window.pluginCreates = (window.pluginCreates || 0) + 1;
            root.textContent = "External test panel";
            context.onDispose(() => {
                window.pluginCleanup = context.signal.aborted;
            });
            return {
                setVisible() {},
                dispose() {
                    window.pluginDisposed = true;
                }
            };
        }
    `,
    );
    await addPlugin(
        "test.broken",
        `export function createPanel() { throw new Error("Expected fixture failure"); }`,
    );
    await start();
});
test.afterAll(async () => {
    await stop();
    if (root) {
        await rm(root, { recursive: true, force: true });
    }
});

// Traverse ShadowRoot hosts as well as ordinary parents to measure actual
// rendered text against the nearest opaque surface, rather than token strings.
async function expectReadable(locator: Locator): Promise<void> {
    await expect(async () => {
    const ratio = await locator.evaluate((element) => {
        if (!element.isConnected) { return 0; }
        const channels = (color: string) => color.match(/[\d.]+/g)!.map(Number);
        const luminance = (rgb: number[]) => {
            const linear = rgb.slice(0, 3).map((channel) => {
                const value = channel / 255;
                return value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4;
            });
            return linear[0]! * 0.2126 + linear[1]! * 0.7152 + linear[2]! * 0.0722;
        };
        let ancestor: Element | null = element;
        let background = [255, 255, 255];
        while (ancestor) {
            const rgba = channels(getComputedStyle(ancestor).backgroundColor);
            if (rgba.length === 3 || rgba[3] === 1) {
                background = rgba;
                break;
            }
            const root = ancestor.getRootNode();
            ancestor = ancestor.parentElement ?? (root instanceof ShadowRoot ? root.host : null);
        }
        const foreground = luminance(channels(getComputedStyle(element).color));
        const backing = luminance(background);
        return (Math.max(foreground, backing) + 0.05) / (Math.min(foreground, backing) + 0.05);
    });
    expect(ratio, (await locator.textContent()) ?? undefined).toBeGreaterThanOrEqual(4.5);
    }).toPass();
}

for (const theme of ["light", "dark"] as const) {
    test(`system ${theme} theme reaches mounted panels without reloading`, async ({ page }) => {
        await page.emulateMedia({ colorScheme: theme });
        await page.goto(url);
        const background = theme === "dark" ? "rgb(24, 24, 24)" : "rgb(244, 243, 240)";
        await expect(page.locator("html")).toHaveCSS("background-color", background);
        await expectReadable(page.locator(".welcome-content > p"));
        await expectReadable(page.getByRole("button", { name: "Open example panel" }));
        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-workspace.png`), fullPage: true });

        await page.getByRole("button", { name: /test.lifecycle/ }).click();
        await expect(page.getByRole("dialog")).toBeVisible();
        await expectReadable(page.getByRole("dialog").locator("p").first());
        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-trust.png`), fullPage: true });
        await page.getByRole("button", { name: "Cancel", exact: true }).click();

        await page.getByRole("button", { name: "Open example panel" }).click();
        await page.getByRole("button", { name: "Increment" }).click();
        const counter = await page.locator(".count").elementHandle();
        const opposite = theme === "dark" ? "light" : "dark";
        await page.emulateMedia({ colorScheme: opposite });
        await expect(page.locator("html")).not.toHaveCSS("background-color", background);
        await expect(page.locator(".count")).toHaveText("1");
        expect(await counter!.evaluate((element) => element.isConnected)).toBe(true);
        await expectReadable(page.locator(".count"));
        await page.emulateMedia({ colorScheme: theme });
        await expect(page.locator("html")).toHaveCSS("background-color", background);

        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-example.png`), fullPage: true });

        await page.route("**/api/topics?*", (route) =>
            route.fulfill({
                json: {
                    apiVersion: 4, next: "", complete: true,
                    available: true,
                    topics: ["green", "yellow", "red", "gray"].map((status) => ({
                        name: `camera/${status}`,
                        type: "Frame",
                        schema: "1",
                        known_type: true,
                        hz: 30,
                        status,
                        reason: "Diagnostic sample",
                        subscribers: 1,
                        publisher_count: 0,
                        lost: "0",
                        oversized: "0",
                        publishers: [],
                    })),
                },
            }),
        );
        await page.route("**/api/topics/diagnostics?*", (route) => {
            const name = new URL(route.request().url()).searchParams.get("topic")!;
            const status = name.split("/")[1];
            return route.fulfill({ json: { apiVersion: 4, state: "ready", topic: {
                name, type: "Frame", schema: "1", hz: 30, status, reason: "Diagnostic sample",
                subscribers: 1, lost: "0", oversized: "0", publishers: [],
            } } });
        });
        await page.route("**/api/topics/preview?*", (route) =>
            route.fulfill({
                json: {
                    apiVersion: 4,
                    state: "ready",
                    publisher: "camera",
                    count: "1",
                    utc: "2026-11-05T00:00:00Z",
                    text: "{sequence: 1}",
                },
            }),
        );
        await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
        await expect(page.locator("tbody tr")).toHaveCount(4);
        for (const light of await page.locator(".light").all()) {
            await expectReadable(light);
        }
        await page.getByRole("button", { name: "camera/green", exact: true }).click();
        await expect(page.locator(".payload")).toContainText("sequence");
        await expectReadable(page.locator(".payload"));
        await page.getByPlaceholder("Name contains (case-sensitive)").focus();
        await expect(page.getByPlaceholder("Name contains (case-sensitive)")).toHaveCSS("outline-style", "solid");
        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-topics.png`), fullPage: true });

        const health = () => ({
            degraded: false,
            targetMid: "0",
            failures: "0",
            reopenAttempts: "0",
            recoveries: "0",
            firstFailure: "0",
            lastError: "",
        });
        let graphReads = 0;
        await page.route("**/api/graph?*", (route) => {
            graphReads += 1;
            return route.fulfill({
                json: {
                    apiVersion: 6, next: "", complete: true,
                    kind: new URL(route.request().url()).searchParams.get("kind"),
                    atomicSnapshot: false,
                    capturedAt: 1793836800000,
                    modules: new URL(route.request().url()).searchParams.get("kind") === "modules" ? [
                        {
                            mid: "1",
                            name: "camera",
                            type: "Camera",
                            state: 2,
                            ready: true,
                            current: true,
                            health: "degraded",
                            reason: "Backup camera in use",
                            changedAgoMs: "120",
                            notifications: {
                                observed: true,
                                receiver: health(),
                                localSender: health(),
                                publisherRoutes: health(),
                            },
                        },
                    ] : [],
                    connections: new URL(route.request().url()).searchParams.get("kind") === "connections" ? [
                        { mid: "1", topic: "camera/frames", role: "publish", id: "1", schema: "1" },
                    ] : [],
                },
            });
        });
        await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
        await expect(page.locator(".vue-flow__node")).toHaveCount(2);
        const node = page.locator(".vue-flow__node").first();
        await node.click();
        await expect(node).toHaveCSS("outline-style", "solid");
        await expect(node).toHaveCSS(
            "border-top-color",
            theme === "dark" ? "rgb(120, 198, 152)" : "rgb(35, 115, 69)",
        );
        await expectReadable(node);
        const status = node.locator(".module-health");
        await expect(status).toHaveText("Degraded");
        await expectReadable(status);
        await expect(page.locator(".health-reason")).toHaveText("Backup camera in use");
        await expectReadable(page.locator(".health-report p"));
        const handle = await node.elementHandle();
        const position = await node.getAttribute("style");
        const panel = page.locator(".graph-panel");
        const surface = theme === "dark" ? "rgb(32, 32, 32)" : "rgb(250, 249, 246)";
        await expect(panel).toHaveCSS("background-color", surface);
        await page.emulateMedia({ colorScheme: opposite });
        await expect(panel).not.toHaveCSS("background-color", surface);
        await expectReadable(node);
        await expectReadable(status);
        expect(await handle!.evaluate((element) => element.isConnected)).toBe(true);
        expect(await node.getAttribute("style")).toBe(position);
        expect(graphReads).toBe(2);
        await page.emulateMedia({ colorScheme: theme });
        await expect(panel).toHaveCSS("background-color", surface);
        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-graph.png`), fullPage: true });
        await page.setViewportSize({ width: 390, height: 844 });
        expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBe(true);
        await page.screenshot({ path: path.join(build, `ui-theme-${theme}-mobile.png`), fullPage: true });
    });
}

test("official panels, independent state and responsive workspace", async ({ page }) => {
    await page.goto(url);
    await expect(page.getByRole("status", { name: "" }).first()).toContainText("Connected");
    await page.screenshot({ path: path.join(build, "ui-workspace-desktop.png"), fullPage: true });
    await page.getByRole("button", { name: "Open example panel" }).click();
    await expect(page.getByRole("dialog")).not.toBeVisible();
    await page.getByRole("button", { name: "Increment" }).click();
    await page.locator(".open-panel").filter({ hasText: "Example panel" }).click();
    await expect(page.getByRole("tab")).toHaveCount(2);
    await expect(page.locator(".tab-content:visible .count")).toHaveText("0");
    await page.getByRole("tab", { name: "Example · 1" }).click();
    await expect(page.locator(".tab-content:visible .count")).toHaveText("1");
    await page.screenshot({ path: path.join(build, "ui-example-desktop.png"), fullPage: true });
    await page.setViewportSize({ width: 390, height: 844 });
    await page.screenshot({ path: path.join(build, "ui-example-mobile.png"), fullPage: true });
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBeTruthy();
});

test("trust precedes evaluation, approval survives refresh, singleton and disposal", async ({ page }) => {
    await page.goto(url);
    const open = page.locator(".open-panel").filter({ hasText: "test.lifecycle" });
    await open.click();
    await expect(page.getByRole("dialog")).toBeVisible();
    expect(await page.evaluate(() => (window as any).pluginEvaluations)).toBeUndefined();
    await page.getByRole("button", { name: "Cancel", exact: true }).click();
    expect(await page.evaluate(() => (window as any).pluginEvaluations)).toBeUndefined();
    await open.click();
    await page.getByRole("button", { name: "Trust and open" }).click();
    await expect(page.getByText("External test panel")).toBeVisible();
    await open.click();
    await expect(page.getByRole("tab")).toHaveCount(1);
    expect(await page.evaluate(() => (window as any).pluginCreates)).toBe(1);
    await page.getByRole("button", { name: "Close test.lifecycle", exact: true }).click();
    expect(await page.evaluate(() => (window as any).pluginCleanup && (window as any).pluginDisposed)).toBe(
        true,
    );
    await page.reload();
    await open.click();
    await expect(page.getByText("External test panel")).toBeVisible();
    await expect(page.getByRole("dialog")).not.toBeVisible();
});

test("plugin failure stays in its panel", async ({ page }) => {
    await page.goto(url);
    await page.getByRole("button", { name: /test.broken/ }).click();
    await page.getByRole("button", { name: "Trust and open" }).click();
    await expect(page.getByRole("alert")).toContainText("Expected fixture failure");
    await page.locator(".open-panel").filter({ hasText: "Example panel" }).click();
    await expect(page.getByRole("button", { name: "Increment" })).toBeVisible();
});

test("changed content requires fresh consent and disconnect is visible", async ({ page }) => {
    await page.goto(url);
    await page.getByRole("button", { name: /test.lifecycle/ }).click();
    await page.getByRole("button", { name: "Trust and open" }).click();
    await expect(page.getByText("External test panel")).toBeVisible();
    // Keep the origin and every valid schema field; only the server-issued digest
    // changes. The native test separately proves file changes produce that digest.
    await page.route("**/api/ui", async (route) => {
        const response = await route.fetch();
        const data = await response.json();
        data.plugins.find((plugin: any) => plugin.id === "test.lifecycle").digest = "f".repeat(64);
        await route.fulfill({ response, json: data });
    });
    await page.reload();
    await page.getByRole("button", { name: /test.lifecycle/ }).click();
    await expect(page.getByRole("dialog")).toBeVisible();
    expect(await page.evaluate(() => (window as any).pluginEvaluations)).toBeUndefined();
    await page.getByRole("button", { name: "Cancel", exact: true }).click();
    await page.unroute("**/api/ui");
    await page.route("**/api/ui", (route) => route.abort());
    await expect(page.locator(".connection")).toHaveText("Disconnected", { timeout: 10000 });
});

test("Topic Monitor renders diagnostics, safe previews, pause and stale states", async ({ page }) => {
    let state = "green";
    let available = true;
    let stale = false;
    let previewReads = 0;
    const topic = () => ({
        name: "camera/frame",
        type: "UserExampleFrame",
        schema: "18446744073709551615",
        known_type: true,
        hz: 30.5,
        status: state,
        reason: "Writer waiting for reader copy",
        subscribers: 1,
        lost: "2",
        publisher_count: 1,
        overwrites: "1",
        oversized: "0",
        publishers: [
            {
                id: "18446744073709551615",
                mid: "12",
                name: "camera",
                hz: 30.5,
                slots: 4,
                requested_slots: 4,
                message_bytes: "4096",
                shared_bytes: "20000",
                published: "18446744073709551615",
                collisions: "3",
                wait_ns: "1500000000",
                longest_wait_ns: "1100000000",
                current_wait_ns: "1000000000",
            },
        ],
    });
    await page.route("**/api/topics?*", async (route) => {
        if (!available) {
            await route.abort();
            return;
        }
        if (stale) {
            await route.fulfill({
                status: 503, body: "Diagnostic samples are stale",
            });
            return;
        }
        await route.fulfill({ json: { apiVersion: 4, next: "", complete: true, available: true, topics: [topic()] } });
    });
    await page.route("**/api/topics/diagnostics?*", (route) =>
        route.fulfill({ json: { apiVersion: 4, state: "ready", topic: topic() } }));
    await page.route("**/api/topics/preview?*", async (route) => {
        previewReads += 1;
        await route.fulfill({
            json: {
                apiVersion: 4,
                state: "ready",
                publisher: "camera",
                utc: "2026-10-25T00:00:00.000000000Z",
                count: "7",
                text: '{sequence: 42, note: "<img src=x onerror=alert(1)>"}',
            },
        });
    });
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
    await expect(page.getByRole("dialog")).not.toBeVisible();
    const row = page.locator("tr").filter({ hasText: "camera/frame" });
    await expect(row).toHaveAttribute("data-status", "green");
    await expect(row).toContainText("30.50");
    await row.getByRole("button", { name: "camera/frame" }).click();
    await expect(page.locator(".payload")).toContainText("<img src=x onerror=alert(1)>");
    await expect(page.locator(".payload img")).toHaveCount(0);
    await expect(page.locator(".publishers")).toContainText("18446744073709551615");
    state = "yellow";
    await expect(row).toHaveAttribute("data-status", "yellow");
    state = "red";
    await expect(row).toHaveAttribute("data-status", "red");
    await page.getByRole("button", { name: "Pause preview", exact: true }).click();
    await expect(page.locator(".preview-status")).toContainText("Paused");
    const pausedReads = previewReads;
    // Observe the unrelated diagnostics round trip instead of sleeping to infer cancellation.
    state = "green";
    await expect(row).toHaveAttribute("data-status", "green");
    expect(previewReads).toBe(pausedReads);
    await page.getByRole("button", { name: "Resume preview", exact: true }).click();
    await expect.poll(() => previewReads).toBeGreaterThan(pausedReads);
    await page.screenshot({ path: path.join(build, "ui-topics-desktop.png"), fullPage: true });
    await page.setViewportSize({ width: 390, height: 844 });
    await page.screenshot({ path: path.join(build, "ui-topics-mobile.png"), fullPage: true });
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBeTruthy();
    stale = true;
    await expect(row).toHaveAttribute("data-status", "gray");
    await expect(page.locator(".topics-panel .connection")).toContainText("503");
    stale = false;
    await expect(row).toHaveAttribute("data-status", "green");
    available = false;
    await expect(row).toHaveAttribute("data-status", "gray");
    await expect(page.locator(".topics-panel .connection")).toContainText("Disconnected");
    await page.getByRole("button", { name: "Close Topic Monitor", exact: true }).click();
    await expect(page.locator(".topics-panel")).toHaveCount(0);
});

test("Module Graph refreshes only on request and preserves manual arrangement", async ({ page }) => {
    const failures: string[] = [];
    page.on("pageerror", (error) => failures.push(error.message));
    let requests = 0;
    let fail = false;
    const notificationFixture = () => {
        const health = () => ({
            degraded: false,
            targetMid: "0",
            failures: "0",
            reopenAttempts: "0",
            recoveries: "0",
            firstFailure: "0",
            lastError: "",
        });
        return { observed: true, receiver: health(), localSender: health(), publisherRoutes: health() };
    };
    const unreported = { health: "unknown", reason: null, changedAgoMs: null, current: false, ready: true };
    const history = [
        { ...unreported, mid: "1", name: "cameraFront", type: "camera", state: 5, ready: false, notifications: notificationFixture() },
        { ...unreported, mid: "2", name: "", type: "worker", state: 6, ready: false, notifications: notificationFixture() },
    ];
    const snapshot: any = {
        apiVersion: 6,
        atomicSnapshot: false,
        capturedAt: 1793088000000,
        modules: [
            { mid: "3", name: "cameraFront", type: "camera", state: 2, notifications: notificationFixture(),
                health: "healthy", reason: "waiting_for_source", changedAgoMs: "0", current: true, ready: true },
            { ...unreported, mid: "4", name: "detector", type: "vision", state: 2, notifications: notificationFixture() },
            { ...unreported, mid: "5", name: "idleModule", type: "worker", state: 2, notifications: notificationFixture() },
        ],
        connections: [
            { mid: "3", topic: "camera/frames", role: "publish", id: "1", schema: "10" },
            { mid: "3", topic: "camera/frames", role: "publish", id: "2", schema: "10" },
            { mid: "4", topic: "camera/frames", role: "subscribe", id: "3", schema: "10" },
            { mid: "4", topic: "vision/results", role: "publish", id: "4", schema: "11", active: false },
            { mid: "9007199254740999", topic: "vision/results", role: "subscribe", id: "5", schema: "11" },
            { mid: "1", topic: "old/frames", role: "publish", id: "6", schema: "10" },
        ],
    };
    await page.route("**/api/graph?*", (route) => {
        requests++;
        if (fail) {
            return route.fulfill({ status: 503, body: "Query unavailable" });
        }
        const params = new URL(route.request().url()).searchParams;
        expect(params.get("api")).toBe("6");
        expect(params.get("visibility")).toBe("in_use");
        const kind = params.get("kind");
        if (kind === "modules" && !params.get("cursor")) {
            // A full page of retained diagnostics must not end active enumeration.
            return route.fulfill({ json: {
                ...snapshot, kind, next: "active", complete: false, modules: history, connections: [],
            } });
        }
        return route.fulfill({ json: {
            ...snapshot, kind, next: "", complete: true,
            modules: kind === "modules" ? snapshot.modules : [],
            connections: kind === "connections" ? snapshot.connections : [],
        } });
    });
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
    await expect(page.getByRole("dialog")).not.toBeVisible();
    await expect(page.locator(".vue-flow__node")).toHaveCount(6);
    const canvas = page.locator(".graph-canvas");
    const workArea = page.locator(".tab-content:visible");
    const area = (await workArea.boundingBox())!;
    const drawing = (await canvas.boundingBox())!;
    expect(area.height - drawing.height).toBeLessThanOrEqual(48);
    expect(drawing.width).toBeCloseTo(area.width, 0);
    await expect(page.locator(".graph-details")).toHaveCount(0);
    await expect(page.locator(".vue-flow__edge")).toHaveCount(4);
    await expect(page.locator(".graph-note").first()).toContainText("Updated");
    await expect(page.locator(".vue-flow__node").filter({ hasText: "cameraFront" })).toHaveCount(1);
    await expect(page.locator(".vue-flow__node").filter({ hasText: /name pending|old\/frames/ })).toHaveCount(0);
    await expect(page.getByText("publish ×2", { exact: true })).toBeVisible();
    await expect(page.getByText("publish · Idle", { exact: true })).toBeVisible();
    await expect(page.locator(".vue-flow__node").filter({ hasText: "Unresolved MID" })).toBeInViewport();
    const camera = page.locator(".vue-flow__node").filter({ hasText: "cameraFront" });
    const pane = page.locator(".vue-flow__transformationpane");
    const originalView = await pane.getAttribute("style");
    const originalCard = await camera.getAttribute("style");
    const origin = (await camera.boundingBox())!;
    // Drag from the node itself. Middle-button navigation must never move it.
    await page.mouse.move(origin.x + 55, origin.y + 20);
    await page.mouse.down({ button: "middle" });
    await page.mouse.move(origin.x + 95, origin.y + 50, { steps: 6 });
    await page.mouse.up({ button: "middle" });
    await expect.poll(() => pane.getAttribute("style")).not.toBe(originalView);
    expect(await camera.getAttribute("style")).toBe(originalCard);
    await expect(page.locator(".graph-details")).toHaveCount(0);
    const health = camera.locator(".module-health");
    await expect(health).toHaveText("Healthy");
    const unavailable = page.locator(".module-node .module-health").filter({ hasText: "Unknown · No report available" });
    await expect(unavailable).toHaveCount(2);
    expect(await unavailable.first().evaluate((element) => element.scrollWidth <= element.clientWidth)).toBe(true);
    const initialPosition = await camera.getAttribute("style");
    const before = await camera.boundingBox();
    expect(before).not.toBeNull();
    await page.mouse.move(before!.x + 50, before!.y + 20);
    await page.mouse.down();
    await page.mouse.move(before!.x + 100, before!.y + 110, { steps: 8 });
    await page.mouse.up();
    const position = await camera.getAttribute("style");
    expect(position).not.toBe(initialPosition);
    const viewport = await page.locator(".vue-flow__transformationpane").getAttribute("style");
    snapshot.modules.push({
        ...unreported,
        mid: "6",
        name: "newModule",
        type: "worker",
        state: 2,
        notifications: notificationFixture(),
    });
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.locator(".vue-flow__node")).toHaveCount(7);
    expect((await camera.getAttribute("style"))?.match(/transform: [^;]+/)?.[0]).toBe(position?.match(/transform: [^;]+/)?.[0]);
    expect(await page.locator(".vue-flow__transformationpane").getAttribute("style")).toBe(viewport);
    expect(requests).toBe(6);
    // Exceed the existing Topic Monitor polling interval; graph must remain idle.
    await page.waitForTimeout(1300);
    expect(requests).toBe(6);
    await page.getByRole("button", { name: "Fit view", exact: true }).click();
    await page.locator(".vue-flow__node").filter({ hasText: "Unresolved MID" }).click();
    await expect(page.locator(".graph-details")).toContainText("9007199254740999");
    await expect(page.locator(".graph-details")).toContainText("Identity unavailable");
    expect(await canvas.boundingBox()).toEqual(drawing);
    await page.keyboard.press("Escape");
    await expect(page.locator(".graph-details")).toHaveCount(0);
    await page.getByPlaceholder("Module, MID or Topic").fill("camera");
    await expect(camera).toBeVisible();
    await page.getByPlaceholder("Module, MID or Topic").fill("");
    await page.getByRole("button", { name: "Auto-layout", exact: true }).click();
    await page.getByRole("button", { name: "Fit view", exact: true }).click();
    await camera.click();
    await expect(camera).toHaveClass(/notification-green/);
    const report = page.locator(".health-report");
    await expect(report).toContainText("waiting_for_source");
    await expect(report).toContainText("Changed 0 ms before this sample");
    snapshot.modules[0].notifications.publisherRoutes = {
        degraded: true,
        targetMid: "4",
        failures: "3",
        reopenAttempts: "2",
        recoveries: "0",
        firstFailure: "1793088000000000000",
        lastError: "MessageBus Notify: OSAL SystemError <script>",
    };
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(camera).toHaveClass(/notification-yellow/);
    await expect(health).toHaveText("Healthy");
    await expect(camera).toHaveCSS("outline-style", "solid");
    await expect(page.locator(".graph-details")).toContainText("Last affected destination MID: 4");
    await expect(page.locator(".graph-details")).toContainText("OSAL SystemError <script>");
    Object.assign(snapshot.modules[0], { state: 4, ready: false, current: false });
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(camera).toHaveClass(/notification-red/);
    await expect(health).toHaveText("Healthy · Not current");
    await expect(health).toHaveAttribute("data-health", "unknown");
    const reason = "等待來源 <img src=x>\n" + "a".repeat(220);
    Object.assign(snapshot.modules[0], {
        state: 2, ready: true, current: true, health: "unhealthy", reason, changedAgoMs: "9007199254740999",
    });
    snapshot.modules[0].notifications.publisherRoutes.degraded = false;
    snapshot.modules[0].notifications.publisherRoutes.recoveries = "1";
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(camera).toHaveClass(/notification-green/);
    await expect(health).toHaveText("Unhealthy");
    await expect(report).toContainText("Changed 9007199254740999 ms before this sample");
    expect(await report.locator(".health-reason").textContent()).toBe(reason);
    await expect(report.locator("img")).toHaveCount(0);
    expect(await report.evaluate((element) => element.scrollWidth <= element.clientWidth)).toBe(true);
    await expect(page.locator(".graph-details")).toContainText("Failures 3");
    Object.assign(snapshot.modules[0], { health: "unknown", reason: null, changedAgoMs: "30" });
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(health).toHaveText("Unknown");
    await expect(report).toContainText("Changed 30 ms before this sample");
    await expect(report.locator(".health-reason")).toHaveCount(0);
    Object.assign(snapshot.modules[0], { health: "healthy", reason: "waiting_for_source" });
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(health).toHaveText("Healthy");
    await page.screenshot({ path: path.join(build, "ui-graph-desktop.png"), fullPage: true });
    fail = true;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.locator(".graph-error")).toContainText("Only received pages are shown");
    await expect(page.locator(".vue-flow__node")).toHaveCount(0);
    await page.setViewportSize({ width: 390, height: 844 });
    await page.screenshot({ path: path.join(build, "ui-graph-mobile.png"), fullPage: true });
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBeTruthy();
    fail = false;
    // A finite but unrepresentable timestamp must not replace the previous graph.
    snapshot.capturedAt = 1e20;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.locator(".graph-error")).toContainText("Invalid graph response");
    await expect(page.locator(".vue-flow__node")).toHaveCount(0);
    snapshot.capturedAt = 1793088000000;
    snapshot.modules = [];
    snapshot.connections = [];
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.locator(".graph-empty")).toBeVisible();
    await expect(page.locator(".vue-flow__node")).toHaveCount(0);
    await page.getByRole("button", { name: "Close Module Graph", exact: true }).click();
    const closedRequests = requests;
    await page.waitForTimeout(1300);
    expect(requests).toBe(closedRequests);
    expect(failures).toEqual([]);
});


test("Topic pages search the backend, preserve unmeasured Hz and retire stale searches", async ({ page }) => {
    const requested: string[] = [];
    let releaseOld: (() => void) | undefined;
    const topic = (name: string) => ({
        name, schema: "1", type: "Frame", publisher_count: 0, publishers: [],
        status: "green", reason: "First sample", hz: null, lost: "0", oversized: "0", subscribers: 1,
    });
    await page.route("**/api/topics?*", async (route) => {
        const params = new URL(route.request().url()).searchParams;
        requested.push(params.toString());
        if (params.get("search") === "old") {
            await new Promise<void>((resolve) => { releaseOld = resolve; });
        }
        const search = params.get("search");
        const name = search ? `unloaded/${search}` : params.get("cursor") ? "late/topic" : "first/topic";
        const row = name === "late/topic" ? {
            ...topic(name), status: "idle", publisher_count: 1, active_publishers: 0, subscribers: 0,
            publishers: [{ id: "1", active: false, collisions: "0" }],
        } : topic(name);
        await route.fulfill({ json: { apiVersion: 4, topics: [row],
            next: search || params.get("cursor") ? "" : "page-two", complete: !!(search || params.get("cursor")) } });
    });
    await page.route("**/api/topics/diagnostics?*", (route) => {
        const name = new URL(route.request().url()).searchParams.get("topic")!;
        return route.fulfill({ json: { apiVersion: 4, state: "ready", topic: {
            ...topic(name), hz: null, status: "green", reason: "First sample", subscribers: 0,
            lost: "0", oversized: "0", publishers: [],
        } } });
    });
    await page.route("**/api/topics/preview?*", (route) => route.fulfill({
        json: { apiVersion: 4, state: "ready", publisher: "source", utc: "UTC", count: "1", text: "late preview" },
    }));
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
    await expect(page.locator("tbody")).toContainText("Measuring");
    const mode = page.getByRole("combobox", { name: "Topic visibility" });
    await expect(mode).toHaveValue("in_use");
    expect(requested[0]).toContain("visibility=in_use");
    await mode.selectOption("all");
    await expect.poll(() => requested.at(-1)).toContain("visibility=all");
    await page.getByRole("button", { name: "Next", exact: true }).click();
    await expect(page.locator("tbody")).toContainText("late/topic");
    await expect(page.locator("tbody .light")).toContainText("Idle");
    await expect(page.locator("tbody td").nth(3)).toHaveText("—");
    await page.getByRole("button", { name: "late/topic", exact: true }).click();
    await expect(page.locator(".payload")).toHaveText("late preview");
    await page.getByRole("button", { name: "Previous", exact: true }).click();
    await expect(page.locator("tbody")).toContainText("first/topic");
    await expect(page.locator(".details h2")).toHaveText("late/topic");
    await expect(page.locator(".reason")).toContainText("First sample");
    const filter = page.getByPlaceholder("Name contains (case-sensitive)");
    await filter.fill("old");
    await expect.poll(() => !!releaseOld).toBe(true);
    await filter.fill("new");
    await expect(page.locator("tbody")).toContainText("unloaded/new");
    releaseOld!();
    await expect(page.locator("tbody")).not.toContainText("unloaded/old");
    await page.getByPlaceholder("Any type (schema ID)").fill("123");
    await page.getByPlaceholder("Any type (schema ID)").press("Tab");
    await expect.poll(() => requested.some((value) => value.includes("schema=123"))).toBe(true);
    await page.screenshot({ path: path.join(build, "ui-topic-pages.png"), fullPage: true });
    await mode.selectOption("subscribed");
    await expect(page.locator(".details")).toBeHidden();
    await expect.poll(() => requested.at(-1)).toContain("visibility=subscribed");
    expect(new URLSearchParams(requested.at(-1)).get("cursor")).toBe("");
    await page.getByRole("button", { name: "Close Topic Monitor", exact: true }).click();
    await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
    await expect(mode).toHaveValue("subscribed");
});

test("Graph switches visibility without mixing pages or dropping isolated Modules", async ({ page }) => {
    const ok = {
        degraded: false, targetMid: "0", failures: "0", reopenAttempts: "0", recoveries: "0",
        firstFailure: "0", lastError: "",
    };
    const modules = ["cameraFront", "detector", "recorder", "cameraRear", "preview", "systemMonitor"].map((name, index) => ({
        mid: String(index + 1), name, type: "Example", state: 2, ready: true,
        health: "healthy", current: true, reason: null, changedAgoMs: "0",
        notifications: { observed: true, receiver: ok, localSender: ok, publisherRoutes: ok },
    }));
    const pairs = [
        ["camera/front/image", "1", "2"],
        ["camera/front/info", "1", "3"],
        ["camera/rear/image", "4", "5"],
        ["camera/rear/info", "4", "3"],
    ];
    let finishOld: (() => void) | undefined;
    let handoffAttempts = 0;
    let delay = true;
    await page.route("**/api/graph?*", async route => {
        const query = new URL(route.request().url()).searchParams;
        const mode = query.get("visibility");
        const kind = query.get("kind");
        expect(query.get("cursor")).toBe("");
        if (mode === "subscribed" && kind === "modules") {
            handoffAttempts += 1;
            if (handoffAttempts === 1) {
                return route.fulfill({ status: 429, body: "Previous page still running" });
            }
        }
        const rows = pairs.flatMap(([topic, source, sink], i) => [
            { mid: source, id: String(2 * i + 1), topic, role: "publish", schema: "42" },
            { mid: sink, id: String(2 * i + 2), topic, role: "subscribe", schema: "42" },
        ]);
        if (mode === "all" || mode === "subscribed") {
            rows.push({ mid: "2", id: "9", topic: "calibration/camera/front/14351", role: "subscribe", schema: "42" });
        }
        if (mode === "all") {
            rows.push({ mid: "1", id: "10", topic: "debug/unused", role: "publish", schema: "42" });
            if (delay && kind === "connections") {
                delay = false;
                await new Promise<void>(resolve => { finishOld = resolve; });
            }
        }
        await route.fulfill({ json: { apiVersion: 6, kind, next: "", complete: true, atomicSnapshot: false,
            capturedAt: 1793836800000, modules: kind === "modules" ? modules : [],
            connections: kind === "connections" ? rows : [],
        } });
    });
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
    const mode = page.getByRole("combobox", { name: "Topic visibility" });
    await expect(mode).toHaveValue("in_use");
    await expect(page.locator(".topic-node")).toHaveCount(4);
    await expect(page.getByText("systemMonitor", { exact: true })).toBeVisible();
    for (const colorScheme of ["light", "dark"] as const) {
        await page.emulateMedia({ colorScheme });
        await page.screenshot({ path: path.join(build, `ui-graph-${colorScheme}.png`) });
    }
    await mode.selectOption("all");
    await expect.poll(() => Boolean(finishOld)).toBe(true);
    await mode.selectOption("subscribed");
    await expect(page.locator(".topic-node")).toHaveCount(5);
    expect(handoffAttempts).toBe(2);
    await expect(page.locator(".topic-path strong")).toHaveText("14351");
    finishOld!();
    await expect(page.locator(".topic-node").filter({ hasText: "unused" })).toHaveCount(0);
    await mode.selectOption("all");
    await expect(page.locator(".topic-node")).toHaveCount(6);
    await page.getByRole("button", { name: "Close Module Graph", exact: true }).click();
    await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
    await expect(mode).toHaveValue("all");
    await expect(page.locator(".topic-node")).toHaveCount(6);
});

test("Graph loads once after a hidden mount and resets detail pagination on refresh", async ({ page }) => {
    let releaseStyles: (() => void) | undefined;
    let releasePage: (() => void) | undefined;
    let requests = 0;
    let reduced = false;
    await page.route("**/plugins/vinc.graph/*/style.css", async route => {
        await new Promise<void>(resolve => { releaseStyles = resolve; });
        await route.continue();
    });
    await page.route("**/api/graph?*", async route => {
        requests += 1;
        const query = new URL(route.request().url()).searchParams;
        const kind = query.get("kind");
        const tail = Boolean(query.get("cursor"));
        const next = kind === "connections" && !tail && !reduced ? "more" : "";
        if (tail) {
            await new Promise<void>(resolve => { releasePage = resolve; });
        }
        const rows = Array.from({ length: next ? 32 : 1 }, (_, i) => {
            const id = String(tail ? 33 : i + 1);
            return { mid: "1", id, schema: "1", role: "publish", topic: `image/${id}` };
        });
        await route.fulfill({ json: { apiVersion: 6, kind, next, complete: !next,
            atomicSnapshot: false, capturedAt: 1793836800000, modules: [],
            connections: kind === "connections" ? rows : [],
        } });
    });
    await page.goto(url);
    await page.evaluate(() => localStorage.setItem("vinc.graph.visibility", "all"));
    await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
    await expect.poll(() => Boolean(releaseStyles)).toBe(true);
    await page.locator(".open-panel").filter({ hasText: "Example panel" }).click();
    await expect(page.locator(".count")).toBeVisible();
    releaseStyles!();
    await expect(page.locator(".graph-panel")).toBeAttached();
    expect(requests).toBe(0);
    const graphTab = page.getByRole("tab", { name: "Module Graph" });
    await graphTab.click();
    await expect.poll(() => Boolean(releasePage)).toBe(true);
    await page.locator(".module-node").click();
    const details = page.locator(".graph-details");
    await expect(details.locator("li")).toHaveCount(32);
    releasePage!();
    await expect(details).toContainText("Registrations (33)");
    await details.getByRole("button", { name: "Next" }).click();
    await expect(details.locator("li")).toContainText("image/33");
    await page.getByRole("tab", { name: /Example/ }).click();
    await graphTab.click();
    reduced = true;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(details).toContainText("Registrations (1)");
    await expect(details.locator("li")).toContainText("image/1");
    await expect(details.locator(".pages")).toHaveCount(0);
    expect(requests).toBe(5);
});

test("Graph traverses beyond the former Topic ceiling and marks a partial failure", async ({ page }) => {
    test.setTimeout(60000);
    let fail = false;
    let requests = 0;
    await page.route("**/api/graph?*", (route) => {
        requests += 1;
        const params = new URL(route.request().url()).searchParams;
        const kind = params.get("kind");
        const offset = Number(params.get("cursor") || 0);
        if (fail && offset >= 32) {
            return route.fulfill({ status: 503, body: "Controlled page failure" });
        }
        const count = kind === "connections" ? Math.min(32, 1025 - offset) : 0;
        const next = count && offset + count < 1025 ? String(offset + count) : "";
        return route.fulfill({ json: { apiVersion: 6, kind, next, complete: !next,
            atomicSnapshot: false, capturedAt: 1793836800000, modules: [],
            connections: Array.from({ length: count }, (_, index) => ({
                mid: "1", id: String(offset + index + 1), schema: "1", role: "publish", topic: `topic/${offset + index}`,
            })),
        } });
    });
    await page.goto(url);
    await page.evaluate(() => localStorage.setItem("vinc.graph.visibility", "all"));
    await page.locator(".open-panel").filter({ hasText: "Module Graph" }).click();
    await expect(page.locator(".graph-note").first()).toContainText("Complete", { timeout: 45000 });
    await expect(page.locator(".graph-note").first()).toContainText("1026 nodes");
    expect(requests).toBe(34);
    const pane = page.locator(".vue-flow__transformationpane");
    const zoom = () => pane.evaluate(node => new DOMMatrix(getComputedStyle(node).transform).a);
    expect(await zoom()).toBeGreaterThanOrEqual(0.9);
    expect(await page.locator(".vue-flow__node").count()).toBeLessThan(180);
    const search = page.getByPlaceholder("Module, MID or Topic");
    await search.fill("topic/1024");
    await search.press("Enter");
    const lastNode = page.locator(".vue-flow__node").filter({ hasText: "topic/1024" });
    await expect(lastNode).toBeInViewport();
    const point = (await lastNode.boundingBox())!;
    await page.mouse.move(point.x + 20, point.y + 20);
    await page.mouse.down();
    await page.mouse.move(point.x + 65, point.y + 40, { steps: 6 });
    await page.mouse.up();
    const moved = await lastNode.getAttribute("style");
    await search.fill("topic/0");
    await search.press("Enter");
    await expect(lastNode).toHaveCount(0);
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect.poll(() => requests).toBe(68);
    await expect(page.locator(".graph-note")).toContainText("Complete");
    await search.fill("topic/1024");
    await search.press("Enter");
    await expect(lastNode).toBeInViewport();
    expect((await lastNode.getAttribute("style"))?.match(/transform: [^;]+/)?.[0]).toBe(moved?.match(/transform: [^;]+/)?.[0]);
    await page.getByRole("button", { name: "Fit view", exact: true }).click();
    await expect(page.locator(".overview")).toBeVisible();
    await page.getByRole("button", { name: "Reset zoom to 100%" }).click();
    await expect.poll(zoom).toBeCloseTo(1);
    fail = true;
    await page.getByRole("button", { name: "Refresh", exact: true }).click();
    await expect(page.locator(".graph-error")).toContainText("Controlled page failure");
    await expect(page.locator(".graph-note").first()).toContainText("Incomplete");
    await expect(page.locator(".graph-note").first()).toContainText("33 nodes");
    await page.screenshot({ path: path.join(build, "ui-graph-partial.png"), fullPage: true });
});

test("Dedicated Topics expose direction and counters without requesting a preview", async ({ page }) => {
    const key = "!/camera/viewer/image";
    const row = {
        name: key, schema: "1", type: "Frame", publisher_count: 1,
        hz: null, status: "yellow", reason: "Recent collision", subscribers: 1, lost: "0", oversized: "0",
        publishers: [{ id: "1", name: "camera", collisions: "24", reader_timeouts: "23" }],
    };
    let previewRequests = 0;
    await page.route("**/api/topics?*", (route) =>
        route.fulfill({ json: { apiVersion: 4, topics: [row], next: "", complete: true } }));
    await page.route("**/api/topics/diagnostics?*", (route) => {
        expect(new URL(route.request().url()).searchParams.get("topic")).toBe(key);
        return route.fulfill({ json: { apiVersion: 4, state: "ready", topic: row } });
    });
    await page.route("**/api/topics/preview?*", (route) => {
        previewRequests += 1;
        return route.fulfill({ status: 400 });
    });
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
    await page.getByRole("button", { name: "camera → viewer · image" }).click();
    await expect(page.locator(".publishers")).toContainText("collisions 24 · reader timeouts 23");
    await expect(page.locator(".preview-status")).toContainText("diagnostics only");
    await expect(page.locator(".topics-panel .pause")).toBeHidden();
    expect(previewRequests).toBe(0);
});

test("A full Topic page needs no exact reads until selection and never invents counters", async ({ page }) => {
    const selected = "pending/frame/15";
    const reads: string[] = [];
    let pageReads = 0;
    let incomplete = false;
    const topics = Array.from({ length: 16 }, (_, index) => ({
        name: `pending/frame/${index}`, schema: "1", type: "Frame", publisher_count: 2,
        hz: null, status: "yellow", reason: "Recent loss", subscribers: 1, lost: "1", oversized: "0",
        publishers: [{ id: "1", collisions: "18446744073709551615" }, { id: "2", collisions: "2" }],
    }));
    let resume!: () => void;
    const diagnostics = new Promise<void>((resolve) => {
        resume = resolve;
    });
    await page.route("**/api/topics?*", (route) => {
        pageReads += 1;
        const rows = incomplete ? [{ ...topics[0], publishers: undefined }] : topics;
        return route.fulfill({ json: { apiVersion: 4, topics: rows, next: "", complete: true } });
    });
    await page.route("**/api/topics/diagnostics?*", async (route) => {
        const name = new URL(route.request().url()).searchParams.get("topic")!;
        reads.push(name);
        await diagnostics;
        await route.fulfill({ json: { apiVersion: 4, state: "ready", topic: {
            name, schema: "1", hz: null, status: "green", reason: "First sample", subscribers: 0,
            lost: "0", oversized: "0", publishers: [],
        } } });
    });
    await page.route("**/api/topics/preview?*", (route) =>
        route.fulfill({ json: { apiVersion: 4, state: "empty" } }));
    await page.goto(url);
    await page.locator(".open-panel").filter({ hasText: "Topic Monitor" }).click();
    const row = page.locator("tbody tr").filter({ hasText: selected });
    const collisions = row.locator("td").nth(5);
    try {
        await expect(page.locator("tbody tr")).toHaveCount(16);
        await expect(collisions).toHaveText("18446744073709551617");
        await expect.poll(() => pageReads).toBeGreaterThan(1);
        expect(reads).toEqual([]);
        await row.getByRole("button", { name: selected }).click();
        await expect.poll(() => reads.length).toBe(1);
        expect(reads).toEqual([selected]);
        await expect(page.locator(".reason")).toHaveText("Waiting for diagnostics");
        await expect(page.locator(".publishers")).toHaveText("");
    } finally {
        resume();
    }
    await expect(page.locator(".reason")).toContainText("First sample");
    await expect(collisions).toHaveText("18446744073709551617");
    incomplete = true;
    await expect(page.locator(".topics-panel .connection")).toContainText("Invalid Topic page");
    await expect(row).toHaveAttribute("data-status", "gray");
    await expect(collisions).toHaveText("—");
    incomplete = false;
    await expect(row).toHaveAttribute("data-status", "yellow");
    await expect(collisions).toHaveText("18446744073709551617");
    expect(reads.every((name) => name === selected)).toBeTruthy();
});
