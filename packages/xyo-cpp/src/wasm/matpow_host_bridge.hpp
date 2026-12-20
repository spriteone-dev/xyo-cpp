// Rollback-safe matpow plans shared by generated native-WASM modules and
// the host helper. Plans are append-only for the lifetime of the process;
// generated modules refer to them by stable index.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace xyo::wasm {

struct MatPowHostPlan {
    uint32_t scratchOffset = 0;
    int64_t k = 0;
    int64_t dim = 0;
    int64_t stmtBound = 1;
    int32_t flags = 0;
    int32_t condKind = 0;
    int32_t cmpKind = 0;
    std::vector<uint32_t> slots;
    std::vector<int64_t> mat;
    std::vector<int64_t> diff;
    std::vector<int32_t> post;
    std::vector<uint8_t> writ;
};

inline std::mutex& matPowHostMutex() {
    static std::mutex mutex;
    return mutex;
}

inline std::vector<std::shared_ptr<const MatPowHostPlan>>& matPowHostPlans() {
    static std::vector<std::shared_ptr<const MatPowHostPlan>> plans;
    return plans;
}

inline uint32_t registerMatPowHostPlan(MatPowHostPlan plan) {
    std::lock_guard<std::mutex> lock(matPowHostMutex());
    auto& plans = matPowHostPlans();
    if (plans.size() >= UINT32_MAX) return UINT32_MAX;
    plans.push_back(std::make_shared<const MatPowHostPlan>(std::move(plan)));
    return static_cast<uint32_t>(plans.size() - 1);
}

inline std::shared_ptr<const MatPowHostPlan> matPowHostPlan(uint32_t index) {
    std::lock_guard<std::mutex> lock(matPowHostMutex());
    auto& plans = matPowHostPlans();
    if (index >= plans.size()) return {};
    return plans[index];
}

} // namespace xyo::wasm
