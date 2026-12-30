import type { Edge, Node, ViewportTransform, Dimensions } from "@vue-flow/core";
import type { GraphModel, NodeData } from "./model";
import { cardHeight, cardWidth } from "./layout";

// Pad by a card so a normal pan does not remount the whole visible set.
// A very dense view switches to an overview instead of making thousands
// of tiny, unreadable DOM elements. The full model remains searchable.
const overscan = cardWidth;
const detailedCardBudget = 180;
const detailedEdgeBudget = 300;
const overviewZoom = 0.42;

export function project(model: GraphModel, viewport: ViewportTransform, size: Dimensions, dragging: string) {
    const { x, y, zoom } = viewport;
    const visible = new Set<string>();
    const cards: Node<NodeData>[] = [];
    const links: Edge[] = [];
    const small = model.nodes.size <= 32;
    for (const node of model.nodes.values()) {
        const left = node.position.x * zoom + x;
        const top = node.position.y * zoom + y;
        if (small || node.id === dragging ||
            (left > -overscan - cardWidth * zoom && left < size.width + overscan &&
                top > -overscan - cardHeight * zoom && top < size.height + overscan)) {
            visible.add(node.id);
            cards.push(node);
        }
    }
    const overview = !dragging && (cards.length > detailedCardBudget || (!small && zoom < overviewZoom));
    if (overview) {
        return { cards: [], links: [], overview, visible, drawLinks: true };
    }
    for (const edge of model.edges.values()) {
        if (visible.has(edge.source) && visible.has(edge.target)) {
            links.push(edge);
        }
    }
    const dense = links.length > detailedEdgeBudget;
    return { cards, links: dense ? [] : links, overview, visible, drawLinks: dense || visible.size < model.nodes.size };
}

type Projection = ReturnType<typeof project>;

// Draw distant connections in one layer. Keeping their off-screen endpoints
// out of Vue Flow avoids measuring the entire registry just to draw a line.
export function paint(
    canvas: HTMLCanvasElement, model: GraphModel, view: Projection, viewport: ViewportTransform,
    size: Dimensions, selected: string, matches: Set<string> | undefined,
) {
    const context = canvas.getContext("2d");
    if (!context || !size.width || !size.height) {
        return;
    }
    const scale = window.devicePixelRatio || 1;
    const width = Math.round(size.width * scale);
    const height = Math.round(size.height * scale);
    if (canvas.width !== width || canvas.height !== height) {
        canvas.width = width;
        canvas.height = height;
    }
    context.resetTransform();
    context.clearRect(0, 0, width, height);
    if (!view.drawLinks) {
        return;
    }
    const { x, y, zoom } = viewport;
    const styles = getComputedStyle(canvas);
    const muted = styles.getPropertyValue("--vinc-ui-muted");
    const accent = styles.getPropertyValue("--vinc-ui-accent-text");
    context.setTransform(scale * zoom, 0, 0, scale * zoom, x * scale, y * scale);
    const svg = new Set(view.links.map(edge => edge.id));
    const minX = -x / zoom;
    const minY = -y / zoom;
    const maxX = (size.width - x) / zoom;
    const maxY = (size.height - y) / zoom;
    const lines = new Path2D();
    const focus = new Path2D();
    const stubs = new Path2D();
    const outgoing = new Set<string>();
    const incoming = new Set<string>();
    for (const edge of model.edges.values()) {
        if (svg.has(edge.id)) {
            continue;
        }
        // A high-fanout source can have thousands of distant neighbours.
        // Bundle continuations at its port instead of flooding the viewport.
        if (!view.overview && (!view.visible.has(edge.source) || !view.visible.has(edge.target))) {
            if (view.visible.has(edge.source)) {
                outgoing.add(edge.source);
            }
            if (view.visible.has(edge.target)) {
                incoming.add(edge.target);
            }
            continue;
        }
        const from = model.nodes.get(edge.source)!.position;
        const to = model.nodes.get(edge.target)!.position;
        const start = from.x + cardWidth;
        const end = to.x;
        const top = from.y + cardHeight / 2;
        const bottom = to.y + cardHeight / 2;
        if (Math.max(start, end) < minX || Math.min(start, end) > maxX ||
            Math.max(top, bottom) < minY || Math.min(top, bottom) > maxY) {
            continue;
        }
        const path = edge.source === selected || edge.target === selected ? focus : lines;
        path.moveTo(start, top);
        path.lineTo(end, bottom);
        if (!view.overview && end > minX && end < maxX && bottom > minY && bottom < maxY) {
            const angle = Math.atan2(bottom - top, end - start);
            for (const offset of [-0.45, 0.45]) {
                path.moveTo(end, bottom);
                path.lineTo(end - Math.cos(angle + offset) * 9, bottom - Math.sin(angle + offset) * 9);
            }
        }
    }
    context.lineWidth = Math.max(0.6 / zoom, 1);
    context.globalAlpha = selected ? 0.08 : 0.16;
    context.strokeStyle = muted;
    context.stroke(lines);
    context.strokeStyle = accent;
    context.globalAlpha = 0.7;
    context.stroke(focus);
    for (const group of [outgoing, incoming]) {
        for (const id of group) {
            const position = model.nodes.get(id)!.position;
            const port = position.x + (group === outgoing ? cardWidth : 0);
            const middle = position.y + cardHeight / 2;
            stubs.moveTo(port, middle);
            stubs.lineTo(port + (group === outgoing ? 28 : -28), middle);
        }
    }
    context.setLineDash([4, 4]);
    context.stroke(stubs);
    context.setLineDash([]);
    if (view.overview) {
        for (const node of model.nodes.values()) {
            const emphasis = node.id === selected || matches?.has(node.id);
            context.globalAlpha = !emphasis && (matches || selected) ? 0.25 : 1;
            context.fillStyle = emphasis || node.data!.kind === "module" ? accent : muted;
            context.fillRect(node.position.x, node.position.y, cardWidth, cardHeight);
        }
    }
}
