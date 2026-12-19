// xyo-fmt: ゼロコピー JSON スキャナ＋バイトパッチによる超高速フォーマット経路。
// DOM（std::map / JsonValue）を一切構築せず、project.json を 1 パス走査して
// x / y 座標のバイト範囲だけを外科的にパッチする。
#pragma once

#include "xyo_fmt/sb3_format.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::fmt::fast {

constexpr double kBlockBaseWidth = 160.0;
constexpr double kBlockStackHeight = 48.0;
constexpr double kBlockHatHeight = 64.0;
constexpr double kBlockProcDefHeight = 72.0;
constexpr double kCBlockMinInnerHeight = 32.0;
constexpr double kCBlockFooterHeight = 24.0;
constexpr double kEBlockMiddleHeight = 32.0;
constexpr double kCBlockIndent = 16.0;
constexpr double kCoordEpsilon = 1e-6;

inline double snapToGrid(double v, double grid) {
    if (grid <= 0.0) return std::round(v);
    return std::round(v / grid) * grid;
}

inline bool isHatOpcodeFast(std::string_view op) {
    if (op == "event_whenflagclicked" ||
        op == "event_whenkeypressed" ||
        op == "event_whenthisspriteclicked" ||
        op == "event_whenstageclicked" ||
        op == "event_whenbackdropswitchesto" ||
        op == "event_whengreaterthan" ||
        op == "event_whenbroadcastreceived" ||
        op == "control_start_as_clone" ||
        op == "procedures_definition") {
        return true;
    }
    return op.find("_when") != std::string_view::npos;
}

inline int hatCategoryFast(std::string_view op) {
    if (op == "event_whenflagclicked") return 0;
    if (op.rfind("event_", 0) == 0) return 1;
    if (op == "control_start_as_clone") return 2;
    if (op == "procedures_definition") return 3;
    if (isHatOpcodeFast(op)) return 4;
    return 5;
}

struct JsonScanner {
    const char* data;
    size_t size;
    size_t pos = 0;

    inline void skipWs() {
        while (pos < size) {
            unsigned char c = static_cast<unsigned char>(data[pos]);
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos;
            else break;
        }
    }

    inline bool consume(char ch) {
        skipWs();
        if (pos < size && data[pos] == ch) {
            ++pos;
            return true;
        }
        return false;
    }

    // 引用符の内側をゼロコピー string_view で返す（エスケープ無しを高速走査）
    inline bool parseStringView(std::string_view& out) {
        skipWs();
        if (pos >= size || data[pos] != '"') return false;
        ++pos;
        size_t start = pos;
        while (pos < size) {
            char c = data[pos];
            if (c == '"') {
                out = std::string_view(data + start, pos - start);
                ++pos;
                return true;
            }
            if (c == '\\') {
                pos += 2;
                continue;
            }
            ++pos;
        }
        return false;
    }

    inline bool parseNumber(double& out, size_t& startPos, size_t& endPos) {
        skipWs();
        startPos = pos;
        if (pos >= size) return false;
        char c = data[pos];
        if (c != '-' && (c < '0' || c > '9')) return false;
        if (c == '-') ++pos;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') ++pos;
        bool isFloat = false;
        if (pos < size && data[pos] == '.') {
            isFloat = true;
            ++pos;
            while (pos < size && data[pos] >= '0' && data[pos] <= '9') ++pos;
        }
        if (pos < size && (data[pos] == 'e' || data[pos] == 'E')) {
            isFloat = true;
            ++pos;
            if (pos < size && (data[pos] == '+' || data[pos] == '-')) ++pos;
            while (pos < size && data[pos] >= '0' && data[pos] <= '9') ++pos;
        }
        endPos = pos;
        if (!isFloat) {
            int64_t iv = 0;
            auto r = std::from_chars(data + startPos, data + endPos, iv);
            if (r.ec == std::errc{}) {
                out = static_cast<double>(iv);
                return true;
            }
        }
        // float fallback
        char buf[64];
        size_t len = endPos - startPos;
        if (len < sizeof(buf)) {
            std::memcpy(buf, data + startPos, len);
            buf[len] = '\0';
            out = std::strtod(buf, nullptr);
            return true;
        }
        out = 0.0;
        return true;
    }

