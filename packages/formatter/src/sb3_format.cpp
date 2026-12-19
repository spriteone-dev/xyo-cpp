// xyo-fmt: TurboWarp「きれいにする+」(Clean up Blocks +) 互換フォーマッタ実装。
#include "xyo_fmt/sb3_format.hpp"
#include "fast_format.hpp"
#include "fileio_shim.hpp"

#include "xyo_mir/json.hpp"
#include "xyo_mir/zip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::fmt {
namespace {

using xyo::mir::JsonArray;
using xyo::mir::JsonObject;
using xyo::mir::JsonValue;
using xyo::mir::ZipReader;
using xyo::mir::ZipWriter;

constexpr double kBlockBaseWidth = 160.0;
constexpr double kBlockStackHeight = 48.0;
constexpr double kBlockHatHeight = 64.0;
constexpr double kBlockProcDefHeight = 72.0;
constexpr double kCBlockMinInnerHeight = 32.0;
constexpr double kCBlockFooterHeight = 24.0;
constexpr double kEBlockMiddleHeight = 32.0;
constexpr double kCBlockIndent = 16.0;
constexpr double kCharWidth = 7.5;
constexpr double kInputPadding = 32.0;
constexpr double kCoordEpsilon = 1e-6;

inline double snapToGrid(double v, double grid) {
    if (grid <= 0.0) return std::round(v);
    return std::round(v / grid) * grid;
}

bool isHatOpcode(std::string_view op) {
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
    // 拡張機能のハットブロック（例: videoSensing_whenMotionGreaterThan, makeymakey_whenMakeyKeyPressed）
    if (op.find("_when") != std::string_view::npos) return true;
    return false;
}

int hatCategory(std::string_view op) {
    if (op == "event_whenflagclicked") return 0;
    if (op.rfind("event_", 0) == 0) return 1;
    if (op == "control_start_as_clone") return 2;
    if (op == "procedures_definition") return 3;
    if (isHatOpcode(op)) return 4;
    return 5; // orphan / non-hat
}

// ブロックの inputs 配列から子ブロック ID を抽出する。
// SB3 input 形式: [shadowStatus, value, ?obscuredShadow]
// value / obscuredShadow が文字列ならブロック ID。
void extractInputBlockIds(const JsonValue& inputVal, std::vector<std::string>& out) {
    if (!inputVal.isArray()) return;
    const auto& arr = inputVal.asArray();
    for (size_t i = 1; i < arr.size() && i <= 2; ++i) {
        if (arr[i].isString() && !arr[i].asString().empty()) {
            out.push_back(arr[i].asString());
        }
    }
}

// ブロックの SUBSTACK / SUBSTACK2 入力から先頭ブロック ID を取得する。
std::string getSubstackId(const JsonObject& blockObj, const char* key) {
    auto itIn = blockObj.find("inputs");
    if (itIn == blockObj.end() || !itIn->second.isObject()) return {};
    const auto& inputs = itIn->second.asObject();
    auto it = inputs.find(key);
    if (it == inputs.end() || !it->second.isArray()) return {};
    const auto& arr = it->second.asArray();
    if (arr.size() >= 2 && arr[1].isString()) return arr[1].asString();
    return {};
}

// 1 ブロックの式幅（レポータ/フィールド込み）を推定する。
double estimateExprWidth(const JsonObject& blocks, const std::string& id,
                         std::unordered_set<std::string>& visited, int depth) {
    if (depth > 32 || id.empty() || !visited.insert(id).second) return 60.0;
    auto it = blocks.find(id);
    if (it == blocks.end() || !it->second.isObject()) return 60.0;
    const auto& obj = it->second.asObject();

    double w = 64.0;
    if (auto itOp = obj.find("opcode"); itOp != obj.end() && itOp->second.isString()) {
        const auto& op = itOp->second.asString();
        // opcode 名のアンダースコア以降をラベル長の下限目安に使う
        size_t us = op.find('_');
        size_t labelLen = (us != std::string::npos) ? (op.size() - us - 1) : op.size();
        w = std::max(w, 40.0 + static_cast<double>(labelLen) * 5.0);
    }

    if (auto itFields = obj.find("fields"); itFields != obj.end() && itFields->second.isObject()) {
        for (const auto& [fk, fv] : itFields->second.asObject()) {
            (void)fk;
            if (fv.isArray() && !fv.asArray().empty() && fv.asArray()[0].isString()) {
                w += 24.0 + static_cast<double>(fv.asArray()[0].asString().size()) * kCharWidth;
            }
        }
    }

    if (auto itInputs = obj.find("inputs"); itInputs != obj.end() && itInputs->second.isObject()) {
        for (const auto& [ik, iv] : itInputs->second.asObject()) {
            if (ik == "SUBSTACK" || ik == "SUBSTACK2") continue;
            if (!iv.isArray()) continue;
            const auto& arr = iv.asArray();
            if (arr.size() >= 2) {
                if (arr[1].isString()) {
                    w += kInputPadding + estimateExprWidth(blocks, arr[1].asString(), visited, depth + 1);
                } else if (arr[1].isArray() && arr[1].asArray().size() >= 2 && arr[1].asArray()[1].isString()) {
                    w += kInputPadding + static_cast<double>(arr[1].asArray()[1].asString().size()) * kCharWidth;
                } else {
                    w += 48.0;
                }
            }
        }
    }

    if (auto itMut = obj.find("mutation"); itMut != obj.end() && itMut->second.isObject()) {
        const auto& mut = itMut->second.asObject();
        if (auto itPc = mut.find("proccode"); itPc != mut.end() && itPc->second.isString()) {
            w = std::max(w, 80.0 + static_cast<double>(itPc->second.asString().size()) * kCharWidth);
        }
    }

    return std::min(w, 1200.0);
}

struct StackBounds {
    double width = kBlockBaseWidth;
    double height = kBlockStackHeight;
};

// スタック（next 連鎖 + C/E ブロック内部）のバウンディングボックスを推定する。
StackBounds estimateStackBounds(const JsonObject& blocks, const std::string& startId,
                                std::unordered_set<std::string>& visited,
                                double indent = 0.0, int depth = 0) {
    StackBounds bounds{0.0, 0.0};
    if (depth > 64) return bounds;

    std::string cur = startId;
    while (!cur.empty()) {
        if (!visited.insert(cur).second) break;
        auto it = blocks.find(cur);
        if (it == blocks.end() || !it->second.isObject()) break;
        const auto& obj = it->second.asObject();

        std::string_view op;
        if (auto itOp = obj.find("opcode"); itOp != obj.end() && itOp->second.isString()) {
            op = itOp->second.asString();
        }

        // 1 ブロックの幅を推定
        std::unordered_set<std::string> exprVisited;
        double bw = std::max(kBlockBaseWidth, estimateExprWidth(blocks, cur, exprVisited, 0));
        bounds.width = std::max(bounds.width, indent + bw);

        // 1 ブロックの高さを推定
        std::string sub1 = getSubstackId(obj, "SUBSTACK");
        std::string sub2 = getSubstackId(obj, "SUBSTACK2");
        bool isC = !sub1.empty() || op == "control_repeat" || op == "control_forever" ||
                   op == "control_if" || op == "control_repeat_until" || op == "control_while" ||
                   op == "control_for_each";
        bool isE = !sub2.empty() || op == "control_if_else";

        if (op == "procedures_definition") {
            bounds.height += kBlockProcDefHeight;
        } else if (isHatOpcode(op)) {
            bounds.height += kBlockHatHeight;
        } else if (isE) {
            StackBounds b1 = sub1.empty() ? StackBounds{0.0, kCBlockMinInnerHeight}
                                          : estimateStackBounds(blocks, sub1, visited, indent + kCBlockIndent, depth + 1);
            StackBounds b2 = sub2.empty() ? StackBounds{0.0, kCBlockMinInnerHeight}
                                          : estimateStackBounds(blocks, sub2, visited, indent + kCBlockIndent, depth + 1);
            bounds.width = std::max({bounds.width, b1.width, b2.width});
            bounds.height += kBlockStackHeight + std::max(kCBlockMinInnerHeight, b1.height) +
                             kEBlockMiddleHeight + std::max(kCBlockMinInnerHeight, b2.height) +
                             kCBlockFooterHeight;
        } else if (isC) {
            StackBounds b1 = sub1.empty() ? StackBounds{0.0, kCBlockMinInnerHeight}
                                          : estimateStackBounds(blocks, sub1, visited, indent + kCBlockIndent, depth + 1);
            bounds.width = std::max(bounds.width, b1.width);
            bounds.height += kBlockStackHeight + std::max(kCBlockMinInnerHeight, b1.height) +
                             kCBlockFooterHeight;
        } else {
            bounds.height += kBlockStackHeight;
        }

        // next へ進む
        auto itNext = obj.find("next");
        if (itNext != obj.end() && itNext->second.isString() && !itNext->second.asString().empty()) {
            cur = itNext->second.asString();
        } else {
            break;
        }
    }

    if (bounds.width <= 0.0) bounds.width = kBlockBaseWidth;
    if (bounds.height <= 0.0) bounds.height = kBlockStackHeight;
    return bounds;
}

// スクリプト配下の全ブロック ID を収集する（コメント追従・孤立削除用）。
void collectSubtreeBlocks(const JsonObject& blocks, const std::string& rootId,
                          std::unordered_set<std::string>& out) {
    std::vector<std::string> stack;
    stack.push_back(rootId);
    while (!stack.empty()) {
        std::string cur = std::move(stack.back());
        stack.pop_back();
        if (cur.empty() || !out.insert(cur).second) continue;

        auto it = blocks.find(cur);
        if (it == blocks.end() || !it->second.isObject()) continue;
        const auto& obj = it->second.asObject();

        if (auto itNext = obj.find("next"); itNext != obj.end() && itNext->second.isString()) {
            stack.push_back(itNext->second.asString());
        }
        if (auto itInputs = obj.find("inputs"); itInputs != obj.end() && itInputs->second.isObject()) {
            for (const auto& [ik, iv] : itInputs->second.asObject()) {
                (void)ik;
                extractInputBlockIds(iv, stack);
            }
        }
    }
}

// procedures_definition の prototype から proccode を取得する。
std::string getProcedureDefProccode(const JsonObject& blocks, const JsonObject& defObj) {
    auto itInputs = defObj.find("inputs");
    if (itInputs == defObj.end() || !itInputs->second.isObject()) return {};
    const auto& inputs = itInputs->second.asObject();
    auto itCb = inputs.find("custom_block");
    if (itCb == inputs.end() || !itCb->second.isArray()) return {};
    const auto& arr = itCb->second.asArray();
    if (arr.size() < 2 || !arr[1].isString()) return {};

    auto itProto = blocks.find(arr[1].asString());
    if (itProto == blocks.end() || !itProto->second.isObject()) return {};
    const auto& protoObj = itProto->second.asObject();
    auto itMut = protoObj.find("mutation");
    if (itMut == protoObj.end() || !itMut->second.isObject()) return {};
    const auto& mut = itMut->second.asObject();
    auto itPc = mut.find("proccode");
    if (itPc == mut.end() || !itPc->second.isString()) return {};
    return itPc->second.asString();
}

struct ScriptItem {
    std::string id;
    std::string opcode;
    double x = 0.0;
    double y = 0.0;
    double width = kBlockBaseWidth;
    double height = kBlockStackHeight;
    bool isHat = false;
    bool isUnusedProc = false;
    int category = 5;
    std::unordered_set<std::string> memberBlocks;
};

struct Column {
    double maxRight = 0.0;
    std::vector<size_t> indices;
};

bool formatTarget(JsonObject& targetObj, const FormatOptions& opts, TargetFormatStats& tstats) {
    if (auto itName = targetObj.find("name"); itName != targetObj.end() && itName->second.isString()) {
        tstats.targetName = itName->second.asString();
    }

    auto itBlocks = targetObj.find("blocks");
    if (itBlocks == targetObj.end() || !itBlocks->second.isObject()) {
        return false;
    }
    JsonObject& blocks = itBlocks->second.objectRef();

    JsonObject* comments = nullptr;
    if (auto itComments = targetObj.find("comments");
        itComments != targetObj.end() && itComments->second.isObject()) {
        comments = &itComments->second.objectRef();
    }

    // 1. 呼ばれている proccode を収集（未使用カスタムブロック検出用）
    std::unordered_set<std::string> calledProcs;
    for (const auto& [bid, bval] : blocks) {
        (void)bid;
        if (!bval.isObject()) continue;
        const auto& bobj = bval.asObject();
        auto itOp = bobj.find("opcode");
        if (itOp == bobj.end() || !itOp->second.isString()) continue;
        if (itOp->second.asString() == "procedures_call") {
            auto itMut = bobj.find("mutation");
            if (itMut != bobj.end() && itMut->second.isObject()) {
                auto itPc = itMut->second.asObject().find("proccode");
                if (itPc != itMut->second.asObject().end() && itPc->second.isString()) {
                    calledProcs.insert(itPc->second.asString());
                }
            }
        }
    }

    // 2. トップレベルスクリプトを収集
    std::vector<ScriptItem> scripts;
    std::vector<std::string> toDeleteRoots;
    bool targetChanged = false;

    for (const auto& [bid, bval] : blocks) {
        if (!bval.isObject()) continue; // トップレベル変数/リスト配列表現 [12, name, id, x, y] 等は対象外
        const auto& bobj = bval.asObject();

        auto itTop = bobj.find("topLevel");
        if (itTop == bobj.end() || !itTop->second.isBool() || !itTop->second.asBool()) continue;

        if (auto itShadow = bobj.find("shadow");
            itShadow != bobj.end() && itShadow->second.isBool() && itShadow->second.asBool()) {
            continue;
        }

        ScriptItem item;
        item.id = bid;
        if (auto itOp = bobj.find("opcode"); itOp != bobj.end() && itOp->second.isString()) {
            item.opcode = itOp->second.asString();
        }
        if (auto itX = bobj.find("x"); itX != bobj.end() && itX->second.isNumber()) {
            item.x = itX->second.asNumber();
        }
        if (auto itY = bobj.find("y"); itY != bobj.end() && itY->second.isNumber()) {
            item.y = itY->second.asNumber();
        }

        item.isHat = isHatOpcode(item.opcode);
        item.category = hatCategory(item.opcode);

        if (!item.isHat) {
            tstats.orphansFound++;
            if (opts.deleteOrphans) {
                toDeleteRoots.push_back(bid);
                tstats.orphansDeleted++;
                continue;
            }
        }

        if (item.opcode == "procedures_definition") {
            std::string pc = getProcedureDefProccode(blocks, bobj);
            if (!pc.empty() && calledProcs.count(pc) == 0) {
                item.isUnusedProc = true;
                tstats.unusedProcsFound++;
                if (opts.deleteUnusedProcedures) {
                    toDeleteRoots.push_back(bid);
                    tstats.unusedProcsDeleted++;
                    continue;
                }
            }
        }

        std::unordered_set<std::string> visited;
        StackBounds sb = estimateStackBounds(blocks, bid, visited);
        item.width = sb.width;
        item.height = sb.height;

        if (opts.shiftAttachedComments && comments && !comments->empty()) {
            collectSubtreeBlocks(blocks, bid, item.memberBlocks);
        }

        scripts.push_back(std::move(item));
    }

    // 3. 削除対象の孤立ブロック / 未使用手続きを除去
    if (!toDeleteRoots.empty()) {
        std::unordered_set<std::string> deleteBlockIds;
        for (const auto& rid : toDeleteRoots) {
            collectSubtreeBlocks(blocks, rid, deleteBlockIds);
        }
        for (const auto& bid : deleteBlockIds) {
            blocks.erase(bid);
        }
        if (comments) {
            for (auto it = comments->begin(); it != comments->end();) {
                bool drop = false;
                if (it->second.isObject()) {
                    const auto& cobj = it->second.asObject();
                    auto itBid = cobj.find("blockId");
                    if (itBid != cobj.end() && itBid->second.isString() &&
                        deleteBlockIds.count(itBid->second.asString()) != 0) {
                        drop = true;
                    }
                }
                if (drop) it = comments->erase(it);
                else ++it;
            }
        }
        targetChanged = true;
    }

    tstats.scriptsTotal = scripts.size();
    if (scripts.empty()) return targetChanged;

    // 4. 列グルーピング（レイアウトモード別）
    std::vector<Column> columns;

    if (opts.mode == LayoutMode::SingleColumn) {
        Column col;
        col.indices.resize(scripts.size());
        for (size_t i = 0; i < scripts.size(); ++i) col.indices[i] = i;
        std::sort(col.indices.begin(), col.indices.end(), [&](size_t a, size_t b) {
            if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
            if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
            return scripts[a].id < scripts[b].id;
        });
        columns.push_back(std::move(col));
    } else if (opts.mode == LayoutMode::ByCategory) {
        std::vector<Column> buckets(6);
        for (size_t i = 0; i < scripts.size(); ++i) {
            int cat = std::clamp(scripts[i].category, 0, 5);
            buckets[static_cast<size_t>(cat)].indices.push_back(i);
        }
        for (auto& b : buckets) {
            if (b.indices.empty()) continue;
            std::sort(b.indices.begin(), b.indices.end(), [&](size_t a, size_t bIdx) {
                if (scripts[a].y != scripts[bIdx].y) return scripts[a].y < scripts[bIdx].y;
                if (scripts[a].x != scripts[bIdx].x) return scripts[a].x < scripts[bIdx].x;
                return scripts[a].id < scripts[bIdx].id;
            });
            columns.push_back(std::move(b));
        }
    } else {
        // LayoutMode::Columns — TurboWarp「きれいにする+」互換アルゴリズム
        std::vector<size_t> order(scripts.size());
        for (size_t i = 0; i < scripts.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
            if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
            return scripts[a].id < scripts[b].id;
        });

        for (size_t idx : order) {
            const auto& s = scripts[idx];
            if (columns.empty() || s.x > columns.back().maxRight + opts.columnOverlapTolerance) {
                Column col;
                col.maxRight = s.x + s.width;
                col.indices.push_back(idx);
                columns.push_back(std::move(col));
            } else {
                columns.back().indices.push_back(idx);
                columns.back().maxRight = std::max(columns.back().maxRight, s.x + s.width);
            }
        }

        // 各列内を Y 昇順で整列
        for (auto& col : columns) {
            std::sort(col.indices.begin(), col.indices.end(), [&](size_t a, size_t b) {
                if (scripts[a].y != scripts[b].y) return scripts[a].y < scripts[b].y;
                if (scripts[a].x != scripts[b].x) return scripts[a].x < scripts[b].x;
                return scripts[a].id < scripts[b].id;
            });
        }
    }

