// xyo-mir: スクリプト間メモリ依存解析（Rust `src/analysis/deps.rs` の移植）。
// 各スクリプトの読み/書きメモリキー・worker 安全性・spawn 情報を集め、
// 競合グラフの連結成分（並列実行可能なグループ）とイベント spawn 辺を作る。
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "xyo_mir/json.hpp"
#include "xyo_mir/mir.hpp"

namespace xyo::mir::analysis {

/// ターゲット単位の細粒度属性キー（Rust `TargetField`、serde は snake_case）。
enum class TargetField {
    X,
    Y,
    Dir,
    Size,
    Visible,
    RotStyle,
    Costume,
    Effect,
    Layer,
    Bubble,
    Drag,
    Volume,
    Sfx,
};

const char* targetFieldName(TargetField field);
std::optional<TargetField> targetFieldFromName(std::string_view name);

/// ランタイム全体で共有される状態のキー（Rust `GlobalKey`、serde は snake_case）。
enum class GlobalKey {
    Io,
    Timer,
    Monitor,
    Say,
    Audio,
    Counter,
    Backdrop,
    Pen,
};

const char* globalKeyName(GlobalKey key);
std::optional<GlobalKey> globalKeyFromName(std::string_view name);

/// 競合検出が追跡するメモリ資源キー。global スコープの変数/リストは
/// target_id = 0 に正規化される。
/// 順序は Rust の derive(Order) と同じ: 種別（Var < List < Field < Global）、
/// 次に target_id、その次に var_id / list_id / field / key。
struct MemKey {
    enum class Kind : uint8_t { Var, List, Field, Global };

    Kind kind = Kind::Var;
    union {
        uint32_t targetId;
        uint32_t target_id;
    };
    union {
        uint32_t id;      // Var の var_id / List の list_id
        uint32_t varId;
        uint32_t var_id;
        uint32_t listId;
        uint32_t list_id;
    };
    TargetField field = TargetField::X;
    GlobalKey key = GlobalKey::Io;

    MemKey() : targetId(0), id(0) {}
    MemKey(Kind k, uint32_t target, uint32_t i, TargetField f, GlobalKey g)
        : kind(k), targetId(target), id(i), field(f), key(g) {}

    static MemKey var(uint32_t targetId, VarId varId) {
        MemKey k; k.kind = Kind::Var; k.targetId = targetId; k.id = varId; return k;
    }
    static MemKey list(uint32_t targetId, ListId listId) {
        MemKey k; k.kind = Kind::List; k.targetId = targetId; k.id = listId; return k;
    }
    static MemKey makeField(uint32_t targetId, TargetField f) {
        MemKey k; k.kind = Kind::Field; k.targetId = targetId; k.field = f; return k;
    }
    static MemKey global(GlobalKey g) {
        MemKey k; k.kind = Kind::Global; k.key = g; return k;
    }
    // Rust バリアント名のファクトリ別名。
    static MemKey Var(uint32_t targetId, VarId varId) { return var(targetId, varId); }
    static MemKey List(uint32_t targetId, ListId listId) { return list(targetId, listId); }
    static MemKey Field(uint32_t targetId, TargetField f) { return makeField(targetId, f); }
    static MemKey Global(GlobalKey g) { return global(g); }

    bool operator==(const MemKey& o) const {
        if (kind != o.kind) return false;
        switch (kind) {
            case Kind::Var: return targetId == o.targetId && varId == o.varId;
            case Kind::List: return targetId == o.targetId && listId == o.listId;
            case Kind::Field: return targetId == o.targetId && field == o.field;
            case Kind::Global: return key == o.key;
        }
        return false;
    }
    bool operator!=(const MemKey& o) const { return !(*this == o); }