    inline bool parseBool(bool& out) {
        skipWs();
        if (pos + 4 <= size && std::memcmp(data + pos, "true", 4) == 0) {
            pos += 4;
            out = true;
            return true;
        }
        if (pos + 5 <= size && std::memcmp(data + pos, "false", 5) == 0) {
            pos += 5;
            out = false;
            return true;
        }
        return false;
    }

    // 任意の JSON 値を高速スキップ
    bool skipValue() {
        skipWs();
        if (pos >= size) return false;
        char c = data[pos];
        if (c == '"') {
            ++pos;
            while (pos < size) {
                char ch = data[pos++];
                if (ch == '"') return true;
                if (ch == '\\' && pos < size) ++pos;
            }
            return false;
        }
        if (c == '{' || c == '[') {
            int depth = 1;
            ++pos;
            while (pos < size && depth > 0) {
                char ch = data[pos++];
                if (ch == '"') {
                    while (pos < size) {
                        char sc = data[pos++];
                        if (sc == '"') break;
                        if (sc == '\\' && pos < size) ++pos;
                    }
                } else if (ch == '{' || ch == '[') {
                    ++depth;
                } else if (ch == '}' || ch == ']') {
                    --depth;
                }
            }
            return depth == 0;
        }
        // number / true / false / null
        while (pos < size) {
            char ch = data[pos];
            if (ch == ',' || ch == '}' || ch == ']' ||
                ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                break;
            }
            ++pos;
        }
        return true;
    }
};

struct BytePatch {
    size_t start;
    size_t end;
    int64_t intVal;
};

struct FastBlock {
    std::string_view id;
    std::string_view opcode;
    std::string_view next;
    std::string_view substack;
    std::string_view substack2;
    uint32_t childStart = 0;
    uint32_t childCount = 0;
    double x = 0.0;
    double y = 0.0;
    size_t xStart = 0, xEnd = 0;
    size_t yStart = 0, yEnd = 0;
    double estWidth = kBlockBaseWidth;
    bool topLevel = false;
    bool shadow = false;
    bool hasX = false;
    bool hasY = false;
};

struct FastComment {
    std::string_view id;
    std::string_view blockId;
    double x = 0.0;
    double y = 0.0;
    double height = 200.0;
    size_t xStart = 0, xEnd = 0;
    size_t yStart = 0, yEnd = 0;
    bool hasX = false;
    bool hasY = false;
};

struct FastScript {
    uint32_t blockIdx;
    double x, y;
    double width, height;
    int category;
};

struct FastColumn {
    double maxRight = 0.0;
    std::vector<uint32_t> indices;
};

