//! Control-flow graph for conservative Scratch scalar type analysis
//! (port of C++ `xyo_mir/flow_graph.{hpp,cpp}`).
//!
//! The graph is built from a runtime-independent navigation view of blocks
//! (`BlockNavInfo`): identity, opcode, linear successor and the two
//! SUBSTACK inputs.  Callers adapt their own block store through a lookup
//! function.  Linear stacks are traversed iteratively (a large .sb3 may
//! contain thousands of consecutive blocks without deep nesting); control
//! nesting is capped at 128 and the node count at `max_nodes`, beyond
//! which a Barrier node (which invalidates all scalar facts) is inserted
//! and `truncated` is set.  Every loop gets a LoopLatch back-edge (the
//! interpreter may yield at every iteration) plus a zero-iteration exit
//! edge.  Immediate dominators are computed with the Cooper et al.
//! iterative algorithm over reverse postorder.
//!
//! Ownership: all allocations come from the caller-supplied allocator and
//! are released by `FlowGraph.deinit`.  Strings in nodes are borrowed from
//! the `BlockNavInfo` values returned by the lookup (i.e. from the
//! caller's block store), which must outlive the graph.

const std = @import("std");

pub const Allocator = std.mem.Allocator;

/// Cap on control nesting in `chain` (cycles through ifs/loops).
pub const max_nesting: u32 = 128;
/// Default node budget for `buildFlowGraph` wrappers.
pub const default_max_nodes: u32 = 16384;

pub const FlowNodeKind = enum(u8) {
    entry,
    statement,
    loop_latch,
    exit,
    barrier,
};

pub const FlowNode = struct {
    kind: FlowNodeKind = .statement,
    block_id: []const u8 = "",
    opcode: []const u8 = "",
    successors: []u32 = &.{},
    predecessors: []u32 = &.{},
};

pub const FlowGraph = struct {
    nodes: []FlowNode = &.{},
    entry: u32 = 0,
    exit: u32 = 1,
    truncated: bool = false,
    /// -1 = unreachable; entry dominates itself (its idom is itself).
    immediate_dominators: []i32 = &.{},
    block_nodes: std.StringHashMap([]u32) = undefined,

    pub fn init(alloc: Allocator) FlowGraph {
        return .{
            .block_nodes = std.StringHashMap([]u32).init(alloc),
        };
    }

    pub fn deinit(self: *FlowGraph, alloc: Allocator) void {
        for (self.nodes) |*node| {
            alloc.free(node.successors);
            alloc.free(node.predecessors);
        }
        alloc.free(self.nodes);
        alloc.free(self.immediate_dominators);
        var it = self.block_nodes.valueIterator();
        while (it.next()) |list| alloc.free(list.*);
        self.block_nodes.deinit();
        self.* = .{
            .block_nodes = std.StringHashMap([]u32).init(alloc),
        };
    }

    /// Does node `a` dominate node `b`?  Walks the idom chain of `b`
    /// (bounded by the node count); the entry's idom points to itself.
    pub fn dominates(self: *const FlowGraph, a: u32, b: u32) bool {
        if (a >= self.nodes.len or b >= self.nodes.len or
            self.immediate_dominators.len != self.nodes.len or
            self.immediate_dominators[a] < 0 or
            self.immediate_dominators[b] < 0)
        {
            return false;
        }
        var node: u32 = b;
        for (0..self.nodes.len) |_| {
            if (node == a) return true;
            const parent = self.immediate_dominators[node];
            if (parent < 0 or parent == @as(i32, @intCast(node))) return false;
            node = @as(u32, @intCast(parent));
        }
        return false;
    }
};

/// Navigation view of one block: identity, opcode, linear successor and
/// the two SUBSTACK inputs.
pub const BlockNavInfo = struct {
    id: []const u8 = "",
    opcode: []const u8 = "",
    next: []const u8 = "",
    substack: []const u8 = "",
    substack2: []const u8 = "",
};

/// Lookup with an explicit context pointer.  Returns false when `id` is
/// unknown (the builder then truncates with a barrier).
pub const BlockLookupFn = *const fn (ctx: *anyopaque, id: []const u8, out: *BlockNavInfo) bool;

