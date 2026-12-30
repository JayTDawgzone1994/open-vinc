import { appendPage, graphApiVersion, validate, type GraphModel } from "./model";

// Allow the native mailbox to return its own deadline error first.
const fetchTimeoutMs = 12000;
const cancelledQueryGraceMs = 50;
// Publish the first connections promptly, then amortise updates over several pages.
const presentationIntervalMs = 150;

export async function loadGraph(
    model: GraphModel, visibility: string, lifetime: AbortSignal, present: (captured: string) => void,
    replacingRequest: boolean,
) {
    const registrations = new Set<string>();
    let lastPaint = -Infinity;
    let captured = "";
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
            const parameters = new URLSearchParams({ api: String(graphApiVersion), kind, cursor, visibility });
            const path = `/api/graph?${parameters}`;
            const options: RequestInit = {
                headers: { Authorization: `Bearer ${token}` },
                signal: AbortSignal.any([lifetime, AbortSignal.timeout(fetchTimeoutMs)]),
                cache: "no-store",
            };
            let response = await fetch(path, options);
            // A superseded HTTP request may still occupy the native mailbox.
            // Retry only the first page once within its original deadline.
            if (replacingRequest && response.status === 429) {
                await new Promise(resolve => setTimeout(resolve, cancelledQueryGraceMs));
                options.signal?.throwIfAborted();
                response = await fetch(path, options);
            }
            replacingRequest = false;
            if (!response.ok) {
                throw new Error((await response.text()) || `Refresh unavailable (${response.status})`);
            }
            const page = validate(await response.json());
            if (lifetime.aborted) {
                throw lifetime.reason;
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
            appendPage(page, model);
            captured = new Date(page.capturedAt).toISOString();
            cursor = page.next;
            if (kind === "connections" && cursor && performance.now() - lastPaint >= presentationIntervalMs) {
                present(captured);
                lastPaint = performance.now();
            }
        } while (cursor);
    }
    return captured;
}
