// Controlled boundary tests, not a browser/visual acceptance test. Execute the
// real panel and Graph validator with deterministic HTTP completion ordering.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { createRequire } from "node:module";
import { fileURLToPath, pathToFileURL } from "node:url";

const directory = path.dirname(fileURLToPath(import.meta.url));
const plugins = path.resolve(directory, "../../web/plugins");
const require = createRequire(import.meta.url);
const typescript = require(path.resolve(process.argv[2]));
let failed = 0;
let total = 0;

async function test(name, action) {
    total += 1;
    try {
        await action();
        console.log(`PASS: ${name}`);
    } catch (error) {
        failed += 1;
        console.log(`FAIL: ${name}: ${error.message}`);
    }
}

class Element {
    children = [];
    selectors = new Map();
    listeners = new Map();
    dataset = {};
    classList = { toggle() {} };
    value = "";
    textContent = "";
    append(element) {
        this.children.push(element);
    }
    replaceChildren() {
        this.children = [];
    }
    querySelector(selector) {
        if (!this.selectors.has(selector)) {
            this.selectors.set(selector, new Element());
        }
        return this.selectors.get(selector);
    }
    addEventListener(event, callback) {
        this.listeners.set(event, callback);
    }
    removeEventListener(event) {
        this.listeners.delete(event);
    }
    remove() {}
}

async function panelFixture() {
    const requests = [];
    const timers = new Map();
    let timerId = 0;
    const context = vm.createContext({
        URL, URLSearchParams, AbortController, AbortSignal,
        document: { createElement: () => new Element() },
        setTimeout(callback) {
            timerId += 1;
            timers.set(timerId, callback);
            return timerId;
        },
        clearTimeout(id) {
            timers.delete(id);
        },
    });
    const api = new vm.SyntheticModule(["read"], function () {
        this.setExport("read", (url, signal) => new Promise((resolve) => {
            // Deliberately resolve even after abort to exercise generation guards.
            requests.push({ url, signal, resolve });
        }));
    }, { context });
    const source = path.join(plugins, "topics/index.js");
    const module = new vm.SourceTextModule(fs.readFileSync(source, "utf8"), {
        context,
        initializeImportMeta(meta) {
            meta.url = pathToFileURL(source).href;
        },
    });
    await module.link(() => api);
    await module.evaluate();
    const container = new Element();
    const lifetime = new AbortController();
    const panel = module.namespace.createPanel("topics", container, {
        signal: lifetime.signal, onDispose() {},
    });
    return { panel, root: container.children[1], requests, timers };
}

const settle = async () => {
    // Promise continuations only; no wall-clock sleeps or real polling timer.
    await Promise.resolve();
    await Promise.resolve();
};
const sample = (name) => ({
    apiVersion: 4, next: "", complete: true,
    topics: [{ name, type: "Unknown type", hz: null, status: "green", reason: "fixture",
        schema: "1", lost: "0", oversized: "0", subscribers: 1, publisher_count: 0, publishers: [] }],
});

await test("browser.topic_mailbox", async () => {
    const requests = [];
    let finishList;
    const context = vm.createContext({
        AbortSignal,
        async fetch(url) {
            if (url === "/api/session") {
                return { ok: true, json: async () => ({ token: "ab".repeat(16) }) };
            }

            requests.push(url);
            if (url === "/api/topics") {
                return new Promise((resolve) => {
                    finishList = resolve;
                });
            }

            return { ok: true, json: async () => ({ state: "ready" }) };
        },
    });
    const source = path.join(plugins, "topics/api.js");
    const api = new vm.SourceTextModule(fs.readFileSync(source, "utf8"), { context });
    await api.link(() => assert.fail("unexpected API dependency"));
    await api.evaluate();

    const { read } = api.namespace;
    const live = new AbortController();
    const stale = new AbortController();
    const list = read("/api/topics", live.signal);
    const skipped = read("/api/topics/diagnostics", stale.signal);
    const preview = read("/api/topics/preview", live.signal);
    await new Promise(setImmediate);
    assert.deepEqual(requests, ["/api/topics"]);

    // A cancelled waiter and a failed list must both release the next request.
    stale.abort();
    finishList({ ok: false, status: 503 });
    await assert.rejects(list, /503/);
    await assert.rejects(skipped, { name: "AbortError" });
    assert.equal((await preview).state, "ready");
    assert.deepEqual(requests, ["/api/topics", "/api/topics/preview"]);
});