/// Lookup without context (for plain functions / global stores).
pub const BlockLookupFnPlain = *const fn (id: []const u8, out: *BlockNavInfo) bool;

fn isLoopOpcode(op: []const u8) bool {
    return std.mem.eql(u8, op, "control_repeat") or
        std.mem.eql(u8, op, "control_repeat_until") or
        std.mem.eql(u8, op, "control_while") or
        std.mem.eql(u8, op, "control_forever") or
        std.mem.eql(u8, op, "control_for_each");
}

/// Mutable node used while building; converted to `FlowNode` on finalize.
const BuildNode = struct {
    kind: FlowNodeKind = .statement,
    block_id: []const u8 = "",
    opcode: []const u8 = "",
    successors: std.ArrayList(u32) = .empty,
    predecessors: std.ArrayList(u32) = .empty,

    fn deinit(self: *BuildNode, alloc: Allocator) void {
        self.successors.deinit(alloc);
        self.predecessors.deinit(alloc);
    }
};

const Builder = struct {
    alloc: Allocator,
    ctx: *anyopaque,
    lookup: BlockLookupFn,
    nodes: std.ArrayList(BuildNode) = .empty,
    block_nodes: std.StringHashMap(std.ArrayList(u32)),
    entry: u32 = 0,
    exit: u32 = 1,
    truncated: bool = false,
    max_nodes: u32,

    fn init(alloc: Allocator, ctx: *anyopaque, lookup: BlockLookupFn, max_nodes: u32) Builder {
        return .{
            .alloc = alloc,
            .ctx = ctx,
            .lookup = lookup,
            .block_nodes = std.StringHashMap(std.ArrayList(u32)).init(alloc),
            .max_nodes = max_nodes,
        };
    }

    fn deinit(self: *Builder) void {
        for (self.nodes.items) |*node| node.deinit(self.alloc);
        self.nodes.deinit(self.alloc);
        var it = self.block_nodes.valueIterator();
        while (it.next()) |list| list.deinit(self.alloc);
        self.block_nodes.deinit();
    }

    fn lookupBlock(self: *const Builder, id: []const u8, out: *BlockNavInfo) bool {
        return self.lookup(self.ctx, id, out);
    }

    fn add(self: *Builder, kind: FlowNodeKind, block: ?*const BlockNavInfo) !u32 {
        const index: u32 = @intCast(self.nodes.items.len);
        var node: BuildNode = .{ .kind = kind };
        if (block) |b| {
            node.block_id = b.id;
            node.opcode = b.opcode;
            const entry = try self.block_nodes.getOrPut(b.id);
            if (!entry.found_existing) entry.value_ptr.* = .empty;
            try entry.value_ptr.append(self.alloc, index);
        }
        try self.nodes.append(self.alloc, node);
        return index;
    }

    fn edge(self: *Builder, from: u32, to: u32) !void {
        const successors = &self.nodes.items[from].successors;
        for (successors.items) |s| {
            if (s == to) return;
        }
        try successors.append(self.alloc, to);
        try self.nodes.items[to].predecessors.append(self.alloc, from);
    }

    fn barrier(self: *Builder, next: u32) !u32 {
        self.truncated = true;
        const node = try self.add(.barrier, null);
        try self.edge(node, next);
        return node;
    }

    fn chain(self: *Builder, first: []const u8, successor_in: u32, nesting: u32) !u32 {
        var successor = successor_in;
        if (first.len == 0) return successor;
        if (nesting > max_nesting or self.nodes.items.len >= self.max_nodes) {
            return self.barrier(successor);
        }

        // Iterative traversal of the linear stack (next-links only).
        var linear: std.ArrayList(BlockNavInfo) = .empty;
        defer linear.deinit(self.alloc);
        var seen = std.StringHashMap(void).init(self.alloc);
        defer seen.deinit();
        var id: []const u8 = first;
        while (id.len > 0) {
            if (linear.items.len + self.nodes.items.len >= self.max_nodes) {
                self.truncated = true;
                break;
            }
            if (seen.contains(id)) {
                self.truncated = true;
                break;
            }
            try seen.put(id, {});
            var info: BlockNavInfo = .{};
            if (!self.lookupBlock(id, &info)) {
                self.truncated = true;
                break;
            }
            if (info.id.len == 0) info.id = id;
            const next = info.next;
            try linear.append(self.alloc, info);
            id = next;
        }
        // Malformed or truncated: do not falsely claim knowledge of the
        // omitted instructions — the barrier invalidates all scalar facts.
        if (id.len > 0) successor = try self.barrier(successor);

        var idx = linear.items.len;
        while (idx > 0) {
            idx -= 1;
            const block = &linear.items[idx];
            if (self.nodes.items.len >= self.max_nodes) {
                successor = try self.barrier(successor);
                continue;
            }
            const current = try self.add(.statement, block);
            if (std.mem.eql(u8, block.opcode, "control_if") or
                std.mem.eql(u8, block.opcode, "control_if_else"))
            {
                // An absent SUBSTACK/SUBSTACK2 is an empty id here, and
                // chain("") returns the successor.
                const yes = try self.chain(block.substack, successor, nesting + 1);
                const no: u32 = if (std.mem.eql(u8, block.opcode, "control_if_else"))
                    try self.chain(block.substack2, successor, nesting + 1)
                else
                    successor;
                try self.edge(current, yes);
                try self.edge(current, no);
            } else if (isLoopOpcode(block.opcode)) {
                // The interpreter may yield at every iteration, including
                // non-warp loops and scheduler deadlines in warp loops.
                // Treat every backedge as an external-mutation boundary.
                const latch = try self.add(.loop_latch, null);
                try self.edge(latch, current);
                const body_entry = try self.chain(block.substack, latch, nesting + 1);
                try self.edge(current, body_entry);
                // Include the zero-iteration exit as a safe over-approximation.
                try self.edge(current, successor);
            } else {
                try self.edge(current, successor);
            }
            successor = current;
        }
        return successor;
    }

    fn finalize(self: *Builder) !FlowGraph {
        // Dominators first, over the mutable lists.
        var idom_list: std.ArrayList(i32) = .empty;
        errdefer idom_list.deinit(self.alloc);
        try computeDominators(self.alloc, self, &idom_list);

        var graph = FlowGraph.init(self.alloc);
        graph.entry = self.entry;
        graph.exit = self.exit;
        graph.truncated = self.truncated;
        graph.immediate_dominators = try idom_list.toOwnedSlice(self.alloc);
        errdefer {
            allocFreeGraphParts(self.alloc, &graph);
        }
        graph.nodes = try self.alloc.alloc(FlowNode, self.nodes.items.len);
        for (self.nodes.items, graph.nodes) |*src, *dst| {
            dst.* = .{
                .kind = src.kind,
                .block_id = src.block_id,
                .opcode = src.opcode,
                .successors = try src.successors.toOwnedSlice(self.alloc),
                .predecessors = try src.predecessors.toOwnedSlice(self.alloc),
            };
        }
        var it = self.block_nodes.iterator();
        while (it.next()) |kv| {
            try graph.block_nodes.put(kv.key_ptr.*, try kv.value_ptr.toOwnedSlice(self.alloc));
        }
        return graph;
    }
};