    std::strong_ordering operator<=>(const MemKey& o) const {
        if (kind != o.kind) return kind <=> o.kind;
        switch (kind) {
            case Kind::Var: {
                if (auto c = targetId <=> o.targetId; c != 0) return c;
                return varId <=> o.varId;
            }
            case Kind::List: {
                if (auto c = targetId <=> o.targetId; c != 0) return c;
                return listId <=> o.listId;
            }
            case Kind::Field: {
                if (auto c = targetId <=> o.targetId; c != 0) return c;
                return field <=> o.field;
            }
            case Kind::Global: return key <=> o.key;
        }
        return std::strong_ordering::equal;
    }
};

const char* memKeyKindName(MemKey::Kind kind);

struct MemKeyHash {
    size_t operator()(const MemKey& k) const noexcept {
        // kind / target / id / field / key を順に混ぜる（未使用欄は正規化済み前提）。
        size_t h = static_cast<size_t>(k.kind) + 0x9e3779b97f4a7c15ULL;
        auto mix = [&h](size_t v) {
            h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        };
        mix(k.targetId);
        mix(k.id);
        mix(static_cast<size_t>(k.field));
        mix(static_cast<size_t>(k.key));
        return h;
    }
};

/// スクリプトを worker へ出せない理由の診断（Rust `AccessNoteKind`、serde は snake_case）。
enum class AccessNoteKind {
    Unknown,
    Spawn,
    MainThread,
    VarDynamic,
};

const char* accessNoteKindName(AccessNoteKind kind);
std::optional<AccessNoteKind> accessNoteKindFromName(std::string_view name);

struct AccessNote {
    AccessNoteKind kind = AccessNoteKind::Unknown;
    std::string op;
    std::string detail;

    bool operator==(const AccessNote& o) const {
        return kind == o.kind && op == o.op && detail == o.detail;
    }
    bool operator!=(const AccessNote& o) const { return !(*this == o); }
};

/// 1 スクリプト分の静的アクセス要約（手続き呼出しも推移的に含む）。
struct ScriptSummary {
    union {
        uint32_t targetId;
        uint32_t target_id;
    };
    union {
        uint32_t scriptId;
        uint32_t script_id;
    };
    HatKind hat;
    std::set<MemKey> reads;
    std::set<MemKey> writes;
    union {
        bool spawnsOrStops;
        bool spawns_or_stops;
    };
    union {
        bool hasUnknown;
        bool has_unknown;
    };
    union {
        bool varDynamic;
        bool var_dynamic;
    };
    union {
        bool mainThread;
        bool main_thread;
    };
    std::vector<AccessNote> notes;

    ScriptSummary()
        : targetId(0), scriptId(0), hat(), reads(), writes(),
          spawnsOrStops(false), hasUnknown(false), varDynamic(false), mainThread(false),
          notes() {}

    /// スケジューラのトポロジーを変えず、未知 op も実行しない。
    bool safe() const { return !spawnsOrStops && !hasUnknown; }
    /// メインスレッドへ置かずに worker 並列実行できる。
    bool workerSafe() const { return safe() && !mainThread; }
    bool worker_safe() const { return workerSafe(); }

    /// Bernstein 条件: (W1 ∩ W2) ∪ (W1 ∩ R2) ∪ (R1 ∩ W2) ≠ ∅。読み同士は競合しない。
    bool conflictsMemory(const ScriptSummary& other) const;
    bool conflicts_memory(const ScriptSummary& other) const { return conflictsMemory(other); }

    /// 診断ノートを足す（最大 8 件、(kind, op) で重複排除）。
    void pushNote(AccessNoteKind kind, std::string op, std::string detail);
    void push_note(AccessNoteKind kind, std::string op, std::string detail) {
        pushNote(kind, std::move(op), std::move(detail));
    }

