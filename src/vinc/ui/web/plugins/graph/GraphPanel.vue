<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { Handle, VueFlow, useVueFlow, type Node, type Edge } from "@vue-flow/core";
import dagre from "@dagrejs/dagre";
import { buildGraph, graphApiVersion, healthLabel, states, validate, notificationState, type NodeData } from "./model";

// Slightly longer than the native 10 s refresh budget to receive its error response.
const fetchTimeoutMs = 12000;
const props = defineProps<{ signal: AbortSignal; visibility: { visible: boolean } }>();
const nodes = shallowRef<Node<NodeData>[]>([]);
const edges = shallowRef<Edge[]>([]);
const busy = ref(false);
const loaded = ref(false);
const error = ref("");
const captured = ref("");
const search = ref("");
const selected = ref("");
const flow = useVueFlow();
let controller: AbortController | undefined;
let initialFitDone = false;
let generation = 0;
const incomplete = ref(false);
watch(
    () => loaded.value && flow.areNodesInitialized.value && flow.viewportHelper.value.viewportInitialized,
    async (ready) => {
        if (ready && !initialFitDone) {
            initialFitDone = true;
            await nextTick();
            await flow.fitView({ padding: 0.2 });
        }
    },
    { flush: "post" },
);
const details = computed(() => nodes.value.find((node) => node.id === selected.value)?.data);
const related = computed(() => {
    const ids = new Set([selected.value]);
    for (const edge of edges.value) {
        if (edge.source === selected.value || edge.target === selected.value) {
            ids.add(edge.source);
            ids.add(edge.target);
        }
    }
    return ids;
});
const displayedNodes = computed(() =>
    nodes.value.map((node) => {
        const matches = `${node.data!.label} ${node.data!.mid ?? ""}`
            .toLowerCase()
            .includes(search.value.toLowerCase());
        const neighbour = !selected.value || related.value.has(node.id);
        // Follow the details panel's selection without replacing health borders.
        return {
            ...node,
            class: `${node.class ?? ""}${node.id === selected.value ? " current-node" : ""}`,
            style: { opacity: matches && neighbour ? 1 : 0.25 },
        };
    }),
);
const displayedEdges = computed(() =>
    edges.value.map((edge) => ({
        ...edge,
        style: {
            opacity:
                !selected.value || edge.source === selected.value || edge.target === selected.value
                    ? 1
                    : 0.15,
        },
    })),
);

function arrange() {
    const graph = new dagre.graphlib.Graph().setGraph({ rankdir: "LR", nodesep: 36, ranksep: 100 });
    graph.setDefaultEdgeLabel(() => ({}));
    for (const node of nodes.value) {
        graph.setNode(node.id, { width: 210, height: 70 });
    }
    for (const edge of edges.value) {
        graph.setEdge(edge.source, edge.target);
    }
    dagre.layout(graph);
    nodes.value = nodes.value.map((node) => {
        const position = graph.node(node.id);
        return { ...node, position: { x: position.x - 105, y: position.y - 35 } };
    });
}
async function autoLayout() {
    arrange();
    await nextTick();
    await flow.fitView({ padding: 0.2, duration: 200 });
}
async function refresh() {
    if (busy.value || props.signal.aborted || !props.visibility.visible) {
        return;
    }
    const current = ++generation;
    busy.value = true;
    incomplete.value = true;
    error.value = "";
    controller = new AbortController();
    const lifetime = AbortSignal.any([props.signal, controller.signal]);
    const positions = new Map(flow.getNodes.value.map((node) => [node.id, { ...node.position }]));
    const nodeMap = new Map<string, Node<NodeData>>();
    const edgeMap = new Map<string, Edge>();
    const retiredMids = new Set<string>();
    const registrations = new Set<string>();
    nodes.value = [];
    edges.value = [];
    loaded.value = false;
    try {
        const session = await fetch("/api/session", {
            headers: { "X-Vinc-UI": "1" },
            signal: AbortSignal.any([lifetime, AbortSignal.timeout(fetchTimeoutMs)]),
            cache: "no-store",
        });
        if (!session.ok) {
            throw new Error(`Session unavailable (${session.status})`);
        }
        const token = (await session.json()).token;
        for (const kind of ["modules", "connections"]) {
            let cursor = "";
            const cursors = new Set<string>();
            do {
                const parameters = new URLSearchParams({ api: String(graphApiVersion), kind, cursor });
                const response = await fetch(`/api/graph?${parameters}`, {
                    headers: { Authorization: `Bearer ${token}` },
                    signal: AbortSignal.any([lifetime, AbortSignal.timeout(fetchTimeoutMs)]),
                    cache: "no-store",
                });
                if (!response.ok) {
                    throw new Error((await response.text()) || `Refresh unavailable (${response.status})`);
                }
                const page = validate(await response.json());
                if (lifetime.aborted || current !== generation) {
                    return;
                }
                if (page.kind !== kind || (page.next && cursors.has(page.next))) {
                    throw new Error("Graph cursor did not advance");
                }
                for (const module of page.modules) {
                    const key = `module:${module.mid}`;
                    if (registrations.has(key)) {
                        throw new Error("Repeated Module page");
                    }
                    registrations.add(key);
                }
                for (const entry of page.connections) {
                    const key = JSON.stringify([entry.topic, entry.role, entry.id]);
                    if (registrations.has(key)) {
                        throw new Error("Repeated connection page");
                    }
                    registrations.add(key);
                }
                cursors.add(page.next);
                const graph = buildGraph(page, nodeMap, edgeMap, retiredMids);
                for (const node of graph.nodes) {
                    if (!positions.has(node.id)) {
                        const index = positions.size;
                        positions.set(node.id, { x: (index % 6) * 280, y: Math.floor(index / 6) * 110 });
                    }
                    node.position = positions.get(node.id)!;
                }
                nodes.value = graph.nodes;
                edges.value = graph.edges;
                captured.value = new Date(page.capturedAt).toISOString();
                cursor = page.next;
                // Yield between pages so cancellation and dragging stay responsive.
                await new Promise<void>((resolve) => setTimeout(resolve, 0));
                if (lifetime.aborted || current !== generation) {
                    return;
                }
            } while (cursor);
        }
        incomplete.value = false;
        loaded.value = true;
        if (!nodes.value.some((node) => node.id === selected.value)) {
            selected.value = "";
        }
    } catch (failure) {
        if (current === generation && !props.signal.aborted) {
            error.value = lifetime.aborted ? "Refresh cancelled" :
                (failure instanceof Error ? failure.message : "Refresh failed");
        }
    } finally {
        if (current === generation) {
            busy.value = false;
        }
    }
}
watch(() => props.visibility.visible, (visible) => {
    if (!visible && busy.value) {
        controller?.abort();
    }
});
onMounted(refresh);
onBeforeUnmount(() => {
    generation += 1;
    controller?.abort();
});
</script>

