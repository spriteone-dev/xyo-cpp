// xyo-cpp: native lowering — ループ不変なリスト検索（contains/item # of）の
// 巻き上げ補助。lower_llvm.cpp の tryHoistListRead と同じ考え方で、
// リストを変更し得る op の無いループの前置で 1 回だけ helper を呼び、
// body では結果スロットを読む。ループ内に yield があり実際に譲った場合は
// 他スクリプトがリストを変更し得るので、yield 復帰後に再評価する。
#pragma once

#include <cstddef>
#include <vector>

namespace xyo {
namespace mlir {
struct Block;
struct Op;
}
namespace native {
struct Lowerer;

/// ループ直下（nested loop の中は除く）の loop-invariant な
/// xyo.list.contains / xyo.list.itemnum を収集する。ループ本体のどこか
/// （nested loop 含む）にリスト変更・不透明呼出し・待機がある場合は
/// 何も収集しない（保守的）。
void collectListHoistOps(Lowerer& l, const std::vector<mlir::Block*>& roots,
                         std::vector<mlir::Op*>* out);
/// 巻き上げ済み op を現在の yield 再評価スタックへ登録/解除する。
void pushListHoistOps(Lowerer& l, const std::vector<mlir::Op*>& ops);
void popListHoistOps(Lowerer& l, size_t count);
/// yield 復帰後（譲った経路）に、現在の Lowerer が巻き上げたリスト検索を
/// すべて再評価して結果スロットを更新する。
void recomputeListHoistOps(Lowerer& l);
/// すでに外側ループで巻き上げ済みの op（loopHoistedOps）の結果を
/// レジスタ割付対象から外す（スロット読みに統一するため）。
void eraseLoopHoistedAllocs(Lowerer& l,
                            const std::vector<mlir::Block*>& blocks);

/// スコープを抜けるときに登録を解除する RAII ヘルパ。
class ListHoistGuard {
public:
    explicit ListHoistGuard(Lowerer& l) : l_(l) {}
    ~ListHoistGuard() {
        if (count_) popListHoistOps(l_, count_);
    }
    void attach(const std::vector<mlir::Op*>& ops) {
        pushListHoistOps(l_, ops);
        count_ = ops.size();
    }
    ListHoistGuard(const ListHoistGuard&) = delete;
    ListHoistGuard& operator=(const ListHoistGuard&) = delete;

private:
    Lowerer& l_;
    size_t count_ = 0;
};
}  // namespace native
}  // namespace xyo