    bool operator==(const ScriptSummary& o) const {
        return targetId == o.targetId && scriptId == o.scriptId && hat == o.hat &&
               reads == o.reads && writes == o.writes &&
               spawnsOrStops == o.spawnsOrStops && hasUnknown == o.hasUnknown &&
               varDynamic == o.varDynamic && mainThread == o.mainThread &&
               notes == o.notes;
    }
    bool operator!=(const ScriptSummary& o) const { return !(*this == o); }
};

/// spawn 辺の種別（Rust `SpawnKind`、serde は adjacently tagged）。
struct SpawnKind {
    enum class Kind { Broadcast, BackdropSwitch, Clone };

    Kind kind = Kind::Clone;
    std::string value; // Broadcast / BackdropSwitch の名前。Clone は空。

    SpawnKind() = default;
    SpawnKind(Kind k, std::string v = {}) : kind(k), value(std::move(v)) {}

    static SpawnKind broadcast(std::string v) { return SpawnKind(Kind::Broadcast, std::move(v)); }
    static SpawnKind Broadcast(std::string v) { return broadcast(std::move(v)); }
    static SpawnKind backdropSwitch(std::string v) { return SpawnKind(Kind::BackdropSwitch, std::move(v)); }
    static SpawnKind BackdropSwitch(std::string v) { return backdropSwitch(std::move(v)); }
    static SpawnKind clone() { return SpawnKind(Kind::Clone); }
    static SpawnKind Clone() { return clone(); }

    const char* kindName() const;

    bool operator==(const SpawnKind& o) const { return kind == o.kind && value == o.value; }
    bool operator!=(const SpawnKind& o) const { return !(*this == o); }
};

const char* spawnKindName(SpawnKind::Kind kind);
std::optional<SpawnKind::Kind> spawnKindFromName(std::string_view name);
inline const char* SpawnKind::kindName() const { return spawnKindName(kind); }

/// あるスクリプトが別スクリプトの hat を起動する向き付き辺。
struct SpawnEdge {
    union {
        size_t fromScript;
        size_t from_script;
    };
    union {
        size_t toScript;
        size_t to_script;
    };
    SpawnKind kind;

    SpawnEdge() : fromScript(0), toScript(0), kind() {}
    SpawnEdge(size_t from, size_t to, SpawnKind k)
        : fromScript(from), toScript(to), kind(std::move(k)) {}

    bool operator==(const SpawnEdge& o) const {
        return fromScript == o.fromScript && toScript == o.toScript && kind == o.kind;
    }
    bool operator!=(const SpawnEdge& o) const { return !(*this == o); }
};

/// 無向競合辺 (a, b)（a < b）と、競合の原因になったメモリキー集合。
/// keys は Bernstein 交集合を MemKey 順に並べたもの（unsafe だけが理由なら空）。
struct ConflictEdge {
    size_t a = 0;
    size_t b = 0;
    std::vector<MemKey> keys;

    bool operator==(const ConflictEdge& o) const {
        return a == o.a && b == o.b && keys == o.keys;
    }
    bool operator!=(const ConflictEdge& o) const { return !(*this == o); }
};

/// モジュールのスクリプト依存・競合・spawn グラフ。
struct DependencyGraph {
    std::vector<ScriptSummary> scripts;
    /// 無向競合辺（a < b）。
    std::vector<ConflictEdge> conflicts;
    /// scripts の連結成分（別グループ同士は互いに独立）。
    std::vector<std::vector<size_t>> parallel_groups;
    /// 向き付きイベント起動辺（broadcast / backdrop switch / clone）。
    std::vector<SpawnEdge> spawn_edges;

    /// Graphviz DOT（スクリプト、競合辺、spawn 辺）。
    std::string toDot() const;
    std::string to_dot() const { return toDot(); }
    std::string toDOT() const { return toDot(); }