<template>
    <section class="graph-panel">
        <header>
            <small>OFFICIAL · READ ONLY</small>
            <h1>Module Graph</h1>
            <p>Module → Topic publishes · Topic → Module subscribes</p>
        </header>
        <div class="graph-toolbar">
            <button
                :disabled="busy"
                @click="refresh"
            >
                {{ busy ? "Refreshing…" : "Refresh" }}
            </button>
            <button
                :disabled="!nodes.length"
                @click="autoLayout"
            >
                Auto-layout
            </button>
            <button
                :disabled="!nodes.length"
                @click="flow.fitView({ padding: 0.2 })"
            >
                Fit view
            </button>
            <label
                >Find
                <input
                    v-model="search"
                    type="search"
                    placeholder="Module, MID or Topic"
            /></label>
        </div>
        <p
            class="graph-note"
            role="status"
        >
            {{ busy ? "Loading · " : incomplete ? "Incomplete · " : "Complete · " }}{{ nodes.length }} nodes · {{ edges.length }} relations
            <span v-if="captured"> · Updated {{ captured }}</span> · Manual refresh only
        </p>
        <p
            v-if="error"
            class="graph-error"
            role="alert"
        >
            {{ error }}. Only received pages are shown. Press Refresh to restart.
        </p>
        <div class="graph-body">
            <div class="graph-canvas">
                <VueFlow
                    :nodes="displayedNodes"
                    :edges="displayedEdges"
                    :nodes-connectable="false"
                    :edges-updatable="false"
                    :delete-key-code="null"
                    :min-zoom="0.08"
                    :max-zoom="2.5"
                    @node-drag-stop="
                        nodes = nodes.map((node) => ({
                            ...node,
                            position: { ...flow.findNode(node.id)!.position },
                        }))
                    "
                    @node-click="selected = $event.node.id"
                    @pane-click="selected = ''"
                >
                    <template #node-default="{ data, sourcePosition, targetPosition }">
                        <Handle type="target" :position="targetPosition" :connectable="false" />
                        <span class="node-label" :title="data.label">{{ data.label }}</span>
                        <span
                            v-if="data.module"
                            class="module-health"
                            :data-health="data.module.current ? data.module.health : 'unknown'"
                        >{{ healthLabel(data.module) }}</span>
                        <Handle type="source" :position="sourcePosition" :connectable="false" />
                    </template>
                    <div
                        v-if="loaded && !nodes.length"
                        class="graph-empty"
                    >
                        No Modules or Topic connections in this sample.
                    </div>
                </VueFlow>
            </div>
            <aside class="graph-details">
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
                            v-for="connection in details.connections"
                            :key="JSON.stringify(connection)"
                        >
                            {{ connection.role }}<span v-if="connection.active === false"> · Idle</span> · {{ connection.topic }}<br />MID {{ connection.mid }} · ID
                            {{ connection.id }}<br />Schema {{ connection.schema }}
                        </li>
                    </ul>
                </template>
                <template v-else
                    ><h2>Explore connections</h2>
                    <p>Select a node to inspect its identity and neighbours.</p>
                    <p>Drag nodes to arrange. Scroll to zoom. Drag the background to pan.</p></template
                >
            </aside>
        </div>
        <p class="graph-note">
            Labels show health reported by each Module. Borders show notification status.
            Green means no observed fault, yellow means degraded, red means waiting for restart,
            and gray means inactive or unobserved. Refresh to sample again.
        </p>
    </section>
</template>