await test("browser.cancelled_query_handoff", async () => {
    const paths = [];
    const context = vm.createContext({
        AbortSignal,
        setTimeout: (resume) => queueMicrotask(resume),
        async fetch(url, options) {
            if (url === "/api/session") {
                return { ok: true, json: async () => ({ token: "ab".repeat(16) }) };
            }

            paths.push(url);
            if (url === "/old") {
                return new Promise((resolve, reject) => {
                    options.signal.addEventListener("abort", () => reject(options.signal.reason));
                });
            }

            return { ok: false, status: 429 };
        },
    });
    const source = path.join(plugins, "topics/api.js");
    const api = new vm.SourceTextModule(fs.readFileSync(source, "utf8"), { context });
    await api.link(() => assert.fail("unexpected API dependency"));
    await api.evaluate();

    const { read } = api.namespace;
    const old = new AbortController();
    const current = new AbortController();
    const first = read("/old", old.signal);
    await new Promise(setImmediate);
    assert.deepEqual(paths, ["/old"]);
    old.abort();
    await assert.rejects(first, { name: "AbortError" });
    await assert.rejects(read("/new", current.signal), /429/);
    await assert.rejects(read("/busy", current.signal), /429/);
    assert.deepEqual(paths, ["/old", "/new", "/new", "/busy"]);
});

await test("browser.stale_reply", async () => {
    const fixture = await panelFixture();
    fixture.panel.setVisible(true);
    fixture.panel.setVisible(false);
    assert.equal(fixture.requests[0].signal.aborted, true);
    fixture.panel.setVisible(true);
    fixture.requests[1].resolve(sample("new/topic"));
    await settle();
    fixture.requests[0].resolve(sample("stale/topic"));
    await settle();
    const rows = fixture.root.querySelector("tbody").children;
    assert.equal(rows[0].children[1].children[0].textContent, "new/topic");
    fixture.panel.dispose();
    assert.equal(fixture.timers.size, 0);
});

await test("browser.detail_selection", async () => {
    const { panel, requests, root, timers } = await panelFixture();
    try {
        panel.setVisible(true);
        const first = sample("first");
        first.topics.push(sample("second").topics[0]);
        requests[0].resolve(first);
        await settle();
        assert.equal(requests.length, 1);
        const select = (index) => {
            const row = root.querySelector("tbody").children[index];
            row.children[1].children[0].listeners.get("click")();
        };
        select(0);
        select(1);
        select(0);
        const details = requests.filter(({ url }) => url.startsWith("/api/topics/diagnostics?"));
        assert.equal(details.length, 3);
        assert.ok(details[0].signal.aborted && details[1].signal.aborted);
        const reply = (name, reason) => ({
            apiVersion: 4, state: "ready", topic: { ...sample(name).topics[0], reason },
        });
        details[2].resolve(reply("first", "new result"));
        await settle();
        details[1].resolve(reply("second", "different topic"));
        details[0].resolve(reply("first", "obsolete result"));
        await settle();
        assert.match(root.querySelector(".reason").textContent, /^new result/);
        const filter = root.querySelector('input[type="search"]');
        filter.value = "second";
        filter.listeners.get("input")();
        assert.equal(root.querySelector(".connection").textContent, "Loading");
        assert.equal(root.querySelector(".reason").textContent, "Waiting for diagnostics");
        const next = requests.findLast(({ url }) => url.startsWith("/api/topics?"));
        next.resolve(sample("second"));
        await settle();
        assert.match(requests.at(-1).url, /diagnostics.*topic=first/);
        select(0);
        const last = requests.findLast(({ url }) => url.startsWith("/api/topics/diagnostics?"));
        panel.setVisible(false);
        assert.equal(last.signal.aborted, true);
        last.resolve(reply("second", "hidden result"));
        await settle();
        assert.doesNotMatch(root.querySelector(".reason").textContent, /hidden result/);
        assert.equal(timers.size, 0);
    } finally {
        panel.dispose();
    }
});

await test("browser.dedicated_metadata", async () => {
    const { panel, requests, root } = await panelFixture();
    try {
        const key = "!/camera/viewer/image";
        panel.setVisible(true);
        requests[0].resolve(sample(key));
        await settle();
        const button = root.querySelector("tbody").children[0].children[1].children[0];
        assert.equal(button.textContent, "camera → viewer · image");
        button.listeners.get("click")();
        const details = requests.find(({ url }) => url.startsWith("/api/topics/diagnostics?"));
        assert.equal(new URL(details.url, "http://localhost").searchParams.get("topic"), key);
        details.resolve({
            apiVersion: 4, state: "ready", topic: { ...sample(key).topics[0],
                publishers: [{ collisions: "24", reader_timeouts: "23" }] },
        });
        await settle();
        assert.match(root.querySelector(".publishers").textContent, /collisions 24 · reader timeouts 23/);
        assert.equal(root.querySelector(".pause").hidden, true);
        panel.setVisible(false);
        panel.setVisible(true);
        await settle();
        assert.equal(requests.some(({ url }) => url.startsWith("/api/topics/preview")), false);
    } finally {
        panel.dispose();
    }
});

await test("browser.backend_search", async () => {
    const fixture = await panelFixture();
    try {
        fixture.panel.setVisible(true);
        fixture.requests[0].resolve(sample("loaded/topic"));
        await settle();
        const filter = fixture.root.querySelector('input[type="search"]');
        filter.value = "unloaded/topic";
        filter.listeners.get("input")();
        // Also allow a debounced search or scheduled refresh to issue its query.
        const callbacks = [...fixture.timers.values()];
        fixture.timers.clear();
        for (const callback of callbacks) {
            callback();
        }
        await settle();
        const queried = fixture.requests.some(({ url }) =>
            decodeURIComponent(url).includes("unloaded/topic"));
        assert.equal(queried, true, "search must reach registry beyond the loaded page");
    } finally {
        fixture.panel.dispose();
    }
});