    tstats.columnsCreated = columns.size();

    // 5. 座標の再配置 + 紐づけコメントの追従
    // ブロック ID → (dx, dy) マップを構築してコメント追従を O(comments) で行う
    std::unordered_map<std::string, std::pair<double, double>> blockDelta;

    double cursorX = snapToGrid(opts.startX, opts.gridSize);
    for (const auto& col : columns) {
        double cursorY = snapToGrid(opts.startY, opts.gridSize);
        double colMaxWidth = 0.0;

        for (size_t idx : col.indices) {
            const auto& s = scripts[idx];
            const double newX = snapToGrid(cursorX, opts.gridSize);
            const double newY = snapToGrid(cursorY, opts.gridSize);

            const double dx = newX - s.x;
            const double dy = newY - s.y;

            if (std::fabs(dx) > kCoordEpsilon || std::fabs(dy) > kCoordEpsilon) {
                auto itB = blocks.find(s.id);
                if (itB != blocks.end() && itB->second.isObject()) {
                    auto& bobj = itB->second.objectRef();
                    bobj["x"] = JsonValue(newX);
                    bobj["y"] = JsonValue(newY);
                    tstats.scriptsMoved++;
                    targetChanged = true;

                    if (opts.shiftAttachedComments && !s.memberBlocks.empty()) {
                        for (const auto& mb : s.memberBlocks) {
                            blockDelta.emplace(mb, std::make_pair(dx, dy));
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

    if (opts.shiftAttachedComments && comments && !blockDelta.empty()) {
        for (auto& [cid, cval] : *comments) {
            (void)cid;
            if (!cval.isObject()) continue;
            auto& cobj = cval.objectRef();
            auto itBid = cobj.find("blockId");
            if (itBid == cobj.end() || !itBid->second.isString()) continue;
            auto itD = blockDelta.find(itBid->second.asString());
            if (itD == blockDelta.end()) continue;

            if (auto itCx = cobj.find("x"); itCx != cobj.end() && itCx->second.isNumber()) {
                itCx->second = JsonValue(std::round(itCx->second.asNumber() + itD->second.first));
            }
            if (auto itCy = cobj.find("y"); itCy != cobj.end() && itCy->second.isNumber()) {
                itCy->second = JsonValue(std::round(itCy->second.asNumber() + itD->second.second));
            }
            tstats.commentsShifted++;
        }
    }

    // 未紐づけコメント（blockId == null）の整列（オプション）
    if (opts.alignFloatingComments && comments) {
        std::vector<std::string> floatingIds;
        for (const auto& [cid, cval] : *comments) {
            if (!cval.isObject()) continue;
            const auto& cobj = cval.asObject();
            auto itBid = cobj.find("blockId");
            if (itBid == cobj.end() || itBid->second.isNull() ||
                (itBid->second.isString() && itBid->second.asString().empty())) {
                floatingIds.push_back(cid);
            }
        }
        if (!floatingIds.empty()) {
            std::sort(floatingIds.begin(), floatingIds.end(), [&](const std::string& a, const std::string& b) {
                double ya = (*comments)[a].get("y").asNumber();
                double yb = (*comments)[b].get("y").asNumber();
                if (ya != yb) return ya < yb;
                return a < b;
            });
            double cy = snapToGrid(opts.startY, opts.gridSize);
            double cx = snapToGrid(cursorX, opts.gridSize);
            for (const auto& cid : floatingIds) {
                auto& cobj = (*comments)[cid].objectRef();
                double oldX = cobj["x"].asNumber();
                double oldY = cobj["y"].asNumber();
                double h = cobj.count("height") ? cobj["height"].asNumber() : 200.0;
                if (h <= 0.0) h = 200.0;
                if (std::fabs(cx - oldX) > kCoordEpsilon || std::fabs(cy - oldY) > kCoordEpsilon) {
                    cobj["x"] = JsonValue(cx);
                    cobj["y"] = JsonValue(cy);
                    tstats.commentsShifted++;
                    targetChanged = true;
                }
                cy = snapToGrid(cy + h + opts.rowGap, opts.gridSize);
            }
        }
    }

    return targetChanged;
}

bool readFileAll(const char* path, std::vector<uint8_t>& out, std::string& err) {
    std::FILE* f = fopenUtf8(path, "rb");
    if (!f) {
        err = std::string("failed to open input file: ") + (path ? path : "(null)");
        return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        err = "fseek failed";
        return false;
    }
    long sz = std::ftell(f);
    if (sz < 0) {
        std::fclose(f);
        err = "ftell failed";
        return false;
    }
    std::rewind(f);
    out.resize(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(out.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        err = "fread failed";
        return false;
    }
    std::fclose(f);
    return true;
}

bool writeFileAll(const char* path, const void* data, size_t size, std::string& err) {
    std::FILE* f = fopenUtf8(path, "wb");
    if (!f) {
        err = std::string("failed to open output file: ") + (path ? path : "(null)");
        return false;
    }
    if (size > 0 && std::fwrite(data, 1, size, f) != size) {
        std::fclose(f);
        err = "fwrite failed";
        return false;
    }
    std::fclose(f);
    return true;
}

} // namespace

FormatJsonResult formatProjectJson(std::string_view jsonText, const FormatOptions& options) {
    FormatJsonResult res;
    if (!options.deleteOrphans && !options.deleteUnusedProcedures) {
        if (fast::tryFormatProjectJsonFast(jsonText, options, res)) {
            return res;
        }
        // フォールバック時は結果構造体をリセット
        res = FormatJsonResult{};
    }
    JsonValue root = xyo::mir::jsonParse(jsonText);
    if (!root.isObject()) {
        res.error = "invalid project.json: root is not a JSON object";
        return res;
    }

    auto& rootObj = root.objectRef();
    auto itTargets = rootObj.find("targets");
    if (itTargets == rootObj.end() || !itTargets->second.isArray()) {
        res.error = "invalid project.json: missing targets array";
        return res;
    }

    auto& targets = itTargets->second.arrayRef();
    for (auto& tval : targets) {
        if (!tval.isObject()) continue;
        TargetFormatStats tstats;
        bool changed = formatTarget(tval.objectRef(), options, tstats);
        res.stats.targetsProcessed++;
        res.stats.scriptsTotal += tstats.scriptsTotal;
        res.stats.scriptsMoved += tstats.scriptsMoved;
        res.stats.columnsTotal += tstats.columnsCreated;
        res.stats.orphansFound += tstats.orphansFound;
        res.stats.orphansDeleted += tstats.orphansDeleted;
        res.stats.unusedProcsFound += tstats.unusedProcsFound;
        res.stats.unusedProcsDeleted += tstats.unusedProcsDeleted;
        res.stats.commentsShifted += tstats.commentsShifted;
        if (changed) res.stats.changed = true;
        res.stats.targets.push_back(std::move(tstats));
    }

    res.json = xyo::mir::jsonStringify(root);
    res.ok = true;
    return res;
}

FormatResult formatSb3(const uint8_t* data, size_t size, const FormatOptions& options) {
    FormatResult res;
    if (!data || size == 0) {
        res.error = "empty input";
        return res;
    }

    ZipReader reader;
    if (!ZipReader::open(data, size, reader)) {
        res.error = "failed to open sb3 zip archive";
        return res;
    }

    const auto* projEntry = reader.find("project.json");
    if (!projEntry) {
        res.error = "sb3 archive does not contain project.json";
        return res;
    }

    std::vector<uint8_t> projRaw;
    if (!reader.extract(*projEntry, projRaw)) {
        res.error = "failed to extract project.json from sb3";
        return res;
    }

    std::string_view projSv(reinterpret_cast<const char*>(projRaw.data()), projRaw.size());
    FormatJsonResult jres = formatProjectJson(projSv, options);
    if (!jres.ok) {
        res.error = std::move(jres.error);
        return res;
    }

    res.stats = std::move(jres.stats);

    ZipWriter writer;
    std::vector<uint8_t> projOut(jres.json.begin(), jres.json.end());
    if (options.compress && options.compressLevel > 0) {
        writer.addFileCompressed("project.json", projOut, options.compressLevel);
    } else {
        writer.addFile("project.json", projOut);
    }

    for (const auto& entry : reader.entries()) {
        if (entry.name == "project.json") continue;
        std::vector<uint8_t> buf;
        if (!reader.extract(entry, buf)) {
            res.error = "failed to extract asset: " + entry.name;
            return res;
        }
        if (options.compress && options.compressLevel > 0 && xyo::mir::zipShouldCompress(entry.name)) {
            writer.addFileCompressed(entry.name, buf, options.compressLevel);
        } else {
            writer.addFile(entry.name, buf);
        }
    }

    res.data = writer.finish();
    res.ok = true;
    return res;
}

FormatResult formatSb3File(const char* inPath, const char* outPath, const FormatOptions& options) {
    FormatResult res;
    std::vector<uint8_t> raw;
    if (!readFileAll(inPath, raw, res.error)) return res;

    res = formatSb3(raw.data(), raw.size(), options);
    if (!res.ok) return res;

    if (outPath && outPath[0] != '\0') {
        if (!writeFileAll(outPath, res.data.data(), res.data.size(), res.error)) {
            res.ok = false;
            return res;
        }
    }
    return res;
}

FormatJsonResult formatProjectJsonFile(const char* inPath, const char* outPath,
                                       const FormatOptions& options) {
    FormatJsonResult res;
    std::vector<uint8_t> raw;
    if (!readFileAll(inPath, raw, res.error)) return res;

    std::string_view sv(reinterpret_cast<const char*>(raw.data()), raw.size());
    res = formatProjectJson(sv, options);
    if (!res.ok) return res;

    if (outPath && outPath[0] != '\0') {
        if (!writeFileAll(outPath, res.json.data(), res.json.size(), res.error)) {
            res.ok = false;
            return res;
        }
    }
    return res;
}

} // namespace xyo::fmt