    bool operator==(const DependencyGraph& o) const {
        return scripts == o.scripts && conflicts == o.conflicts &&
               parallel_groups == o.parallel_groups && spawn_edges == o.spawn_edges;
    }
    bool operator!=(const DependencyGraph& o) const { return !(*this == o); }
};

/// Rust `analyze_dependencies` の移植。
DependencyGraph analyzeDependencies(const Module& module);
inline DependencyGraph analyze_dependencies(const Module& module) { return analyzeDependencies(module); }

/// Rust serde (`xyo-mir deps`) と同じ JSON 形式へ変換する。
/// conflicts は Rust どおり [a, b] の組配列で出す（keys は JSON 化しない）、
/// 空の notes / spawn_edges は省略する。
JsonValue dependencyGraphToJson(const DependencyGraph& graph);
JsonValue memKeyToJson(const MemKey& key);
JsonValue spawnKindToJson(const SpawnKind& kind);

// ---------- 汎用グラフ部品（xyo-cpp 側の deps からも再利用する） ----------

/// Union-Find（union は小さい根へ寄せるので根の決まり方が決定的）。
struct UnionFind {
    mutable std::vector<size_t> parent;

    UnionFind() = default;
    explicit UnionFind(size_t n) : parent(n) {
        for (size_t i = 0; i < n; ++i) parent[i] = i;
    }

    void init(size_t n) {
        parent.resize(n);
        for (size_t i = 0; i < n; ++i) parent[i] = i;
    }
    size_t size() const { return parent.size(); }
    bool empty() const { return parent.empty(); }

    size_t find(size_t x) const {
        if (x >= parent.size()) return x;
        size_t root = x;
        while (parent[root] != root) root = parent[root];
        while (parent[x] != x) {
            size_t next = parent[x];
            parent[x] = root;
            x = next;
        }
        return root;
    }
    size_t find(size_t x) { return static_cast<const UnionFind*>(this)->find(x); }

    void unite(size_t a, size_t b) {
        if (a >= parent.size() || b >= parent.size()) return;
        size_t ra = find(a);
        size_t rb = find(b);
        if (ra != rb) {
            if (ra < rb) parent[rb] = ra;
            else parent[ra] = rb;
        }
    }
    void merge(size_t a, size_t b) { unite(a, b); }
    void join(size_t a, size_t b) { unite(a, b); }

    bool same(size_t a, size_t b) const { return find(a) == find(b); }

    /// 現在の成分を、要素順・成分順とも昇順にそろえて返す。
    std::vector<std::vector<size_t>> components() const;
};

/// 対称な無向競合グラフ。adj[i] には i と競合する頂点が昇順に並ぶ（自己辺なし）。
struct ConflictGraph {
    size_t n = 0;
    std::vector<std::vector<size_t>> adj;

    /// 連結成分（各成分内・成分間とも昇順）。
    std::vector<std::vector<size_t>> groups() const;

    bool conflicts(size_t a, size_t b) const {
        if (a >= adj.size()) return false;
        for (size_t v : adj[a]) {
            if (v == b) return true;
        }
        return false;
    }
};

/// conflictsFn(i, j)（i < j）で競合を判定するグラフを組み立てる。
ConflictGraph buildConflictGraph(size_t n, const std::function<bool(size_t, size_t)>& conflictsFn);

/// Graphviz DOT。label は names[i]（無ければ頂点番号）。辺は i < j で一度ずつ出す。
std::string conflictGraphToDot(const ConflictGraph& graph, const std::vector<std::string>& names);

/// Graphviz DOT（ラベル付き digraph 形式、`xyo analyze --dot` 互換）。
std::string conflictGraphToLabeledDigraphDot(
    const ConflictGraph& graph,
    const std::vector<std::string>& names,
    const std::vector<std::pair<size_t, size_t>>& edges,
    const std::vector<std::string>& edgeLabels,
    std::string_view graphName = "deps");

} // namespace xyo::mir::analysis

namespace std {

template <>
struct hash<xyo::mir::analysis::MemKey> {
    size_t operator()(const xyo::mir::analysis::MemKey& k) const noexcept {
        return xyo::mir::analysis::MemKeyHash{}(k);
    }
};

} // namespace std