// 1 ターゲットの "blocks" / "comments" をゼロコピー走査してパッチを生成する。
// 構造が想定外（topLevel に x/y が欠落等）の場合は false を返して DOM 経路へフォールバックさせる。
inline bool tryFormatProjectJsonFast(std::string_view jsonText,
                                     const FormatOptions& opts,
                                     FormatJsonResult& outRes) {
    JsonScanner sc{jsonText.data(), jsonText.size(), 0};
    if (!sc.consume('{')) return false;

    std::vector<BytePatch> patches;
    patches.reserve(256);

    bool foundTargets = false;

    // ターゲット間で再利用する作業バッファ
    std::vector<FastBlock> blocks;
    std::vector<std::string_view> childPool;
    std::vector<FastComment> comments;
    std::unordered_map<std::string_view, uint32_t> idToIdx;
    std::vector<uint32_t> visitStamp;
    uint32_t curStamp = 1;

    while (true) {
        sc.skipWs();
        if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
            ++sc.pos;
            break;
        }
        std::string_view rootKey;
        if (!sc.parseStringView(rootKey) || !sc.consume(':')) return false;

        if (rootKey == "targets") {
            foundTargets = true;
            if (!sc.consume('[')) return false;

            while (true) {
                sc.skipWs();
                if (sc.pos < sc.size && sc.data[sc.pos] == ']') {
                    ++sc.pos;
                    break;
                }
                if (!sc.consume('{')) return false;

                blocks.clear();
                childPool.clear();
                comments.clear();
                idToIdx.clear();
                std::string_view targetName;

                while (true) {
                    sc.skipWs();
                    if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                        ++sc.pos;
                        break;
                    }
                    std::string_view tkey;
                    if (!sc.parseStringView(tkey) || !sc.consume(':')) return false;

                    if (tkey == "name") {
                        if (!sc.parseStringView(targetName)) return false;
                    } else if (tkey == "blocks") {
                        if (!sc.consume('{')) return false;
                        while (true) {
                            sc.skipWs();
                            if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                                ++sc.pos;
                                break;
                            }
                            std::string_view bid;
                            if (!sc.parseStringView(bid) || !sc.consume(':')) return false;
                            sc.skipWs();
                            if (sc.pos >= sc.size) return false;
                            if (sc.data[sc.pos] != '{') {
                                // トップレベル変数配列 [12, ...] 等はスキップ
                                if (!sc.skipValue()) return false;
                            } else {
                                ++sc.pos; // '{'
                                FastBlock fb;
                                fb.id = bid;
                                fb.childStart = static_cast<uint32_t>(childPool.size());

                                while (true) {
                                    sc.skipWs();
                                    if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                                        ++sc.pos;
                                        break;
                                    }
                                    std::string_view bkey;
                                    if (!sc.parseStringView(bkey) || !sc.consume(':')) return false;

                                    if (bkey == "opcode") {
                                        if (!sc.parseStringView(fb.opcode)) return false;
                                        size_t us = fb.opcode.find('_');
                                        size_t ll = (us != std::string_view::npos) ? (fb.opcode.size() - us - 1) : fb.opcode.size();
                                        fb.estWidth = std::max(fb.estWidth, 64.0 + static_cast<double>(ll) * 5.0);
                                    } else if (bkey == "next") {
                                        sc.skipWs();
                                        if (sc.pos < sc.size && sc.data[sc.pos] == '"') {
                                            if (!sc.parseStringView(fb.next)) return false;
                                        } else {
                                            if (!sc.skipValue()) return false;
                                        }
                                    } else if (bkey == "topLevel") {
                                        if (!sc.parseBool(fb.topLevel)) return false;
                                    } else if (bkey == "shadow") {
                                        if (!sc.parseBool(fb.shadow)) return false;
                                    } else if (bkey == "x") {
                                        if (!sc.parseNumber(fb.x, fb.xStart, fb.xEnd)) return false;
                                        fb.hasX = true;
                                    } else if (bkey == "y") {
                                        if (!sc.parseNumber(fb.y, fb.yStart, fb.yEnd)) return false;
                                        fb.hasY = true;
                                    } else if (bkey == "inputs") {
                                        if (!sc.consume('{')) return false;
                                        while (true) {
                                            sc.skipWs();
                                            if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                                                ++sc.pos;
                                                break;
                                            }
                                            std::string_view ikey;
                                            if (!sc.parseStringView(ikey) || !sc.consume(':')) return false;
                                            if (!sc.consume('[')) {
                                                if (!sc.skipValue()) return false;
                                            } else {
                                                int elemIdx = 0;
                                                while (true) {
                                                    sc.skipWs();
                                                    if (sc.pos < sc.size && sc.data[sc.pos] == ']') {
                                                        ++sc.pos;
                                                        break;
                                                    }
                                                    if ((elemIdx == 1 || elemIdx == 2) && sc.pos < sc.size && sc.data[sc.pos] == '"') {
                                                        std::string_view refId;
                                                        if (!sc.parseStringView(refId)) return false;
                                                        if (!refId.empty()) {
                                                            if (elemIdx == 1 && ikey == "SUBSTACK") fb.substack = refId;
                                                            else if (elemIdx == 1 && ikey == "SUBSTACK2") fb.substack2 = refId;
                                                            childPool.push_back(refId);
                                                        }
                                                    } else {
                                                        if (!sc.skipValue()) return false;
                                                    }
                                                    ++elemIdx;
                                                    sc.skipWs();
                                                    if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                                                }
                                                if (ikey != "SUBSTACK" && ikey != "SUBSTACK2") {
                                                    fb.estWidth += 64.0;
                                                }
                                            }
                                            sc.skipWs();
                                            if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                                        }
                                    } else {
                                        if (!sc.skipValue()) return false;
                                    }
                                    sc.skipWs();
                                    if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                                }
                                fb.childCount = static_cast<uint32_t>(childPool.size()) - fb.childStart;
                                uint32_t idx = static_cast<uint32_t>(blocks.size());
                                blocks.push_back(fb);
                                idToIdx.emplace(fb.id, idx);
                            }
                            sc.skipWs();
                            if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                        }
                    } else if (tkey == "comments") {
                        if (!sc.consume('{')) return false;
                        while (true) {
                            sc.skipWs();
                            if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                                ++sc.pos;
                                break;
                            }
                            std::string_view cid;
                            if (!sc.parseStringView(cid) || !sc.consume(':')) return false;
                            if (!sc.consume('{')) {
                                if (!sc.skipValue()) return false;
                            } else {
                                FastComment fc;
                                fc.id = cid;
                                while (true) {
                                    sc.skipWs();
                                    if (sc.pos < sc.size && sc.data[sc.pos] == '}') {
                                        ++sc.pos;
                                        break;
                                    }
                                    std::string_view ckey;
                                    if (!sc.parseStringView(ckey) || !sc.consume(':')) return false;
                                    if (ckey == "blockId") {
                                        sc.skipWs();
                                        if (sc.pos < sc.size && sc.data[sc.pos] == '"') {
                                            if (!sc.parseStringView(fc.blockId)) return false;
                                        } else {
                                            if (!sc.skipValue()) return false;
                                        }
                                    } else if (ckey == "x") {
                                        if (!sc.parseNumber(fc.x, fc.xStart, fc.xEnd)) return false;
                                        fc.hasX = true;
                                    } else if (ckey == "y") {
                                        if (!sc.parseNumber(fc.y, fc.yStart, fc.yEnd)) return false;
                                        fc.hasY = true;
                                    } else if (ckey == "height") {
                                        size_t hs, he;
                                        if (!sc.parseNumber(fc.height, hs, he)) return false;
                                    } else {
                                        if (!sc.skipValue()) return false;
                                    }
                                    sc.skipWs();
                                    if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                                }
                                comments.push_back(fc);
                            }
                            sc.skipWs();
                            if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                        }
                    } else {
                        if (!sc.skipValue()) return false;
                    }
                    sc.skipWs();
                    if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
                }

                // --- 1 ターゲットのレイアウト計算（フラット配列上で O(N log N)） ---
                TargetFormatStats tstats;
                tstats.targetName = std::string(targetName);

                if (visitStamp.size() < blocks.size()) visitStamp.resize(blocks.size(), 0);

                std::vector<FastScript> scripts;
                scripts.reserve(blocks.size() / 2 + 1);

                // スタック境界の高速推定ラムダ
                auto estimateBounds = [&](auto& self, uint32_t startIdx, uint32_t stamp,
                                          double indent, int depth) -> std::pair<double, double> {
                    double maxW = 0.0, totalH = 0.0;
                    if (depth > 64) return {maxW, totalH};
                    uint32_t cur = startIdx;
                    while (cur < blocks.size()) {
                        if (visitStamp[cur] == stamp) break;
                        visitStamp[cur] = stamp;
                        const auto& b = blocks[cur];
                        maxW = std::max(maxW, indent + std::min(b.estWidth, 1200.0));

                        bool isE = !b.substack2.empty() || b.opcode == "control_if_else";
                        bool isC = !b.substack.empty() || b.opcode == "control_repeat" ||
                                   b.opcode == "control_forever" || b.opcode == "control_if" ||
                                   b.opcode == "control_repeat_until" || b.opcode == "control_while" ||
                                   b.opcode == "control_for_each";

                        if (b.opcode == "procedures_definition") {
                            totalH += kBlockProcDefHeight;
                        } else if (isHatOpcodeFast(b.opcode)) {
                            totalH += kBlockHatHeight;
                        } else if (isE) {
                            double h1 = kCBlockMinInnerHeight, h2 = kCBlockMinInnerHeight;
                            if (!b.substack.empty()) {
                                auto it = idToIdx.find(b.substack);
                                if (it != idToIdx.end()) {
                                    auto [w1, hh1] = self(self, it->second, stamp, indent + kCBlockIndent, depth + 1);
                                    maxW = std::max(maxW, w1);
                                    h1 = std::max(h1, hh1);
                                }
                            }
                            if (!b.substack2.empty()) {
                                auto it = idToIdx.find(b.substack2);
                                if (it != idToIdx.end()) {
                                    auto [w2, hh2] = self(self, it->second, stamp, indent + kCBlockIndent, depth + 1);
                                    maxW = std::max(maxW, w2);
                                    h2 = std::max(h2, hh2);
                                }
                            }
                            totalH += kBlockStackHeight + h1 + kEBlockMiddleHeight + h2 + kCBlockFooterHeight;
                        } else if (isC) {
                            double h1 = kCBlockMinInnerHeight;
                            if (!b.substack.empty()) {
                                auto it = idToIdx.find(b.substack);
                                if (it != idToIdx.end()) {
                                    auto [w1, hh1] = self(self, it->second, stamp, indent + kCBlockIndent, depth + 1);
                                    maxW = std::max(maxW, w1);
                                    h1 = std::max(h1, hh1);
                                }
                            }
                            totalH += kBlockStackHeight + h1 + kCBlockFooterHeight;
                        } else {
                            totalH += kBlockStackHeight;
                        }

                        if (b.next.empty()) break;
                        auto itN = idToIdx.find(b.next);
                        if (itN == idToIdx.end()) break;
                        cur = itN->second;
                    }
                    if (maxW <= 0.0) maxW = kBlockBaseWidth;
                    if (totalH <= 0.0) totalH = kBlockStackHeight;
                    return {maxW, totalH};
                };

                for (uint32_t i = 0; i < blocks.size(); ++i) {
                    const auto& b = blocks[i];
                    if (!b.topLevel || b.shadow) continue;
                    if (!b.hasX || !b.hasY) return false; // x/y 欠落は DOM 経路へ
                    if (!isHatOpcodeFast(b.opcode)) tstats.orphansFound++;
                    ++curStamp;
                    auto [w, h] = estimateBounds(estimateBounds, i, curStamp, 0.0, 0);
                    scripts.push_back(FastScript{i, b.x, b.y, w, h, hatCategoryFast(b.opcode)});
                }

                tstats.scriptsTotal = scripts.size();
                if (!scripts.empty()) {
                    std::vector<FastColumn> columns;
                    if (opts.mode == LayoutMode::SingleColumn) {
                        FastColumn col;
                        col.indices.resize(scripts.size());
                        for (uint32_t i = 0; i < scripts.size(); ++i) col.indices[i] = i;
                        std::sort(col.indices.begin(), col.indices.end(), [&](uint32_t a, uint32_t b) {
                            if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
                            if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
                            return blocks[scripts[a].blockIdx].id < blocks[scripts[b].blockIdx].id;
                        });
                        columns.push_back(std::move(col));
                    } else if (opts.mode == LayoutMode::ByCategory) {
                        std::vector<FastColumn> buckets(6);
                        for (uint32_t i = 0; i < scripts.size(); ++i) {
                            int cat = std::clamp(scripts[i].category, 0, 5);
                            buckets[static_cast<size_t>(cat)].indices.push_back(i);
                        }
                        for (auto& b : buckets) {
                            if (b.indices.empty()) continue;
                            std::sort(b.indices.begin(), b.indices.end(), [&](uint32_t a, uint32_t bb) {
                                if (scripts[a].y != scripts[bb].y) return scripts[a].y < scripts[bb].y;
                                if (scripts[a].x != scripts[bb].x) return scripts[a].x < scripts[bb].x;
                                return blocks[scripts[a].blockIdx].id < blocks[scripts[bb].blockIdx].id;
                            });
                            columns.push_back(std::move(b));
                        }
                    } else {
                        std::vector<uint32_t> order(scripts.size());
                        for (uint32_t i = 0; i < scripts.size(); ++i) order[i] = i;
                        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
                            if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
                            if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
                            return blocks[scripts[a].blockIdx].id < blocks[scripts[b].blockIdx].id;
                        });
                        for (uint32_t idx : order) {
                            const auto& s = scripts[idx];
                            if (columns.empty() || s.x > columns.back().maxRight + opts.columnOverlapTolerance) {
                                FastColumn col;
                                col.maxRight = s.x + s.width;
                                col.indices.push_back(idx);
                                columns.push_back(std::move(col));
                            } else {
                                columns.back().indices.push_back(idx);
                                columns.back().maxRight = std::max(columns.back().maxRight, s.x + s.width);
                            }
                        }
                        for (auto& col : columns) {
                            std::sort(col.indices.begin(), col.indices.end(), [&](uint32_t a, uint32_t b) {
                                if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
                                if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
                                return blocks[scripts[a].blockIdx].id < blocks[scripts[b].blockIdx].id;
                            });
                        }
                    }

                    tstats.columnsCreated = columns.size();

                    // コメント追従が必要なときだけブロック→移動量配列を構築
                    bool needCommentDelta = opts.shiftAttachedComments && !comments.empty();
                    std::vector<std::pair<double, double>> blockDelta;
                    std::vector<uint8_t> hasDelta;
                    if (needCommentDelta) {
                        blockDelta.resize(blocks.size());
                        hasDelta.assign(blocks.size(), 0);
                    }
                    std::vector<uint32_t> dfsStack;

                    double cursorX = snapToGrid(opts.startX, opts.gridSize);
                    for (const auto& col : columns) {
                        double cursorY = snapToGrid(opts.startY, opts.gridSize);
                        double colMaxWidth = 0.0;
                        for (uint32_t idx : col.indices) {
                            const auto& s = scripts[idx];
                            const double newX = snapToGrid(cursorX, opts.gridSize);
                            const double newY = snapToGrid(cursorY, opts.gridSize);
                            const double dx = newX - s.x;
                            const double dy = newY - s.y;

                            if (std::fabs(dx) > kCoordEpsilon || std::fabs(dy) > kCoordEpsilon) {
                                const auto& b = blocks[s.blockIdx];
                                patches.push_back(BytePatch{b.xStart, b.xEnd, static_cast<int64_t>(std::llround(newX))});
                                patches.push_back(BytePatch{b.yStart, b.yEnd, static_cast<int64_t>(std::llround(newY))});
                                tstats.scriptsMoved++;
                                outRes.stats.changed = true;

                                if (needCommentDelta) {
                                    dfsStack.clear();
                                    dfsStack.push_back(s.blockIdx);
                                    while (!dfsStack.empty()) {
                                        uint32_t u = dfsStack.back();
                                        dfsStack.pop_back();
                                        if (hasDelta[u]) continue;
                                        hasDelta[u] = 1;
                                        blockDelta[u] = {dx, dy};
                                        const auto& ub = blocks[u];
                                        if (!ub.next.empty()) {
                                            auto it = idToIdx.find(ub.next);
                                            if (it != idToIdx.end()) dfsStack.push_back(it->second);
                                        }
                                        for (uint32_t ci = 0; ci < ub.childCount; ++ci) {
                                            auto it = idToIdx.find(childPool[ub.childStart + ci]);
                                            if (it != idToIdx.end()) dfsStack.push_back(it->second);
                                        }
                                    }
                                }
                            }

                            colMaxWidth = std::max(colMaxWidth, s.width);
                            cursorY = snapToGrid(newY + s.height + opts.rowGap, opts.gridSize);
                            if (cursorY <= newY + s.height) {
                                cursorY += (opts.gridSize > 0.0 ? opts.gridSize : opts.rowGap);
                            }
                        }
                        double nextX = snapToGrid(cursorX + colMaxWidth + opts.columnGap, opts.gridSize);
                        if (nextX <= cursorX + colMaxWidth) {
                            nextX += (opts.gridSize > 0.0 ? opts.gridSize : opts.columnGap);
                        }
                        cursorX = nextX;
                    }

                    if (needCommentDelta) {
                        for (const auto& fc : comments) {
                            if (fc.blockId.empty()) continue;
                            auto it = idToIdx.find(fc.blockId);
                            if (it == idToIdx.end() || !hasDelta[it->second]) continue;
                            auto [dx, dy] = blockDelta[it->second];
                            if (fc.hasX) {
                                patches.push_back(BytePatch{fc.xStart, fc.xEnd, static_cast<int64_t>(std::llround(fc.x + dx))});
                            }
                            if (fc.hasY) {
                                patches.push_back(BytePatch{fc.yStart, fc.yEnd, static_cast<int64_t>(std::llround(fc.y + dy))});
                            }
                            tstats.commentsShifted++;
                        }
                    }

                    if (opts.alignFloatingComments && !comments.empty()) {
                        std::vector<uint32_t> fids;
                        for (uint32_t i = 0; i < comments.size(); ++i) {
                            if (comments[i].blockId.empty() && comments[i].hasX && comments[i].hasY) {
                                fids.push_back(i);
                            }
                        }
                        std::sort(fids.begin(), fids.end(), [&](uint32_t a, uint32_t b) {
                            if (comments[a].y != comments[b].y) return comments[a].y < comments[b].y;
                            return comments[a].id < comments[b].id;
                        });
                        double cy = snapToGrid(opts.startY, opts.gridSize);
                        double cx = snapToGrid(cursorX, opts.gridSize);
                        for (uint32_t fi : fids) {
                            const auto& fc = comments[fi];
                            double h = fc.height > 0.0 ? fc.height : 200.0;
                            if (std::fabs(cx - fc.x) > kCoordEpsilon || std::fabs(cy - fc.y) > kCoordEpsilon) {
                                patches.push_back(BytePatch{fc.xStart, fc.xEnd, static_cast<int64_t>(std::llround(cx))});
                                patches.push_back(BytePatch{fc.yStart, fc.yEnd, static_cast<int64_t>(std::llround(cy))});
                                tstats.commentsShifted++;
                                outRes.stats.changed = true;
                            }
                            cy = snapToGrid(cy + h + opts.rowGap, opts.gridSize);
                        }
                    }
                }

                outRes.stats.targetsProcessed++;
                outRes.stats.scriptsTotal += tstats.scriptsTotal;
                outRes.stats.scriptsMoved += tstats.scriptsMoved;
                outRes.stats.columnsTotal += tstats.columnsCreated;
                outRes.stats.orphansFound += tstats.orphansFound;
                outRes.stats.commentsShifted += tstats.commentsShifted;
                outRes.stats.targets.push_back(std::move(tstats));

                sc.skipWs();
                if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
            }
        } else {
            if (!sc.skipValue()) return false;
        }
        sc.skipWs();
        if (sc.pos < sc.size && sc.data[sc.pos] == ',') ++sc.pos;
    }

    if (!foundTargets) return false;

    // パッチ適用（memcpy で未変更領域を一括コピー）
    if (patches.empty()) {
        outRes.json.assign(jsonText.data(), jsonText.size());
        outRes.ok = true;
        return true;
    }

    std::sort(patches.begin(), patches.end(), [](const BytePatch& a, const BytePatch& b) {
        return a.start < b.start;
    });

    outRes.json.clear();
    outRes.json.reserve(jsonText.size() + patches.size() * 4);
    size_t cursor = 0;
    char numBuf[32];
    for (const auto& p : patches) {
        if (p.start > cursor) {
            outRes.json.append(jsonText.data() + cursor, p.start - cursor);
        }
        auto r = std::to_chars(numBuf, numBuf + sizeof(numBuf), p.intVal);
        outRes.json.append(numBuf, static_cast<size_t>(r.ptr - numBuf));
        cursor = p.end;
    }
    if (cursor < jsonText.size()) {
        outRes.json.append(jsonText.data() + cursor, jsonText.size() - cursor);
    }

    outRes.ok = true;
    return true;
}

} // namespace xyo::fmt::fast