fn allocFreeGraphParts(alloc: Allocator, graph: *FlowGraph) void {
    for (graph.nodes) |*node| {
        alloc.free(node.successors);
        alloc.free(node.predecessors);
    }
    alloc.free(graph.nodes);
    alloc.free(graph.immediate_dominators);
    var it = graph.block_nodes.valueIterator();
    while (it.next()) |list| alloc.free(list.*);
    graph.block_nodes.deinit();
}

const DfsFrame = struct {
    node: u32,
    offset: usize,
};

fn computeDominators(alloc: Allocator, builder: *const Builder, idom_out: *std.ArrayList(i32)) !void {
    const n = builder.nodes.items.len;
    const visited = try alloc.alloc(u8, n);
    defer alloc.free(visited);
    @memset(visited, 0);
    var postorder: std.ArrayList(u32) = .empty;
    defer postorder.deinit(alloc);
    var dfs: std.ArrayList(DfsFrame) = .empty;
    defer dfs.deinit(alloc);

    if (n == 0 or builder.entry >= n) return;
    try dfs.append(alloc, .{ .node = builder.entry, .offset = 0 });
    visited[builder.entry] = 1;
    while (dfs.items.len > 0) {
        const frame = &dfs.items[dfs.items.len - 1];
        if (frame.offset < builder.nodes.items[frame.node].successors.items.len) {
            const next = builder.nodes.items[frame.node].successors.items[frame.offset];
            frame.offset += 1;
            if (next < n and visited[next] == 0) {
                visited[next] = 1;
                try dfs.append(alloc, .{ .node = next, .offset = 0 });
            }
        } else {
            try postorder.append(alloc, frame.node);
            dfs.items.len -= 1;
        }
    }

    std.mem.reverse(u32, postorder.items);
    const rank = try alloc.alloc(i32, n);
    defer alloc.free(rank);
    @memset(rank, -1);
    for (postorder.items, 0..) |node, i| {
        rank[node] = @intCast(i);
    }

    try idom_out.resize(alloc, n);
    @memset(idom_out.items, -1);
    idom_out.items[builder.entry] = @intCast(builder.entry);
    const intersect = struct {
        fn intersect(idom_items: []i32, rank_items: []const i32, a_in: u32, b_in: u32) u32 {
            var a = a_in;
            var b = b_in;
            while (a != b) {
                while (rank_items[a] > rank_items[b]) a = @as(u32, @intCast(idom_items[a]));
                while (rank_items[b] > rank_items[a]) b = @as(u32, @intCast(idom_items[b]));
            }
            return a;
        }
    }.intersect;

    var changed = true;
    while (changed) {
        changed = false;
        for (postorder.items[1..]) |node| {
            var new_idom: i32 = -1;
            for (builder.nodes.items[node].predecessors.items) |pred| {
                if (pred >= n or idom_out.items[pred] < 0) continue;
                new_idom = if (new_idom < 0)
                    @as(i32, @intCast(pred))
                else
                    @as(i32, @intCast(intersect(idom_out.items, rank, @as(u32, @intCast(new_idom)), pred)));
            }
            if (new_idom >= 0 and idom_out.items[node] != new_idom) {
                idom_out.items[node] = new_idom;
                changed = true;
            }
        }
    }
}