const graphSource = fs.readFileSync(path.join(plugins, "graph/model.ts"), "utf8");
const javascript = typescript.transpileModule(graphSource, {
    compilerOptions: { target: typescript.ScriptTarget.ES2022, module: typescript.ModuleKind.ES2022 },
}).outputText;
const graphContext = vm.createContext({ TextEncoder });
const vueFlow = new vm.SyntheticModule(["Position"], function () {
    this.setExport("Position", { Left: "left", Right: "right" });
}, { context: graphContext });
const graph = new vm.SourceTextModule(javascript, { context: graphContext });
await graph.link(() => vueFlow);
await graph.evaluate();
function graphData(count) {
    return { apiVersion: 6, kind: "connections", next: "", complete: true, atomicSnapshot: false, capturedAt: 0, modules: [],
        connections: Array.from({ length: count }, (_, index) => ({
            mid: "1", id: String(index + 1), schema: "1", role: "publish", topic: `topic/${index}`,
        })) };
}
await test("browser.graph_control", () => {
    assert.equal(graph.namespace.validate(graphData(2)).connections.length, 2);
    assert.throws(() => graph.namespace.validate({ ...graphData(0), apiVersion: 4 }), /Invalid graph response/);
});
await test("browser.module_health", () => {
    const path = { degraded: false, targetMid: "0", failures: "0", reopenAttempts: "0",
        recoveries: "0", firstFailure: "0", lastError: "" };
    const notifications = { observed: true, receiver: path, localSender: path, publisherRoutes: path };
    const reported = { mid: "1", name: "camera", type: "Camera", state: 2, ready: true, notifications,
        health: "unknown", reason: null, changedAgoMs: "0", current: true };
    const modulePage = (fields) => graph.namespace.validate({
        ...graphData(0), kind: "modules", modules: [{ ...reported, ...fields }],
    }).modules[0];
    const reason = "🌐".repeat(64);
    assert.equal(modulePage({ reason, changedAgoMs: "18446744073709551615" }).reason, reason);
    assert.equal(graph.namespace.healthLabel(modulePage({})), "Unknown");
    assert.equal(graph.namespace.healthLabel(modulePage({ changedAgoMs: null, current: false })), "Unknown · No report available");
    for (const invalid of [
        { health: "green" }, { health: undefined }, { reason: "" }, { reason: "a\0b" },
        { reason: reason + "x" }, { reason: "\ud800" }, { changedAgoMs: "18446744073709551616" },
        { changedAgoMs: 1 }, { changedAgoMs: "01" }, { changedAgoMs: "-1" }, { changedAgoMs: null },
        { current: false }, { state: 5, ready: false }, { ready: false }, { current: undefined },
        { changedAgoMs: null, current: false, reason: "stale" },
        { changedAgoMs: null, current: false, health: "healthy" },
    ]) {
        assert.throws(() => modulePage(invalid), /Invalid Module health/);
    }
});
await test("browser.graph_topics", () => {
    const input = graphData(1025);
    const result = new graph.namespace.GraphModel();
    for (let offset = 0; offset < input.connections.length; offset += 32) {
        const page = { ...input, connections: input.connections.slice(offset, offset + 32) };
        graph.namespace.appendPage(graph.namespace.validate(page), result);
    }
    assert.equal(result.nodes.size, 1026);
    assert.equal(result.edges.size, 1025);
});
await test("browser.graph_dedicated", () => {
    const input = graphData(1);
    const sender = "a".repeat(128);
    const recipient = "b".repeat(128);
    const name = "c".repeat(256);
    input.connections[0].topic = "!/" + sender + "/" + recipient + "/" + name;
    const model = new graph.namespace.GraphModel();
    graph.namespace.appendPage(graph.namespace.validate(input), model);
    const nodes = [...model.nodes.values()];
    assert.ok(nodes.some((node) => node.label === sender + " → " + recipient + " · " + name));
    input.connections[0].topic += "x";
    assert.throws(() => graph.namespace.validate(input), /Invalid Topic connection/);
    input.connections[0].topic = "!camera/image";
    assert.throws(() => graph.namespace.validate(input), /Invalid Topic connection/);
});
await test("browser.graph_malformed", () => {
    const input = graphData(1);
    input.connections[0].topic = "invalid.topic";
    assert.throws(() => graph.namespace.validate(input), /Invalid Topic connection/);
    assert.throws(() => graph.namespace.validate({ ...graphData(0), complete: false, next: "loop" }), /Invalid graph response/);
    assert.throws(() => graph.namespace.validate({ ...graphData(1), kind: "modules" }), /Invalid graph response/);
});
console.log(`Browser boundary cases: ${total - failed} passed, ${failed} failed`);
process.exitCode = failed ? 1 : 0;
