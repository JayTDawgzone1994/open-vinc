import { read } from "./api.js";

// Standalone official plugin: owns its DOM and polling, with no workspace/Vue internals.
// Retry defaults before the first snapshot. Successful samples supply config.hpp policy.
const retryIntervalMs = 1000;
const visibilityKey = "vinc.topics.visibility";
const apiVersion = 4;
const waitingForDiagnostics = "Waiting for diagnostics";
const labels = { green: "Healthy", yellow: "Warning", red: "Problem", idle: "Idle", gray: "Unknown" };

function topicLabel(name) {
    return name.replace(/^!\/([^/]+)\/([^/]+)\//, "$1 → $2 · ");
}

function rateLabel(sample, unit = "") {
    if (sample.status === "idle" || sample.active === false) {
        return "—";
    }

    return sample.hz == null ? "Measuring" : sample.hz.toFixed(2) + unit;
}

function cell(row, text) {
    const element = document.createElement("td");
    element.textContent = text;
    row.append(element);
    return element;
}

function duration(value) {
    return `${(Number(value) / 1e6).toFixed(3)} ms`;
}

function isSummary(topic) {
    return typeof topic?.name === "string" && topic.name.length > 0 &&
        Object.hasOwn(labels, topic.status) && typeof topic.reason === "string" &&
        (topic.hz === null || (Number.isFinite(topic.hz) && topic.hz >= 0)) &&
        Number.isSafeInteger(topic.subscribers) && topic.subscribers >= 0 &&
        typeof topic.lost === "string" && /^\d+$/.test(topic.lost) &&
        Array.isArray(topic.publishers) && topic.publisher_count === topic.publishers.length &&
        topic.publishers.every((item) => typeof item?.collisions === "string" && /^\d+$/.test(item.collisions));
}

export function createPanel(panelType, container, context) {
    if (panelType !== "topics") {
        throw new Error("Unknown Topic Monitor panel type");
    }
    const style = document.createElement("link");
    style.rel = "stylesheet";
    style.href = new URL("style.css", import.meta.url).href;
    container.append(style);
    const root = document.createElement("section");
    root.className = "topics-panel";
    root.innerHTML = `
        <header><span class="eyebrow">OFFICIAL · READ ONLY</span><h1>Topic Monitor</h1>
        <p>Publication rate, reader contention and the latest message.</p></header>
        <div class="toolbar"><label>Show <select class="visibility-filter" aria-label="Topic visibility">
        <option value="in_use">In Use</option><option value="subscribed">Subscribed</option><option value="all">All</option>
        </select></label><label>Topic name <input type="search" placeholder="Name contains (case-sensitive)"></label>
        <label>Schema <input class="schema-filter" inputmode="numeric" placeholder="Any type (schema ID)"></label>
        <button class="previous" disabled>Previous</button><button class="next" disabled>Next</button>
        <output role="status" class="connection">Connecting</output></div>
        <p class="sampling rate-policy">Idle publishers have no allocated ring.</p>
        <div class="table-wrap"><table><thead><tr><th>Status</th><th>Topic</th><th>Type</th><th>Hz</th><th>Pub / Sub</th><th>Collisions*</th><th>Lost</th></tr></thead><tbody></tbody></table></div>
        <p class="empty">Waiting for the first diagnostic sample…</p>
        <p class="legend"><span>● Green: no recent issue observed</span><span>● Yellow: contention / loss; recovering</span><span class="red-policy">● Red: prolonged current wait or read error</span><span>● Idle: no ring allocated</span><span>● Unknown: monitoring unavailable</span></p>
        <p class="sampling">* Collisions cover active publisher instances. Lost counts reader misses, not unique publications. Opening a preview adds a reader.</p>
        <section class="details" hidden><div class="detail-heading"><h2></h2><button type="button" class="pause">Pause preview</button></div>
        <p class="reason"></p><pre class="publishers"></pre>
        <h3>Latest message</h3><p class="preview-status">Waiting for a message</p><pre class="payload"></pre>
        <p class="sampling preview-policy">Bounded preview. Escaped string bytes are not guessed as an encoding. This is a sample, not a message history.</p></section>`;
    container.append(root);

    const body = root.querySelector("tbody");
    const visibility = root.querySelector(".visibility-filter");
    visibility.value = "in_use";
    try {
        const saved = localStorage.getItem(visibilityKey);
        if (saved === "subscribed" || saved === "all") {
            visibility.value = saved;
        }
    } catch {
        // A browser may deny storage. The panel still works for this session.
    }
    const filter = root.querySelector('input[type="search"]');
    const schemaFilter = root.querySelector('.schema-filter');
    const previousButton = root.querySelector('.previous');
    const nextButton = root.querySelector('.next');
    const connection = root.querySelector(".connection");
    const details = root.querySelector(".details");
    const previewStatus = root.querySelector(".preview-status");
    const payload = root.querySelector(".payload");
    const pauseButton = root.querySelector(".pause");
    let topics = [];
    let cursor = "";
    let nextCursor = "";
    let previousCursors = [];
    // Only a missing diagnostic confirms removal. Absence from a page says nothing.
    let selectedDetails;
    let detailRequest;
    let detailError;
    let complete = false;
    let selected = "";
    let paused = false;
    let visible = false;
    let disposed = false;
    let connected = false;
    let pageFailed = false;
    let sampleTimer;
    let previewTimer;
    let sampleRequest;
    let previewRequest;
    let selectionVersion = 0;
    let sampleVersion = 0;
    let sampleIntervalMs = retryIntervalMs;
    let previewIntervalMs = 500; // Retry default until the first page supplies policy.

    function renderDetails() {
        // Summary publishers only carry IDs and counters. Never render them
        // as a full record, even while details are still on their way.
        const topic = selectedDetails;
        details.hidden = !selected;
        root.querySelector("h2").textContent = topicLabel(selected);
        if (!topic?.status) {
            let reason = waitingForDiagnostics;
            if (pageFailed) {
                reason = "Monitoring unavailable";
            } else if (detailError) {
                reason = detailError;
            } else if (selectedDetails === null) {
                reason = "Topic is no longer registered";
            }
            root.querySelector(".reason").textContent = reason;
            root.querySelector(".publishers").textContent = "";
            return;
        }

        const reason = connected ? topic.reason : "Monitoring unavailable — last sample is stale";
        root.querySelector(".reason").textContent = `${reason} · schema ${topic.schema} · lost ${topic.lost} · oversized ${topic.oversized}`;
        root.querySelector(".publishers").textContent = (topic.publishers ?? []).map((publisher) =>
            `${publisher.name} · MID ${publisher.mid} · Publisher ${publisher.id}\n` +
            `  ${publisher.active === false ? "Idle" : rateLabel(publisher, " Hz")} · published ${publisher.published}\n` +
            `  ${publisher.slots} slots (requested ${publisher.requested_slots}) · ${publisher.message_bytes} bytes/message\n` +
            `  collisions ${publisher.collisions} · reader timeouts ${publisher.reader_timeouts ?? "—"} · current ${duration(publisher.current_wait_ns)}\n` +
            `  total wait ${duration(publisher.wait_ns)} · longest ${duration(publisher.longest_wait_ns)}`,
        ).join("\n\n") || "No active publisher";
    }

    function render() {
        body.replaceChildren();
        const shown = topics;
        for (const topic of shown) {
            const row = document.createElement("tr");
            const status = connected ? (topic.status ?? "gray") : "gray";
            row.dataset.status = status;
            row.classList.toggle("selected", topic.name === selected);
            const state = cell(row, "");
            const light = document.createElement("span");
            light.className = "light";
            light.textContent = `● ${labels[status] ?? labels.gray}`;
            light.title = connected ? (topic.reason ?? waitingForDiagnostics) : "Monitoring unavailable";
            state.append(light);
            const name = cell(row, "");
            const button = document.createElement("button");
            button.type = "button";
            button.textContent = topicLabel(topic.name);
            button.addEventListener("click", () => select(topic.name));
            name.append(button);
            const typeCell = cell(row, "");
            const typeButton = document.createElement("button");
            typeButton.textContent = topic.type;
            typeButton.title = `Filter schema ${topic.schema}`;
            typeButton.addEventListener("click", () => {
                schemaFilter.value = topic.schema;
                onFilter();
            });
            typeCell.append(typeButton);
            cell(row, connected ? rateLabel(topic) : "—");
            const count = cell(row, connected ? `${topic.publisher_count} / ${topic.subscribers}` : "—");
            if (connected && topic.active_publishers != null) {
                count.title = `${topic.active_publishers} active of ${topic.publisher_count} registered publishers`;
            }
            const collisions = topic.publishers.reduce((total, publisher) => total + BigInt(publisher.collisions), 0n);
            cell(row, connected ? collisions.toString() : "—");
            cell(row, connected ? topic.lost : "—");
            body.append(row);
        }
        const empty = root.querySelector(".empty");
        empty.hidden = shown.length !== 0;
        empty.textContent = "Waiting for diagnostics";
        if (pageFailed) {
            empty.textContent = "Monitoring unavailable";
        } else if (connected) {
            empty.textContent = complete ? "No topics on this page" : "Search continues — choose Next to scan the next page";
            if (complete && !cursor && !filter.value && !schemaFilter.value && visibility.value === "in_use") {
                empty.textContent = "No topics with both a publisher and a subscriber. Choose All to see every topic.";
            }
        }
        renderDetails();
    }

    function clearDetails() {
        detailRequest?.abort();
        detailRequest = undefined;
        detailError = undefined;
        selectedDetails = undefined;
    }

    function select(name) {
        clearDetails();
        selected = name;
        selectionVersion += 1;
        previewRequest?.abort();
        clearTimeout(previewTimer);
        payload.textContent = "";
        previewStatus.textContent = paused ? "Preview paused" : "Loading latest message…";
        const dedicated = name.startsWith("!");
        pauseButton.hidden = dedicated;
        root.querySelector(".preview-policy").hidden = dedicated;
        if (dedicated) {
            previewStatus.textContent = "Dedicated Topic · diagnostics only";
        }
        render();
        void refreshDetails();
        if (!dedicated && !paused) {
            void refreshPreview();
        }
    }

    async function refreshDetails() {
        if (!visible || disposed || !selected || detailRequest) {
            return;
        }

        // The selection can outlive its page. Request identity also covers
        // selecting A again while the previous A request is still resolving.
        const request = new AbortController();
        detailRequest = request;
        const name = selected;
        try {
            const signal = AbortSignal.any([context.signal, request.signal]);
            const data = await read(`/api/topics/diagnostics?api=${apiVersion}&topic=${encodeURIComponent(name)}`, signal);
            if (signal.aborted || request !== detailRequest) {
                return;
            }

            if (data.apiVersion !== apiVersion || !["ready", "missing"].includes(data.state) ||
                (data.state === "ready" && (data.topic?.name !== name || !Array.isArray(data.topic.publishers)))) {
                throw new Error("Invalid Topic diagnostics");
            }

            detailError = undefined;
            selectedDetails = data.state === "ready" ? data.topic : null;
        } catch (error) {
            if (request === detailRequest && !context.signal.aborted) {
                selectedDetails = undefined;
                detailError = `Diagnostics unavailable · ${error.message}`;
            }
        } finally {
            if (request === detailRequest) {
                detailRequest = undefined;
                renderDetails();
            }
        }
    }

    async function refresh() {
        if (!visible || disposed) {
            return;
        }
        const version = ++sampleVersion;
        sampleRequest = new AbortController();
        try {
            const signal = AbortSignal.any([context.signal, sampleRequest.signal]);
            const parameters = new URLSearchParams({
                api: String(apiVersion), visibility: visibility.value, search: filter.value, schema: schemaFilter.value, cursor,
            });
            const data = await read(`/api/topics?${parameters}`, signal);
            if (disposed || !visible || version !== sampleVersion) {
                return;
            }
            if (data.apiVersion !== apiVersion || !Array.isArray(data.topics) || !data.topics.every(isSummary) ||
                typeof data.next !== "string" ||
                data.complete !== (data.next === "") || (data.next && data.next === cursor)) {
                throw new Error("Invalid Topic page; restart the search");
            }
            if (data.policy) {
                const policy = data.policy;
                if (![policy.sample_ms, policy.preview_ms, policy.red_wait_ms, policy.rate_window_ms]
                    .every((value) => Number.isSafeInteger(value) && value > 0)) {
                    throw new Error("Invalid sampling policy");
                }
                sampleIntervalMs = policy.sample_ms;
                previewIntervalMs = policy.preview_ms;
                root.querySelector(".rate-policy").textContent =
                    `Hz uses publication counters over approximately ${policy.rate_window_ms / 1000} s. Idle publishers have no allocated ring.`;
                root.querySelector(".red-policy").textContent =
                    `● Red: current wait ≥ ${policy.red_wait_ms / 1000} s or read error`;
            }
            topics = data.topics;
            nextCursor = data.next;
            complete = data.complete;
            previousButton.disabled = previousCursors.length === 0;
            nextButton.disabled = !nextCursor;
            connected = true;
            pageFailed = false;
            connection.textContent = `Page ${previousCursors.length + 1} · ${complete ? "End of scan" : "More available"}`;
            void refreshDetails();
        } catch (error) {
            if (disposed || !visible || version !== sampleVersion) {
                return;
            }
            connected = false;
            pageFailed = true;
            clearDetails();
            connection.textContent = `Disconnected · ${error.message}`;
        } finally {
            if (!disposed && visible && version === sampleVersion) {
                render();
                sampleTimer = setTimeout(refresh, sampleIntervalMs);
            }
        }
    }

    async function refreshPreview() {
        if (!visible || disposed || paused || !selected || selected.startsWith("!")) {
            return;
        }
        const version = selectionVersion;
        previewRequest = new AbortController();
        try {
            const data = await read(`/api/topics/preview?api=${apiVersion}&topic=${encodeURIComponent(selected)}`,
                AbortSignal.any([context.signal, previewRequest.signal]));
            if (disposed || !visible || paused || version !== selectionVersion) {
                return;
            }
            if (data.apiVersion !== apiVersion) {
                throw new Error("Unsupported preview API version");
            }
            const messages = {
                missing: "Topic is no longer registered", pending: "Preparing preview…", empty: "No retained message",
                unknown: "Unknown type — not compiled into this UI module",
                too_large: "Message exceeds the UI preview receive limit",
                error: `Read failed: ${data.error || "unavailable"}`,
            };
            if (data.state === "ready") {
                previewStatus.textContent = `${data.publisher} · ${data.utc} · topic count ${data.count}`;
                payload.textContent = data.text;
            } else {
                previewStatus.textContent = messages[data.state] || "Preview unavailable";
                payload.textContent = "";
            }
        } catch (error) {
            if (!disposed && visible && version === selectionVersion) {
                previewStatus.textContent = `Preview unavailable · ${error.message}`;
            }
        } finally {
            if (!disposed && visible && !paused && version === selectionVersion) {
                previewTimer = setTimeout(refreshPreview, previewIntervalMs);
            }
        }
    }

    function restartPage() {
        stop();
        topics = [];
        connected = false;
        pageFailed = false;
        connection.textContent = "Loading";
        nextCursor = "";
        nextButton.disabled = true;
        previousButton.disabled = previousCursors.length === 0;
        render();
        void refresh();
        void refreshPreview();
    }
    const onFilter = () => {
        cursor = "";
        previousCursors = [];
        restartPage();
    };
    previousButton.addEventListener("click", () => {
        if (previousCursors.length) {
            cursor = previousCursors.pop();
            restartPage();
        }
    });
    nextButton.addEventListener("click", () => {
        if (nextCursor) {
            previousCursors.push(cursor);
            cursor = nextCursor;
            restartPage();
        }
    });
    schemaFilter.addEventListener("change", onFilter);
    visibility.addEventListener("change", () => {
        try {
            localStorage.setItem(visibilityKey, visibility.value);
        } catch {
            // Persisting the preference is optional.
        }
        // A hidden selection must not keep a preview reader alive.
        selected = "";
        payload.textContent = "";
        onFilter();
    });
    const onPause = () => {
        paused = !paused;
        selectionVersion += 1;
        previewRequest?.abort();
        clearTimeout(previewTimer);
        pauseButton.textContent = paused ? "Resume preview" : "Pause preview";
        if (paused) {
            previewStatus.textContent += " · Paused (showing last sample)";
        } else {
            void refreshPreview();
        }
    };
    filter.addEventListener("input", onFilter);
    pauseButton.addEventListener("click", onPause);
    const stop = () => {
        sampleVersion += 1;
        selectionVersion += 1;
        clearTimeout(sampleTimer);
        clearTimeout(previewTimer);
        sampleRequest?.abort();
        clearDetails();
        previewRequest?.abort();
    };
    context.onDispose(stop);
    return {
        setVisible(value) {
            if (visible === value) {
                return;
            }
            visible = value;
            stop();
            if (visible) {
                connected = false;
                pageFailed = false;
                connection.textContent = "Connecting";
                render();
                void refresh();
                void refreshPreview();
            }
        },
        dispose() {
            disposed = true;
            stop();
            filter.removeEventListener("input", onFilter);
            pauseButton.removeEventListener("click", onPause);
            root.remove();
            style.remove();
        },
    };
}
