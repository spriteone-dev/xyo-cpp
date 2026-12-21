// Shared generated-module/host ABI for transactional Scratch list storage.
// Descriptors live in the invocation slot buffer and describe a contiguous
// speculative view only while the synchronous WASM segment is running.
#pragma once

#include <cstdint>

namespace xyo::wasm::list_direct {

inline constexpr uint32_t kWordsPerBinding = 4;
inline constexpr uint32_t kBytesPerBinding = kWordsPerBinding * 8;

// Each descriptor is four u64 words. Generated wasm32 modules read the low
// 32 bits of every word (linear-memory addresses, lengths and capacities fit
// wasm32). Capacity is zero unless the speculative vector owns spare storage.
inline constexpr uint32_t kFlagsWord = 0;
inline constexpr uint32_t kLengthWord = 1;
inline constexpr uint32_t kItemsWord = 2;
inline constexpr uint32_t kCapacityWord = 3;

inline constexpr uint64_t kFlagContiguous = 1;
inline constexpr uint64_t kFlagSpeculative = 2;

// env.h has only one mode operand. A fused insert+delete packs the list
// binding in the low 8 bits and the zero-based erase index above them.
// Indexes larger than the transactional list cap are invalid anyway; the
// compile-time gate only has to keep the packed pair inside positive i32.
inline constexpr uint32_t kInsertEraseBindingBits = 8;
inline constexpr uint32_t kInsertEraseMaxBinding =
    (1u << kInsertEraseBindingBits) - 1;
inline constexpr uint32_t kInsertEraseMaxIndex =
    (1u << (31u - kInsertEraseBindingBits)) - 1;

} // namespace xyo::wasm::list_direct
