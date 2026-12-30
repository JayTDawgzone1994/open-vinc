import { Position, type Edge, type Node } from "@vue-flow/core";

export const graphApiVersion = 6;
const running = 2;
const maximumReasonBytes = 256;
const maximumUint64 = 18446744073709551615n;
const healthLevels = ["unknown", "healthy", "degraded", "unhealthy"] as const;

export interface NotificationHealth {
    degraded: boolean;
    targetMid: string;
    failures: string;
    reopenAttempts: string;
    recoveries: string;
    firstFailure: string;
    lastError: string;
}
export interface ModuleInfo {
    mid: string;
    name: string;
    type: string;
    state: number;
    ready: boolean;
    health: (typeof healthLevels)[number];
    reason: string | null;
    changedAgoMs: string | null;
    current: boolean;
    notifications: {
        observed: boolean;
        receiver: NotificationHealth;
        localSender: NotificationHealth;
        publisherRoutes: NotificationHealth;
    };
}
export interface Connection {
    mid: string;
    topic: string;
    role: "publish" | "subscribe";
    active?: boolean;
    id: string;
    schema: string;
}
export interface Snapshot {
    apiVersion: typeof graphApiVersion;
    kind: "modules" | "connections";
    next: string;
    complete: boolean;
    capturedAt: number;
    atomicSnapshot: false;
    modules: ModuleInfo[];
    connections: Connection[];
}
export interface NodeData {
    kind: "module" | "topic";
    label: string;
    pathPrefix?: string;
    mid?: string;
    module?: ModuleInfo;
    connections: Connection[];
    neighbours: Set<string>;
}

// Per-page limits bound transport work, never the accumulated graph.
const maximumModules = 8;
const maximumConnections = 32;
const maximumNameLength = 256;
// @ + network instance (48 bytes) + slash are outside the local Topic budget.
const maximumAddressLength = maximumNameLength + 50;
const maximumCursorLength = 2624;
const dedicatedKey = /^!\/([A-Za-z0-9_-]{1,128})\/([A-Za-z0-9_-]{1,128})\/([^!@][\s\S]*)$/;
const utf8 = new TextEncoder();

function validTopic(name: unknown): name is string {
    if (typeof name !== "string" || !name || name.includes("\0") || name.includes(".")) {
        return false;
    }
    if (name.startsWith("!")) {
        const fields = dedicatedKey.exec(name);
        return fields !== null && utf8.encode(fields[3]).length <= maximumNameLength;
    }
    return utf8.encode(name).length <= (name.startsWith("@") ? maximumAddressLength : maximumNameLength);
}
// ECMAScript Date's inclusive millisecond bound; reject before replacing graph state.
const maximumDateMillis = 8_640_000_000_000_000;

function validModuleHealth(module: ModuleInfo): boolean {
    const { health, reason, ready, current, changedAgoMs } = module;
    if (!healthLevels.includes(health) || ready !== (module.state === running)) {
        return false;
    }
    // A reported Unknown has a change time, even when it has no reason.
    if (changedAgoMs === null) {
        return health === "unknown" && reason === null && current === false;
    }
    if (
        current !== ready ||
        typeof changedAgoMs !== "string" ||
        !/^(0|[1-9][0-9]{0,19})$/.test(changedAgoMs) ||
        BigInt(changedAgoMs) > maximumUint64
    ) {
        return false;
    }
    // Reject lone surrogates before TextEncoder can silently replace them.
    return reason === null || (
        typeof reason === "string" &&
        reason.length > 0 &&
        reason.length <= maximumReasonBytes &&
        !/[\0\ud800-\udfff]/u.test(reason) &&
        utf8.encode(reason).length <= maximumReasonBytes
    );
}

export function healthLabel(module: ModuleInfo): string {
    if (module.changedAgoMs === null) {
        // A bounded read can also miss a report while its writer is updating it.
        return "Unknown · No report available";
    }
    const label = module.health[0].toUpperCase() + module.health.slice(1);
    return module.current ? label : `${label} · Not current`;
}