/// Build a flow graph by walking blocks through `lookup` (with context).
/// `max_nodes` is clamped to at least 2 (entry + exit), mirroring C++.
pub fn buildFlowGraphFromLookup(
    alloc: Allocator,
    ctx: *anyopaque,
    lookup: BlockLookupFn,
    first_block_id: []const u8,
    max_nodes: u32,
) !FlowGraph {
    var builder = Builder.init(alloc, ctx, lookup, @max(max_nodes, 2));
    errdefer builder.deinit();
    builder.entry = try builder.add(.entry, null);
    builder.exit = try builder.add(.exit, null);
    const start = try builder.chain(first_block_id, builder.exit, 0);
    try builder.edge(builder.entry, start);
    const graph = try builder.finalize();
    // All mutable builders' buffers were moved into the graph slices;
    // deinit now only releases the emptied containers.
    builder.deinit();
    return graph;
}

/// Build a flow graph from a plain (context-free) lookup function.
pub fn buildFlowGraphFromLookupPlain(
    alloc: Allocator,
    lookup: BlockLookupFnPlain,
    first_block_id: []const u8,
    max_nodes: u32,
) !FlowGraph {
    const Adapter = struct {
        fn call(ctx: *anyopaque, id: []const u8, out: *BlockNavInfo) bool {
            const f: BlockLookupFnPlain = @ptrCast(ctx);
            return f(id, out);
        }
    };
    const ctx: *anyopaque = @ptrCast(@constCast(lookup));
    return buildFlowGraphFromLookup(alloc, ctx, Adapter.call, first_block_id, max_nodes);
}

// Snake-case aliases (C++ names).
pub const build_flow_graph_from_lookup = buildFlowGraphFromLookup;
pub const build_flow_graph_from_lookup_plain = buildFlowGraphFromLookupPlain;
