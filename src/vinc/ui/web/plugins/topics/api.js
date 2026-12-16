// Per-page bearer capability. It is never placed in URLs or persistent browser storage.
let token;
const requestTimeoutMs = 3000;
const sessionAttempts = 2;

// The service admits one Topic query at a time. Keep list, diagnostics and
// preview on the same turn sequence, including across panels in this plugin.
const cancelledQueryGraceMs = 50;
let available = Promise.resolve(false);

export async function read(path, signal) {
    const timeout = AbortSignal.timeout(requestTimeoutMs);
    const combined = AbortSignal.any([signal, timeout]);
    const previous = available;
    let release;
    available = new Promise((resolve) => {
        release = resolve;
    });

    const afterCancellation = await previous;
    const skipped = combined.aborted;
    try {
        // Superseded requests may expire while waiting. Never dispatch them.
        combined.throwIfAborted();
        return await fetchTopic(path, combined, afterCancellation);
    } finally {
        release(skipped ? afterCancellation : combined.aborted);
    }
}

async function fetchTopic(path, combined, afterCancellation) {
    for (let attempt = 0; attempt < sessionAttempts; ++attempt) {
        if (!token) {
            const response = await fetch("/api/session", {
                headers: { "X-Vinc-UI": "1" }, signal: combined,
                credentials: "omit", cache: "no-store",
            });
            if (!response.ok) {
                throw new Error("Could not establish UI session");
            }
            const session = await response.json();
            // Accept the native service's bounded 128..512-bit capability format.
            if (typeof session.token !== "string" || !/^[a-f0-9]{32,128}$/.test(session.token) || session.token.length % 2 !== 0) {
                throw new Error("Invalid UI session response");
            }
            token = session.token;
        }
        const options = {
            headers: { Authorization: `Bearer ${token}` }, signal: combined,
            credentials: "omit", cache: "no-store",
        };
        let response = await fetch(path, options);
        // Aborting HTTP does not withdraw an admitted native job. Allow one
        // retry for that handoff only, inside the original request deadline.
        if (response.status === 429 && afterCancellation) {
            afterCancellation = false;
            await new Promise((resolve) => setTimeout(resolve, cancelledQueryGraceMs));
            combined.throwIfAborted();
            response = await fetch(path, options);
        }
        if (response.status === 401) {
            token = undefined;
            continue;
        }
        if (!response.ok) {
            throw new Error(`Topic service unavailable (HTTP ${response.status})`);
        }
        return response.json();
    }
    throw new Error("UI session expired; refresh this page");
}