// Validate the external response before replacing a complete graph. IDs stay
// decimal strings; converting them to JS numbers would silently lose precision.
export function validate(value: unknown): Snapshot {
    const data = value as Snapshot;
    const identity = (id: unknown) => typeof id === "string" && /^[1-9][0-9]{0,19}$/.test(id);
    const text = (name: unknown, limit = maximumNameLength) =>
        typeof name === "string" && name.length <= limit && !name.includes("\0");
    if (
        !data ||
        data.apiVersion !== graphApiVersion ||
        !["modules", "connections"].includes(data.kind) ||
        typeof data.next !== "string" || data.next.length > maximumCursorLength ||
        data.complete !== (data.next === "") ||
        data.atomicSnapshot !== false ||
        !Number.isSafeInteger(data.capturedAt) ||
        data.capturedAt < 0 ||
        data.capturedAt > maximumDateMillis ||
        !Array.isArray(data.modules) ||
        !Array.isArray(data.connections) ||
        data.modules.length > maximumModules ||
        data.connections.length > maximumConnections ||
        (data.kind === "modules" && data.connections.length !== 0) ||
        (data.kind === "connections" && data.modules.length !== 0) ||
        (!data.complete && data.modules.length + data.connections.length === 0)
    ) {
        throw new Error("Invalid graph response");
    }
    const modules = new Set<string>();
    for (const module of data.modules) {
        if (
            !module ||
            !identity(module.mid) ||
            !text(module.name) ||
            !text(module.type) ||
            !Number.isInteger(module.state) ||
            module.state < 0 ||
            module.state > 6 ||
            modules.has(module.mid)
        ) {
            throw new Error("Invalid Module identity");
        }
        if (!validModuleHealth(module)) {
            throw new Error("Invalid Module health");
        }
        const notifications = module.notifications;
        const decimal = (value: unknown) => typeof value === "string" && /^(0|[1-9][0-9]{0,19})$/.test(value);
        if (!notifications || typeof notifications.observed !== "boolean") {
            throw new Error("Invalid notification observation");
        }
        for (const health of [
            notifications.receiver,
            notifications.localSender,
            notifications.publisherRoutes,
        ]) {
            if (
                !health ||
                typeof health.degraded !== "boolean" ||
                ![
                    health.targetMid,
                    health.failures,
                    health.reopenAttempts,
                    health.recoveries,
                    health.firstFailure,
                ].every(decimal) ||
                typeof health.lastError !== "string" ||
                health.lastError.length > 8192
            ) {
                throw new Error("Invalid notification diagnostics");
            }
        }
        modules.add(module.mid);
    }
    const registrations = new Set<string>();
    for (const connection of data.connections) {
        if (
            !connection ||
            !identity(connection.mid) ||
            !identity(connection.id) ||
            !identity(connection.schema) ||
            !validTopic(connection.topic) ||
            !["publish", "subscribe"].includes(connection.role) ||
            (connection.active !== undefined &&
                (connection.role !== "publish" || typeof connection.active !== "boolean"))
        ) {
            throw new Error("Invalid Topic connection");
        }
        const key = JSON.stringify([connection.topic, connection.role, connection.id]);
        if (registrations.has(key)) {
            throw new Error("Duplicate Topic registration");
        }
        registrations.add(key);
    }
    return data;
}

export const states = ["Queued", "Starting", "Running", "Stopping", "Restart waiting", "Stopped", "Failed"];
const stopped = 5;
const failed = 6;

export function notificationState(module: ModuleInfo): string {
    if (module.state === 4) {
        return "red";
    }
    if (module.state !== running || !module.notifications.observed) {
        return "gray";
    }
    const status = module.notifications;
    return status.receiver.degraded || status.localSender.degraded || status.publisherRoutes.degraded
        ? "yellow"
        : "green";
}

