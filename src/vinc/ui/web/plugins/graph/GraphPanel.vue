<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, triggerRef, watch } from "vue";
import { Handle, VueFlow, useVueFlow, type NodeDragEvent, type XYPosition } from "@vue-flow/core";
import { GraphModel, healthLabel, states, notificationState } from "./model";
import { arrange, bounds, cardHeight, cardWidth, groupWidth, placeNodes } from "./layout";
import { loadGraph } from "./loadGraph";
import { paint, project } from "./viewport";

const props = defineProps<{ signal: AbortSignal; visibility: { visible: boolean } }>();
const flow = useVueFlow();
const visibilityKey = "vinc.graph.visibility";
const mode = ref("in_use");
try {
    const saved = localStorage.getItem(visibilityKey);
    if (saved === "all" || saved === "subscribed") {
        mode.value = saved;
    }
} catch {
    // Browser storage is optional.
}

const graph = shallowRef(new GraphModel());
const busy = ref(false);
const incomplete = ref(false);
const error = ref("");
const captured = ref("");
const search = ref("");
const selected = ref("");
const dragging = ref("");
const help = ref(false);
const canvas = ref<HTMLCanvasElement>();
const panel = ref<HTMLElement>();
const details = computed(() => graph.value.nodes.get(selected.value)?.data);
const registrationsPerPage = 32;
const registrationOffset = ref(0);
// A page can append to an existing node without changing its identity.
// Observe the model update even if the selected data object is unchanged.
const registrations = computed(() => {
    const rows = graph.value.nodes.get(selected.value)?.data?.connections;
    return rows?.slice(registrationOffset.value, registrationOffset.value + registrationsPerPage);
});
const matchIndex = ref(-1);
const matches = computed(() => {
    const query = search.value.trim().toLowerCase();
    if (!query) {
        return undefined;
    }
    const ids = new Set<string>();
    for (const { id, data } of graph.value.nodes.values()) {
        if (`${data!.label} ${data!.mid ?? ""}`.toLowerCase().includes(query)) {
            ids.add(id);
        }
    }
    return ids;
});
watch(search, () => { matchIndex.value = -1; });
watch(selected, () => { registrationOffset.value = 0; });

const view = computed(() => project(graph.value, flow.viewport.value, flow.dimensions.value, dragging.value));
const displayedNodes = computed(() => view.value.cards.map(node => {
    const current = node.id === selected.value;
    const relevant = !details.value || current || details.value.neighbours.has(node.id);
    const matched = !matches.value || matches.value.has(node.id);
    return {
        ...node,
        class: `${node.class ?? ""}${current ? " current-node" : ""}`,
        style: { opacity: matched && relevant ? 1 : 0.25 },
    };
}));
const displayedEdges = computed(() => view.value.links.map(edge => ({
    ...edge,
    // Arrowheads show direction. Keep counts and idle diagnostics visible,
    // but avoid stacks of identical labels on high-fanout paths.
    label: graph.value.edges.size > 12 && edge.data?.count === 1 && !edge.data.idle &&
        edge.source !== selected.value && edge.target !== selected.value ? undefined : edge.label,
    style: { opacity: !selected.value || edge.source === selected.value || edge.target === selected.value ? 1 : 0.15 },
})));

let frame = 0;
function repaint() {
    if (frame || !props.visibility.visible) {
        return;
    }
    frame = requestAnimationFrame(() => {
        frame = 0;
        if (canvas.value && props.visibility.visible) {
            paint(canvas.value, graph.value, view.value, flow.viewport.value, flow.dimensions.value, selected.value, matches.value);
        }
    });
}
watch([view, selected, matches, canvas], repaint, { flush: "post" });
const theme = window.matchMedia("(prefers-color-scheme: dark)");

function focusNode(id: string) {
    const node = graph.value.nodes.get(id);
    if (node) {
        void flow.setCenter(node.position.x + cardWidth / 2, node.position.y + cardHeight / 2, { zoom: 1 });
    }
}
function findNext() {
    if (matches.value?.size) {
        matchIndex.value = (matchIndex.value + 1) % matches.value.size;
        focusNode([...matches.value][matchIndex.value]);
    }
}

