// xyo-mir: CFG 型ヒント（C++ `xyo_mir/cfg_type_hint.hpp` の移植）。
//
// CFG-guided eager numeric shadow のための安いコンパイル時収益性フィルタ。
// 静的な数値利用はヒントであり証明ではない — analyzeTypeFlow と通常の保守的な
// 安全性チェックが、到達可能な全書込みが Number-only であることを証明してから
// shadow 戦略を変える。
//
// 重い書込みストリーム（eager な書込み毎に数値 shadow を維持する）に対する
// ガード。乗算のオーバーフローを避けるため、書込みに対する利用は除算で判定する。

const std = @import("std");
const builtin = @import("builtin");

/// Cheap compile-time profitability filter for CFG-guided eager numeric shadows.
pub fn cfgNumericShadowWorthAnalyzing(numeric_uses: u32, unknown_writes: usize) bool {
    return unknown_writes > 0 and numeric_uses >= 3 and
        numeric_uses / unknown_writes >= 2;
}

/// CLOCK_MONOTONIC のナノ秒タイムスタンプ（C++ `Clock::time_point` 相当）。
/// Zig 0.16 では `std.time.Instant` が廃止され時計は `std.Io` 経由になったため、
/// ライブラリ単体で使える単調 ns を返す。libc が無いターゲットでは 0 を返す
/// （経過時間は 0 として集計され、他のカウンタは通常どおり動く）。
pub fn nowNs() i64 {
    if (comptime builtin.link_libc) {
        var ts: std.c.timespec = undefined;
        if (std.c.clock_gettime(std.c.CLOCK.MONOTONIC, &ts) != 0) return 0;
        return @as(i64, @intCast(ts.sec)) * std.time.ns_per_s + @as(i64, @intCast(ts.nsec));
    } else {
        return 0;
    }
}

/// PROF-008: opt-in, compile-time-only cost counters for CFG-guided scalar
/// shadows. When disabled, no singleton, clocks or counters are accessed.
pub const CfgTypeHintTelemetry = struct {
    const Self = @This();
    const AtomicU64 = std.atomic.Value(u64);
    const relaxed: std.builtin.AtomicOrder = .monotonic;

    eligible: AtomicU64 = .init(0),
    skipped_profitability: AtomicU64 = .init(0),
    analyses: AtomicU64 = .init(0),
    truncated: AtomicU64 = .init(0),
    promoted: AtomicU64 = .init(0),
    analyzed_nodes: AtomicU64 = .init(0),
    analysis_ns: AtomicU64 = .init(0),

    /// 環境変数 `XYO_JIT_CFG_TYPE_STATS` がちょうど "1" のときに一度だけ評価する。
    /// libc がリンクされていないターゲットでは環境変数を参照できないため無効。
    pub fn enabled() bool {
        const State = enum(u8) { unknown = 0, off = 1, on = 2 };
        const Cache = struct {
            var state: std.atomic.Value(u8) = .init(@intFromEnum(State.unknown));
        };
        var cur: State = @enumFromInt(Cache.state.load(.monotonic));
        if (cur != .unknown) return cur == .on;
        const on = envVarIsOne("XYO_JIT_CFG_TYPE_STATS");
        _ = Cache.state.cmpxchgStrong(
            @intFromEnum(State.unknown),
            @intFromEnum(if (on) State.on else State.off),
            .monotonic,
            .monotonic,
        );
        cur = @enumFromInt(Cache.state.load(.monotonic));
        return cur == .on;
    }

    fn envVarIsOne(name: [*:0]const u8) bool {
        if (comptime builtin.link_libc) {
            const value = std.c.getenv(name) orelse return false;
            return std.mem.eql(u8, std.mem.span(value), "1");
        } else {
            return false;
        }
    }

    var singleton: Self = .{};

    pub fn get() *Self {
        return &singleton;
    }

    pub fn noteEligible(self: *Self, skipped: bool) void {
        _ = self.eligible.fetchAdd(1, relaxed);
        if (skipped)
            _ = self.skipped_profitability.fetchAdd(1, relaxed);
    }

    pub fn noteAnalysis(self: *Self, started_ns: i64, nodes: usize, was_truncated: bool) void {
        const elapsed = nowNs() - started_ns;
        _ = self.analyses.fetchAdd(1, relaxed);
        _ = self.analyzed_nodes.fetchAdd(@intCast(nodes), relaxed);
        _ = self.analysis_ns.fetchAdd(@intCast(if (elapsed > 0) elapsed else 0), relaxed);
        if (was_truncated)
            _ = self.truncated.fetchAdd(1, relaxed);
    }

    pub fn notePromotion(self: *Self) void {
        _ = self.promoted.fetchAdd(1, relaxed);
    }

    pub fn report(self: *const Self) void {
        if (!Self.enabled()) return;
        const count = struct {
            fn f(n: *const AtomicU64) u64 {
                return n.load(.monotonic);
            }
        }.f;
        const ms: f64 = @as(f64, @floatFromInt(self.analysis_ns.load(.monotonic))) / 1_000_000.0;
        std.debug.print("[jit-cfg-type] eligible={d} skipped={d} analyses={d} truncated={d} promoted={d} nodes={d} analysis_ms={d:.3}\n", .{
            count(&self.eligible),
            count(&self.skipped_profitability),
            count(&self.analyses),
            count(&self.truncated),
            count(&self.promoted),
            count(&self.analyzed_nodes),
            ms,
        });
    }

    /// C++ のデストラクタ相当（Zig にはデストラクタが無いため明示呼出し）。
    pub fn deinit(self: *const Self) void {
        self.report();
    }
};