export class GraphModel {
    readonly nodes = new Map<string, Node<NodeData>>();
    readonly edges = new Map<string, Edge>();
    readonly retiredMids = new Set<string>();
}

// Keep the final component (often a message ID) intact on a long path.
// Search, hover and inspection retain the original display label.
function pathPrefix(label: string) {
    const compactLabelLength = 21;
    const slash = label.lastIndexOf("/");
    if (label.length > compactLabelLength && slash > 0 && slash < label.length - 1) {
        return label.slice(0, slash + 1);
    }
}

// The maps survive only one traversal. No copies of earlier pages are needed.
export function appendPage(snapshot: Snapshot, { nodes, edges, retiredMids }: GraphModel) {
    const moduleId = (mid: string) => JSON.stringify(["module", mid]);
    const topicId = (topic: string) => JSON.stringify(["topic", topic]);
    for (const module of snapshot.modules) {
        // Validation and cursor tracking include history. Only the view omits
        // completed generations, even if they filled an entire page.
        if (module.state === stopped || module.state === failed) {
            retiredMids.add(module.mid);
            continue;
        }
        const label = module.name || `MID ${module.mid} (name pending)`;
        nodes.set(moduleId(module.mid), {
            id: moduleId(module.mid),
            position: { x: 0, y: 0 }, sourcePosition: Position.Right, targetPosition: Position.Left,
            label,
            class: `module-node notification-${notificationState(module)}`,
            data: { kind: "module", label, mid: module.mid, module, connections: [], neighbours: new Set<string>() },
        });
    }
    for (const connection of snapshot.connections) {
        // Bus cleanup may trail exit. Keep genuinely unknown MIDs unresolved
        // and never link an old connection to a replacement with the same name.
        if (retiredMids.has(connection.mid)) {
            continue;
        }
        const module = moduleId(connection.mid);
        const topic = topicId(connection.topic);
        if (!nodes.has(module)) {
            const label = `Unresolved MID ${connection.mid}`;
            nodes.set(module, {
                id: module,
                label,
                class: "module-node unresolved-node",
                position: { x: 0, y: 0 }, sourcePosition: Position.Right, targetPosition: Position.Left,
                data: { kind: "module", label, mid: connection.mid, connections: [], neighbours: new Set<string>() },
            });
        }
        if (!nodes.has(topic)) {
            // Keep the canonical key for identity and display the directed pair.
            const label = connection.topic.replace(dedicatedKey, "$1 → $2 · $3");
            nodes.set(topic, {
                id: topic,
                label,
                class: "topic-node",
                position: { x: 0, y: 0 }, sourcePosition: Position.Right, targetPosition: Position.Left,
                data: { kind: "topic", label, pathPrefix: pathPrefix(label), connections: [], neighbours: new Set<string>() },
            });
        }
        nodes.get(module)!.data!.neighbours.add(topic);
        nodes.get(topic)!.data!.neighbours.add(module);
        nodes.get(module)!.data!.connections.push(connection);
        nodes.get(topic)!.data!.connections.push(connection);
        const id = JSON.stringify([connection.mid, connection.topic, connection.role]);
        const idle = connection.active === false;
        const existing = edges.get(id);
        if (existing) {
            existing.data.count++;
            if (idle) {
                existing.data.idle++;
            }
            const idleLabel = existing.data.idle ? ` · ${existing.data.idle} idle` : "";
            existing.label = `${connection.role} ×${existing.data.count}${idleLabel}`;
        } else {
            edges.set(id, {
                id,
                source: connection.role === "publish" ? module : topic,
                target: connection.role === "publish" ? topic : module,
                label: idle ? "publish · Idle" : connection.role,
                data: { count: 1, idle: idle ? 1 : 0 },
                markerEnd: "arrowclosed",
            });
        }
    }
}