let initialView = true;
function fit(readable = false) {
    const { width, height } = flow.dimensions.value;
    const model = graph.value;
    if (!width || !height || !model.nodes.size || !flow.viewportHelper.value.viewportInitialized) {
        return;
    }
    initialView = false;
    const rect = bounds(model);
    const zoom = Math.min(1, width * 0.94 / rect.width, height * 0.9 / rect.height);
    // Keep the first connected group legible instead of fitting the entire
    // catalogue into a few pixels. Fit is always available on demand.
    if (readable && zoom < 0.9) {
        const left = Math.max(20, (width - Math.min(rect.width, groupWidth)) / 2);
        void flow.setViewport({ x: left - rect.x, y: 38 - rect.y, zoom: 1 });
        return;
    }
    void flow.setViewport({
        x: width / 2 - (rect.x + rect.width / 2) * zoom,
        y: height / 2 - (rect.y + rect.height / 2) * zoom,
        zoom,
    });
}
watch(() => [flow.viewportHelper.value.viewportInitialized, flow.dimensions.value.width, flow.dimensions.value.height], () => {
    if (initialView && !busy.value) {
        fit(true);
    }
});
watch(() => flow.dimensions.value.width, (width, previous) => {
    // A narrow window can otherwise put the whole desktop graph off screen.
    if (width && previous && !busy.value && (width < 540) !== (previous < 540)) {
        fit(true);
    }
});
function autoLayout() {
    arrange(graph.value);
    triggerRef(graph);
    fit(true);
}

// Node positions belong to the complete model, including off-screen nodes.
// Keep manual drags even when later pages arrive during this refresh.
let positions = new Map<string, XYPosition>();
function move({ nodes }: NodeDragEvent) {
    for (const node of nodes) {
        const current = graph.value.nodes.get(node.id);
        if (current) {
            current.position = { ...node.position };
            positions.set(node.id, current.position);
        }
    }
    repaint();
}
function finishDrag(event: NodeDragEvent) {
    move(event);
    dragging.value = "";
    triggerRef(graph);
}

let controller: AbortController | undefined;
async function refresh() {
    if (props.signal.aborted || !props.visibility.visible) {
        return;
    }
    const replacingRequest = busy.value || controller?.signal.aborted === true;
    controller?.abort();
    const request = new AbortController();
    controller = request;
    const lifetime = AbortSignal.any([props.signal, request.signal]);
    // Page offsets refer to registrations in one sample only.
    registrationOffset.value = 0;
    busy.value = true;
    error.value = "";
    captured.value = "";
    if (initialView) {
        positions.clear();
    } else if (!incomplete.value) {
        positions = new Map([...graph.value.nodes].map(([id, node]) => [id, node.position]));
    }
    incomplete.value = true;
    const model = new GraphModel();
    function present(timestamp: string) {
        placeNodes(model, positions);
        captured.value = timestamp;
        graph.value = model;
        triggerRef(graph);
    }
    try {
        const timestamp = await loadGraph(model, mode.value, lifetime, present, replacingRequest);
        lifetime.throwIfAborted();
        present(timestamp);
        incomplete.value = false;
        if (!model.nodes.has(selected.value)) {
            selected.value = "";
        }
        if (initialView) {
            fit(true);
        }
    } catch (failure) {
        if (request === controller && !props.signal.aborted) {
            present(captured.value);
            error.value = lifetime.aborted ? "Refresh cancelled" :
                (failure instanceof Error ? failure.message : "Refresh failed");
        }
    } finally {
        if (request === controller) {
            busy.value = false;
        }
    }
}
function changeMode() {
    try {
        localStorage.setItem(visibilityKey, mode.value);
    } catch {
        // The live selection does not require storage.
    }
    clearSelection();
    matchIndex.value = -1;
    initialView = true;
    graph.value = new GraphModel();
    void refresh();
}
function clearSelection() {
    selected.value = "";
    help.value = false;
}
function inspect(id: string) {
    selected.value = id;
    help.value = false;
    void nextTick(() => panel.value?.focus({ preventScroll: true }));
}
watch(() => props.visibility.visible, visible => {
    if (!visible) {
        controller?.abort();
    } else if (!controller) {
        // The stylesheet may have finished loading while another tab was active.
        void refresh();
    } else {
        repaint();
    }
});
onMounted(() => {
    theme.addEventListener("change", repaint);
    void refresh();
});
onBeforeUnmount(() => {
    controller?.abort();
    controller = undefined;
    cancelAnimationFrame(frame);
    theme.removeEventListener("change", repaint);
});
</script>

