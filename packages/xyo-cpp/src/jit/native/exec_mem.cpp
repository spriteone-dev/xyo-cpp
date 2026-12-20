// xyo-cpp: executable memory management (POSIX mmap/munmap).
// No exceptions: allocation failure is reported as nullptr.

#include "jit/native/exec_mem.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <cstring>
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

namespace xyo::native {

ExecMem::ExecMem() = default;

ExecMem::~ExecMem() {
    for (Region& r : regions_) {
#if defined(_WIN32)
        if (r.base)
            VirtualFree(r.base, 0, MEM_RELEASE);
#else
        if (r.base)
            munmap(r.base, r.size);
#endif
    }
}

ExecMem::ExecMem(ExecMem&& other) noexcept
    : regions_(std::move(other.regions_)),
      allocatedBytes_(other.allocatedBytes_),
      reservedBytes_(other.reservedBytes_) {
    other.regions_.clear();
    other.allocatedBytes_ = 0;
    other.reservedBytes_ = 0;
}

ExecMem& ExecMem::operator=(ExecMem&& other) noexcept {
    if (this != &other) {
        this->~ExecMem();
        regions_ = std::move(other.regions_);
        allocatedBytes_ = other.allocatedBytes_;
        reservedBytes_ = other.reservedBytes_;
        other.regions_.clear();
        other.allocatedBytes_ = 0;
        other.reservedBytes_ = 0;
    }
    return *this;
}

bool ExecMem::mapRegion(size_t minSize) {
    size_t size = kRegionGranularity;
    while (size < minSize)
        size *= 2;
#if defined(_WIN32)
    void* p = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE,
                           PAGE_EXECUTE_READWRITE);
    if (!p)
        return false;
#else
    int mflags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(__APPLE__) && defined(__aarch64__) && defined(MAP_JIT)
    mflags |= MAP_JIT;
#endif
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   mflags, -1, 0);
#if defined(__APPLE__) && defined(__aarch64__) && defined(MAP_JIT)
    if (p == MAP_FAILED) {
        // Hardened runtimes without the JIT entitlement reject MAP_JIT;
        // non-hardened processes may still permit a plain RWX mapping.
        p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
#endif
    if (p == MAP_FAILED)
        return false;
#endif
    regions_.push_back(Region{static_cast<uint8_t*>(p), size, 0});
    reservedBytes_ += size;
    return true;
}

uint8_t* ExecMem::alloc(size_t size) {
#if defined(__APPLE__) && defined(__aarch64__)
    // MAP_JIT pages are writable only while this thread has write
    // protection disabled.
    pthread_jit_write_protect_np(0);
#endif
    if (size == 0)
        size = 1;
    // AArch64 ADRP-based code references assume each emitted code block
    // starts on a 4 KiB page boundary (relative ADRP fixups are resolved
    // without knowing the runtime base).  Other targets only need 16 bytes.
#if defined(__aarch64__) || defined(_M_ARM64)
    size = (size + 4095) & ~static_cast<size_t>(4095);
#else
    size = (size + 15) & ~static_cast<size_t>(15);
#endif
    for (Region& r : regions_) {
        if (r.size - r.used >= size) {
            uint8_t* p = r.base + r.used;
            r.used += size;
            allocatedBytes_ += size;
            return p;
        }
    }
    if (!mapRegion(size))
        return nullptr;
    Region& r = regions_.back();
    uint8_t* p = r.base;
    r.used += size;
    allocatedBytes_ += size;
    return p;
}

void ExecMem::finalize() {
#if defined(__APPLE__) && defined(__aarch64__)
    // Keep MAP_JIT pages mapped RWX; switch the compiling thread to
    // execute-only and invalidate the instruction cache.  A later alloc()
    // switches back to write mode for this thread.
    pthread_jit_write_protect_np(1);
    for (Region& r : regions_)
        sys_icache_invalidate(r.base, r.size);
#else
    for (Region& r : regions_) {
#if defined(_WIN32)
        DWORD oldProt = 0;
        VirtualProtect(r.base, r.size, PAGE_EXECUTE_READ, &oldProt);
#if defined(_M_ARM64) || defined(__aarch64__)
        FlushInstructionCache(GetCurrentProcess(), r.base, r.size);
#endif
#else
        mprotect(r.base, r.size, PROT_READ | PROT_EXEC);
#endif
    }
#if defined(__aarch64__) || defined(__arm__)
    for (Region& r : regions_) {
        __builtin___clear_cache(reinterpret_cast<char*>(r.base),
                                reinterpret_cast<char*>(r.base + r.size));
    }
#endif
#endif
}

void* ExecMem::base() const {
    if (regions_.empty())
        return nullptr;
    return regions_.front().base;
}

} // namespace xyo::native