test "cfgNumericShadowWorthAnalyzing" {
    try std.testing.expect(cfgNumericShadowWorthAnalyzing(3, 1));
    try std.testing.expect(cfgNumericShadowWorthAnalyzing(6, 3));
    try std.testing.expect(cfgNumericShadowWorthAnalyzing(100, 2));
    try std.testing.expect(!cfgNumericShadowWorthAnalyzing(2, 1)); // too few numeric uses
    try std.testing.expect(!cfgNumericShadowWorthAnalyzing(5, 3)); // ratio < 2
    try std.testing.expect(!cfgNumericShadowWorthAnalyzing(10, 0)); // zero unknown writes
    try std.testing.expect(!cfgNumericShadowWorthAnalyzing(0, 1));
    try std.testing.expect(!cfgNumericShadowWorthAnalyzing(0, 0));
}

test "CfgTypeHintTelemetry counters" {
    var telemetry: CfgTypeHintTelemetry = .{};
    telemetry.noteEligible(false);
    telemetry.noteEligible(true);
    telemetry.notePromotion();
    const started = nowNs();
    telemetry.noteAnalysis(started, 42, true);
    telemetry.noteAnalysis(started, 8, false);

    const load = struct {
        fn f(n: *const std.atomic.Value(u64)) u64 {
            return n.load(.monotonic);
        }
    }.f;
    try std.testing.expectEqual(@as(u64, 2), load(&telemetry.eligible));
    try std.testing.expectEqual(@as(u64, 1), load(&telemetry.skipped_profitability));
    try std.testing.expectEqual(@as(u64, 2), load(&telemetry.analyses));
    try std.testing.expectEqual(@as(u64, 1), load(&telemetry.truncated));
    try std.testing.expectEqual(@as(u64, 1), load(&telemetry.promoted));
    try std.testing.expectEqual(@as(u64, 50), load(&telemetry.analyzed_nodes));

    try std.testing.expect(CfgTypeHintTelemetry.get() == CfgTypeHintTelemetry.get());
    // `report` は無効時は no-op（環境変数が未設定のテスト環境）。
    telemetry.report();
}