<template>
    <section ref="panel" class="graph-panel" tabindex="-1" aria-label="Module Graph" @keydown.esc="clearSelection">
        <div class="graph-toolbar" role="group" aria-label="Graph controls">
            <button title="Refresh graph" aria-label="Refresh" :disabled="busy" @click="refresh">
                <svg viewBox="0 0 24 24"><path d="M20 6v6h-6M20 12a8 8 0 1 0-2 5.5"/></svg>
            </button>
            <select v-model="mode" class="visibility-filter" aria-label="Topic visibility" @change="changeMode">
                <option value="in_use">In Use</option>
                <option value="subscribed">Subscribed</option>
                <option value="all">All</option>
            </select>
            <label class="search">
                <svg viewBox="0 0 24 24"><circle cx="10" cy="10" r="6.5"/><path d="m15 15 6 6"/></svg>
                <input v-model="search" aria-label="Find" placeholder="Module, MID or Topic" type="search"
                       @keydown.enter.prevent="findNext" />
                <span v-if="matches">{{ matches.size }}</span>
            </label>
            <div class="graph-note" role="status" :title="captured ? 'Updated ' + captured : ''">
                {{ busy ? "Loading" : incomplete ? "Incomplete" : "Complete" }} · {{ graph.nodes.size }} {{ graph.nodes.size === 1 ? "node" : "nodes" }} · {{ graph.edges.size }} {{ graph.edges.size === 1 ? "relation" : "relations" }}
                <span v-if="captured"> · Updated {{ captured.slice(11, 19) }} UTC</span>
            </div>
            <button aria-label="Auto-layout" title="Auto-layout" :disabled="busy || !graph.nodes.size" @click="autoLayout">
                <svg viewBox="0 0 24 24"><rect x="2" y="9" width="6" height="6" rx="1"/><rect x="16" y="3" width="6" height="6" rx="1"/><rect x="16" y="15" width="6" height="6" rx="1"/><path d="M8 12h4m4-6h-4v12h4"/></svg>
                <span>Layout</span>
            </button>
            <button aria-label="Fit view" title="Fit view" :disabled="!graph.nodes.size" @click="fit()">
                <svg viewBox="0 0 24 24"><path d="M3 9V4h5m8 0h5v5m0 6v5h-5M8 20H3v-5"/><rect x="8" y="9" width="8" height="6" rx="1"/></svg>
                <span>Fit</span>
            </button>
            <button class="zoom" aria-label="Reset zoom to 100%" title="Reset zoom to 100%" @click="flow.zoomTo(1)">
                {{ Math.round(flow.viewport.value.zoom * 100) }}%
            </button>
            <button aria-label="Graph information" title="Graph information" :aria-expanded="help" @click="help = !help; selected = ''">
                <svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="9"/><path d="M12 11v5m0-9v.2"/></svg>
            </button>
        </div>
        <div class="graph-body">
            <div class="graph-canvas" @mousedown.middle.prevent>
                <canvas ref="canvas" aria-hidden="true"></canvas>
                <VueFlow
                    :nodes="displayedNodes"
                    :edges="displayedEdges"
                    :nodes-connectable="false"
                    :edges-updatable="false"
                    :delete-key-code="null"
                    :min-zoom="0.001"
                    :max-zoom="2.5"
                    @node-drag-start="dragging = $event.node.id"
                    @node-drag="move"
                    @node-drag-stop="finishDrag"
                    @node-click="inspect($event.node.id)"
                    @pane-click="clearSelection"
                >
                    <template #node-default="{ data, sourcePosition, targetPosition }">
                        <Handle type="target" :position="targetPosition" :connectable="false" />
                        <span v-if="data.pathPrefix" class="topic-path" :title="data.label">
                            <span>{{ data.pathPrefix }}</span>
                            <strong>{{ data.label.slice(data.pathPrefix.length) }}</strong>
                        </span>
                        <span v-else class="node-label" :title="data.label">{{ data.label }}</span>
                        <span v-if="data.module" class="module-health"
                            :data-health="data.module.current ? data.module.health : 'unknown'">{{ healthLabel(data.module) }}</span>
                        <Handle type="source" :position="sourcePosition" :connectable="false" />
                    </template>
                </VueFlow>
            </div>
            <div v-if="error" class="graph-error" role="alert">
                {{ error }}. Only received pages are shown. Press Refresh to restart.
            </div>
            <div v-else-if="!busy && !graph.nodes.size" class="graph-empty">No Modules or Topic connections in this sample.</div>
            <div v-else-if="view.overview" class="overview">Overview · Zoom in or search to inspect nodes</div>
            <aside v-if="details || help" :key="selected" class="graph-details">
                <button class="close" aria-label="Close details" @click="clearSelection">×</button>
                <template v-if="details">
                    <h2>{{ details.label }}</h2>
                    <p v-if="details.kind === 'topic'">Topic</p>
                    <template v-if="details.kind === 'module'">
                        <p>Module · MID: {{ details.mid }}</p>
                        <p v-if="details.module">
                            Type: {{ details.module.type }}<br />State: {{ states[details.module.state] }}
                            · {{ details.module.ready ? "Ready" : "Not ready" }}
                        </p>
                        <p v-else>Identity unavailable in this sample. Refresh to check again.</p>
                        <template v-if="details.module">
                            <section class="health-report">
                                <h3>Module health</h3>
                                <span
                                    class="module-health"
                                    :data-health="details.module.current ? details.module.health : 'unknown'"
                                >{{ healthLabel(details.module) }}</span>
                                <bdi v-if="details.module.reason" class="health-reason">{{ details.module.reason }}</bdi>
                                <p v-if="details.module.changedAgoMs !== null">
                                    Changed {{ details.module.changedAgoMs }} ms before this sample
                                </p>
                            </section>
                            <h3>Notification health: {{ notificationState(details.module) }}</h3>
                            <p v-if="!details.module.notifications.observed">No Host report received yet.</p>
                            <div
                                v-for="(health, label) in {
                                    'Receiver wait': details.module.notifications.receiver,
                                    'Local wake': details.module.notifications.localSender,
                                    'Publisher routes': details.module.notifications.publisherRoutes,
                                }"
                                :key="label"
                            >
                                <strong
                                    >{{ label }}:
                                    {{
                                        health.degraded
                                            ? "degraded — fallback active"
                                            : "no active fault reported"
                                    }}</strong
                                >
                                <p>
                                    Failures {{ health.failures }} · Open attempts
                                    {{ health.reopenAttempts }} · Recoveries {{ health.recoveries }}
                                </p>
                                <p v-if="health.targetMid !== '0'">
                                    Last affected destination MID: {{ health.targetMid }}
                                </p>
                                <p v-if="health.firstFailure !== '0'">
                                    First failure (Unix ns): {{ health.firstFailure }}
                                </p>
                                <p v-if="health.lastError">Last error: {{ health.lastError }}</p>
                            </div>
                            <p>
                                Captured at refresh. Notification health does not prove callback or
                                application health.
                            </p>
                        </template>
                    </template>
                    <h3>Registrations ({{ details.connections.length }})</h3>
                    <ul>
                        <li
                            v-for="connection in registrations"
                            :key="JSON.stringify(connection)"
                        >
                            {{ connection.role }}<span v-if="connection.active === false"> · Idle</span> · {{ connection.topic }}<br />MID {{ connection.mid }} · ID
                            {{ connection.id }}<br />Schema {{ connection.schema }}
                        </li>
                    </ul>
                    <div v-if="details.connections.length > registrationsPerPage" class="pages">
                        <button :disabled="registrationOffset === 0" @click="registrationOffset -= registrationsPerPage">Previous</button>
                        <button :disabled="registrationOffset + registrationsPerPage >= details.connections.length"
                            @click="registrationOffset += registrationsPerPage">Next</button>
                    </div>
                </template>
                <template v-else>
                    <h2>Module Graph</h2>
                    <p>Read only · Refresh to sample again. Module and connection pages can reflect different times.</p>
                    <p>{{ graph.nodes.size }} nodes · {{ graph.edges.size }} relations</p>
                    <p v-if="captured">Updated {{ captured }}</p>
                    <h3>Topic visibility</h3>
                    <p>In Use requires a publisher and subscriber. Subscribed includes topics waiting for a publisher. All includes idle publishers.</p>
                    <h3>Navigation</h3>
                    <p>Drag a node to move it. Middle-drag anywhere to pan. Scroll to zoom. Press Enter to locate the next match.</p>
                    <h3>Connections</h3>
                    <p>Module → Topic publishes. Topic → Module subscribes. Dashed ends continue off screen. Labels show reported health.</p>
                    <p>Notification borders show no observed fault (green), degraded (yellow), restart pending (red) or inactive / unknown (gray).</p>
                </template>
            </aside>
        </div>
    </section>
</template>
