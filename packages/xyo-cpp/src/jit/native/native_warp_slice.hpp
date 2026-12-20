#pragma once

namespace xyo::native {
// A fixed point is valid only inside a single uninterrupted native activation.
// Do not keep Scratch object pointers or cached results across a handoff.
inline thread_local const void* fixedPointFrame = nullptr;
} // namespace xyo::native
