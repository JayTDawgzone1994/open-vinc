import dagre from "@dagrejs/dagre";
import type { Node, XYPosition } from "@vue-flow/core";
import type { GraphModel, NodeData } from "./model";

export const cardWidth = 232;
export const cardHeight = 68;
const laneGap = 138;
const columnStep = cardWidth + laneGap;
export const groupWidth = columnStep * 2 + cardWidth;
const rowStep = cardHeight + 38;
const maximumLaneRows = 24;
// Dagre's crossing minimisation can dominate a large fan-out on the UI thread.
const dagreWorkLimit = 128;

export function arrange(model: GraphModel) {
    if (model.nodes.size + model.edges.size > dagreWorkLimit) {
        placeNodes(model, new Map());
        return;
    }
    const graph = new dagre.graphlib.Graph().setGraph({ rankdir: "LR", nodesep: 38, ranksep: laneGap });
    graph.setDefaultEdgeLabel(() => ({}));
    for (const id of model.nodes.keys()) {
        graph.setNode(id, { width: cardWidth, height: cardHeight });
    }
    for (const { source, target } of model.edges.values()) {
        graph.setEdge(source, target);
    }
    dagre.layout(graph);
    for (const node of model.nodes.values()) {
        const position = graph.node(node.id);
        node.position = { x: position.x - cardWidth / 2, y: position.y - cardHeight / 2 };
    }
}

// A bounded-width lane near the origin keeps the first connections readable.
// Large catalogues wrap into a grid so Fit doesn't collapse into a vertical line.
export function placeNodes(model: GraphModel, preserved: Map<string, XYPosition>) {
    const publishers: Node<NodeData>[] = [];
    const topics: Node<NodeData>[] = [];
    const receivers: Node<NodeData>[] = [];
    const isolated: Node<NodeData>[] = [];
    const occupied = new Set<string>();
    function occupy({ x, y }: XYPosition) {
        const column = Math.floor(x / columnStep);
        const row = Math.floor(y / rowStep);
        // A manually moved node can overlap more than one grid cell.
        for (const col of [column, column + 1]) {
            for (const line of [row, row + 1]) {
                if (Math.abs(x - col * columnStep) < cardWidth && Math.abs(y - line * rowStep) < cardHeight) {
                    occupied.add(col + "/" + line);
                }
            }
        }
    }
    for (const node of model.nodes.values()) {
        const position = preserved.get(node.id);
        if (position) {
            node.position = position;
            occupy(position);
        } else if (node.data!.kind === "topic") {
            topics.push(node);
        } else if (!node.data!.connections.length) {
            isolated.push(node);
        } else if (node.data!.connections.some((connection) => connection.role === "publish")) {
            publishers.push(node);
        } else {
            receivers.push(node);
        }
    }
    const rows = Math.max(maximumLaneRows, Math.ceil(Math.sqrt(model.nodes.size * 3)));
    function lane(group: Node<NodeData>[], startColumn: number, startRow = 0) {
        let slot = startRow;
        for (const node of group) {
            let column: number;
            let row: number;
            do {
                // Keep columns 0, 1, 2 for the first source/Topic/sink group.
                column = startColumn + Math.floor(slot / rows) * 3;
                row = slot % rows;
                slot += 1;
            } while (occupied.has(column + "/" + row));
            node.position = { x: column * columnStep, y: row * rowStep };
            occupied.add(column + "/" + row);
        }
    }
    // Align the source and sink with the middle of the first visible group,
    // keeping space for the adjacent Topic labels on either side.
    const focusRows = Math.min(5, topics.length);
    const firstSource = Math.max(0, Math.floor((focusRows - publishers.length) / 2));
    const firstSink = Math.max(0, Math.floor((focusRows - receivers.length) / 2));
    lane(publishers, 0, firstSource);
    lane(topics, 1);
    lane(receivers, 2, firstSink);
    lane(isolated, 0, firstSource + publishers.length);
}

export function bounds(model: GraphModel) {
    let left = Infinity;
    let right = -Infinity;
    let top = Infinity;
    let bottom = -Infinity;
    for (const { position: { x, y } } of model.nodes.values()) {
        left = Math.min(left, x);
        right = Math.max(right, x + cardWidth);
        top = Math.min(top, y);
        bottom = Math.max(bottom, y + cardHeight);
    }
    return { x: left, y: top, width: right - left, height: bottom - top };
}
