#include "gc.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#define XYO_SCHED_SP rsp
#elif defined(__aarch64__) || defined(_M_ARM64)
#define XYO_SCHED_SP sp
#elif defined(__arm__) || defined(_M_ARM)
#define XYO_SCHED_SP sp
#else
#define XYO_SCHED_SP rsp
#endif
#include "../jit/rtprof.hpp"
#include "../engine/fiber.hpp"
#include "slist.hpp"
#include "sstr.hpp"
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <new>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#include "../engine/fiber.hpp"
#elif defined(__EMSCRIPTEN__)
#include <emscripten/stack.h>
#else
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#endif

// 保守的スタックスキャンは poisoned redzone を読むため ASan 計装対象外。
#if defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define XYO_NO_ASAN __attribute__((no_sanitize("address")))
#  endif
#endif
#if !defined(XYO_NO_ASAN) && defined(__SANITIZE_ADDRESS__)
#  define XYO_NO_ASAN __attribute__((no_sanitize("address")))
#endif
#if !defined(XYO_NO_ASAN)
#  define XYO_NO_ASAN
#endif

// Preserve ASan's per-object checks even though several objects now share one
// allocation: metadata stays accessible, free cells and live padding do not.
#if defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define XYO_GC_ASAN 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#  define XYO_GC_ASAN 1
#endif
#ifdef XYO_GC_ASAN
#  include <sanitizer/asan_interface.h>
#  define GC_POISON(p, n) __asan_poison_memory_region((p), (n))
#  define GC_UNPOISON(p, n) __asan_unpoison_memory_region((p), (n))
#else
#  define GC_POISON(p, n) ((void)0)
#  define GC_UNPOISON(p, n) ((void)0)
#endif

namespace xyo {

namespace {
/// Per-thread slab ownership. A slab is only used by the thread that took it
/// from the available list, and every collection bumps poolGen_ so cached
/// pointers are discarded instead of being dereferenced after a slab release.
struct PoolTls {
    Gc* owner;
    uint64_t gen;
    void* slab[2][3];
    size_t pendingBytes;
};
thread_local PoolTls g_poolTls{nullptr, 0, {}, 0};
std::atomic<uint64_t> g_poolGenCounter{0};
} // namespace

#if defined(__linux__) && !defined(__GLIBC__) && !defined(__EMSCRIPTEN__)
namespace {
// musl's pthread_getattr_np probes the stack with mremap(); that is both
// expensive and unreliable under some sandboxes/emulators (e.g. qemu-user
// returns ENOMEM forever).  Locate the containing mapping from
// /proc/self/maps instead, without allocating.
bool parseHexAddress(const char*& p, uintptr_t* out) {
    uintptr_t v = 0;
    int digits = 0;
    for (;; ++p) {
        const char c = *p;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = (v << 4) | static_cast<uintptr_t>(d);
        ++digits;
    }
    if (digits == 0) return false;
    *out = v;
    return true;
}
bool parseMapRange(const char* line, uintptr_t* start, uintptr_t* end) {
    const char* p = line;
    if (!parseHexAddress(p, start) || *p != '-') return false;
    ++p;
    return parseHexAddress(p, end);
}
bool stackMappingContaining(uintptr_t addr, uintptr_t* start,
                            uintptr_t* end) {
    const int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return false;
    char buf[4096];
    char line[512];
    size_t len = 0;
    bool found = false;
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            const char c = buf[i];
            if (c == '\n') {
                line[len] = '\0';
                uintptr_t s = 0, e = 0;
                if (parseMapRange(line, &s, &e) && addr >= s && addr < e) {
                    *start = s;
                    *end = e;
                    found = true;
                    break;
                }
                len = 0;
            } else if (len + 1 < sizeof(line)) {
                line[len++] = c;
            }
        }
        if (found) break;
    }
    if (!found && len > 0) {
        line[len] = '\0';
        uintptr_t s = 0, e = 0;
        if (parseMapRange(line, &s, &e) && addr >= s && addr < e) {
            *start = s;
            *end = e;
            found = true;
        }
    }
    close(fd);
    return found;
}
} // namespace
#endif

GcMemBalancer::GcMemBalancer()
    : allocationStart_(Clock::now()) {}

GcMemBalancer::GcMemBalancer(Clock::time_point allocationStart)
    : allocationStart_(allocationStart) {}

size_t GcMemBalancer::finishCollection(
    size_t liveBytes, size_t bytesAtCollectionStart,
    Clock::time_point gcStart, Clock::time_point gcEnd,
    size_t minBytes, size_t maxBytes) {
    const double allocatedBytes = bytesAtCollectionStart > lastLiveBytes_
        ? double(bytesAtCollectionStart - lastLiveBytes_) : 0.0;
    const double allocationSeconds =
        std::chrono::duration<double>(gcStart - allocationStart_).count();
    const double scannedBytes = double(bytesAtCollectionStart);
    const double collectionSeconds =
        std::chrono::duration<double>(gcEnd - gcStart).count();

    const double allocBytes = smooth(
        allocationBytesSmoothed_, allocatedBytes, kAllocationSmoothFactor);
    const double allocSeconds = smooth(
        allocationSecondsSmoothed_, allocationSeconds, kAllocationSmoothFactor);
    const double gcBytes = smooth(
        collectionBytesSmoothed_, scannedBytes, kCollectionSmoothFactor);
    const double gcSeconds = smooth(
        collectionSecondsSmoothed_, collectionSeconds, kCollectionSmoothFactor);

    allocationBytesSmoothed_ = allocBytes;
    allocationSecondsSmoothed_ = allocSeconds;
    collectionBytesSmoothed_ = gcBytes;
    collectionSecondsSmoothed_ = gcSeconds;
    allocationStart_ = gcEnd;
    lastLiveBytes_ = liveBytes;

    double extraBytes = 0.0;
    if (allocBytes > 0.0 && allocSeconds > 0.0 &&
        gcBytes > 0.0 && gcSeconds > 0.0 &&
        std::isfinite(allocBytes) && std::isfinite(allocSeconds) &&
        std::isfinite(gcBytes) && std::isfinite(gcSeconds)) {
        // Equation (2) of the paper: L + sqrt(L * g / (c * s)).
        // g and s use the same time unit, so their ratio is unit-independent;
        // c is calibrated for byte-sized heaps (V8 default: 3e-10).
        double e = double(liveBytes);
        e *= allocBytes / allocSeconds;
        e /= tuningFactor_;
        e /= gcBytes / gcSeconds;
        extraBytes = std::sqrt(e);
    }
    if (!std::isfinite(extraBytes) || extraBytes < double(kMinExtraBytes))
        extraBytes = double(kMinExtraBytes);

    const double optimal = double(liveBytes) + extraBytes;
    size_t next;
    if (optimal >= double(maxBytes)) {
        next = maxBytes;
    } else if (optimal <= double(minBytes)) {
        next = minBytes;
    } else {
        next = size_t(optimal + 0.5);
        if (next < minBytes) next = minBytes;
        if (next > maxBytes) next = maxBytes;
    }
    return next;
}

Gc::Gc() {
    const char* enabled = std::getenv("XYO_GC_POOL");
    poolEnabled_ = !enabled || enabled[0] != '0';
    const char* runAlloc = std::getenv("XYO_GC_RUN_ALLOC");
    poolRunAlloc_ = !runAlloc || runAlloc[0] != '0';
    const char* fastChild = std::getenv("XYO_GC_FAST_CONS_MARK");
    fastConsChildMark_ = !fastChild || fastChild[0] != '0';
    if (const char* mb = std::getenv("XYO_GC_THRESHOLD")) {
        const long v = std::atol(mb);
        if (v > 0) minThreshold_ = size_t(v) << 20;
    }
    if (const char* mb = std::getenv("XYO_GC_MAX_HEAP")) {
        const long v = std::atol(mb);
        if (v > 0) maxThreshold_ = size_t(v) << 20;
    }
    if (const char* mc = std::getenv("XYO_GC_MEMBALANCER_C")) {
        const double v = std::strtod(mc, nullptr);
        if (v > 0.0) memBalancer_.setTuningFactor(v);
    }
    if (maxThreshold_ < minThreshold_) maxThreshold_ = minThreshold_;
    if (threshold_ < minThreshold_) threshold_ = minThreshold_;
    if (threshold_ > maxThreshold_) threshold_ = maxThreshold_;
    // A collector can be constructed at an address a previous one used (local
    // collectors in tests). The unique generation keeps stale thread caches
    // from matching a new instance.
    poolGen_.store(g_poolGenCounter.fetch_add(1, std::memory_order_relaxed) + 1,
                   std::memory_order_relaxed);
}

size_t Gc::smallPoolSlabCount(PoolKind pool) const {
    size_t count = 0;
    for (const SmallSlab* slab : poolSlabs_)
        if (slab->pool == pool) ++count;
    return count;
}

size_t Gc::smallPoolReservedBytes(PoolKind pool) const {
    return smallPoolSlabCount(pool) * kSlabBytes;
}

size_t Gc::smallPoolObjectCount(PoolKind pool) const {
    size_t count = 0;
    for (const SmallSlab* slab : poolSlabs_)
        if (slab->pool == pool) count += slab->live;
    return count;
}

Gc::~Gc() {
    assert(slabBases_.size() == poolSlabs_.size());
    for (GcHeader* h = allObjects_; h;) {
        GcHeader* next = h->next;
        destroyPayload(h);
        std::free(h);
        h = next;
    }
    // Pooled strings are only reachable through the slab bitmaps.
    for (SmallSlab* slab : poolSlabs_) {
        const size_t stride = kCellBytes[slab->classIndex];
        char* base = reinterpret_cast<char*>(slab) + kSlabDataOffset;
        for (unsigned word = 0; word < 16; ++word) {
            uint64_t bits = slab->allocated[word];
            while (bits) {
                const unsigned bit = std::countr_zero(bits);
                bits &= bits - 1;
                const size_t index = size_t(word) * 64 + bit;
                if (index >= slab->capacity) break;
                destroyPayload(reinterpret_cast<GcHeader*>(base + index * stride));
            }
        }
        GC_UNPOISON(slab, kSlabBytes);
    }
    for (SlabArena* arena : arenas_) {
        ::operator delete(arena->block, std::align_val_t{kSlabBytes});
        delete arena;
    }
    arenas_.clear();
}

Gc::SmallSlab* Gc::acquireSlabLocked(unsigned cls, PoolKind pool) {
    const unsigned kind = static_cast<unsigned>(pool);
    SmallSlab* slab = availableSlabs_[kind][cls];
    if (slab) {
        assert(slab->pool == pool && slab->classIndex == cls);
        availableSlabs_[kind][cls] = slab->availableNext;
        slab->availableNext = nullptr;
        slab->firstFreeWord = 0;
        slab->nextFreeCell = slab->freeRunEnd = 0;
        return slab;
    }
    SlabArena* arena = nullptr;
    for (SlabArena* candidate : arenas_) {
        if (candidate->freeSlabs) { arena = candidate; break; }
    }
    if (!arena) {
        // Allocate slabs in large aligned arenas: a hot allocation burst
        // needs hundreds of 64KiB slabs, and issuing/freeing each one via
        // mmap/munmap costs tens of milliseconds per collection.
        void* block = ::operator new(kArenaBytes,
                                     std::align_val_t{kSlabBytes});
        if (reinterpret_cast<uintptr_t>(block) % kSlabBytes != 0) {
            ::operator delete(block, std::align_val_t{kSlabBytes});
            return nullptr;
        }
        arena = new SlabArena{block, nullptr, 0};
        char* base = static_cast<char*>(block);
        for (size_t i = 0; i < kSlabsPerArena; ++i) {
            auto* fresh = reinterpret_cast<SmallSlab*>(base + i * kSlabBytes);
            fresh->arena = arena;
            fresh->availableNext = arena->freeSlabs;
            arena->freeSlabs = fresh;
        }
        arenas_.push_back(arena);
    }
    slab = arena->freeSlabs;
    arena->freeSlabs = slab->availableNext;
    ++arena->used;
    slab->availableNext = nullptr;
    slab->classIndex = cls;
    slab->pool = pool;
    slab->capacity = uint32_t((kSlabBytes - kSlabDataOffset) / kCellBytes[cls]);
    slab->hasBody = 0;
    slab->live = 0;
    slab->firstFreeWord = 0;
    slab->nextFreeCell = 0;
    slab->freeRunEnd = slab->capacity; // new slabs are entirely empty
    for (unsigned word = 0; word < 16; ++word) {
        const unsigned start = word * 64;
        const unsigned free = start < slab->capacity
            ? std::min(64u, slab->capacity - start) : 0;
        // Bits outside the complete-cell area are permanently unavailable.
        slab->allocated[word] = free == 64 ? 0 : (~uint64_t(0) << free);
        slab->liveBits[word] = 0;
    }
    poolSlabs_.push_back(slab);
    slabBases_.insert(reinterpret_cast<uintptr_t>(slab));
    GC_POISON(reinterpret_cast<char*>(slab) + kSlabDataOffset,
              kSlabBytes - kSlabDataOffset);
    return slab;
}

GcHeader* Gc::allocSmallTls(size_t total, PoolKind pool) {
    const unsigned cls = total <= kCellBytes[0] ? 0 : (total <= kCellBytes[1] ? 1 : 2);
    const unsigned kind = static_cast<unsigned>(pool);
    PoolTls& tls = g_poolTls;
    const uint64_t gen = poolGen_.load(std::memory_order_acquire);
    if (tls.owner != this || tls.gen != gen) {
        tls.owner = this;
        tls.gen = gen;
        std::memset(tls.slab, 0, sizeof(tls.slab));
    }
    for (;;) {
        auto* slab = static_cast<SmallSlab*>(tls.slab[kind][cls]);
        if (!slab) {
            std::lock_guard<std::recursive_mutex> lk(allocMtx_);
            slab = acquireSlabLocked(cls, pool);
            tls.slab[kind][cls] = slab;
        }
        if (!slab) return nullptr;   // alignment unavailable: caller falls back
        unsigned index;
        if (poolRunAlloc_) {
            if (slab->nextFreeCell >= slab->freeRunEnd) {
                // This branch runs only when a contiguous run has been used
                // up. Newly created slabs start with one full-capacity run.
                // Bits past capacity in the final bitmap word do not denote
                // real cells; masking them out keeps the allocator from
                // handing out phantom cells past the end of the slab.
                const unsigned totalBits = slab->capacity & 63u;
                const uint64_t tailMask =
                    totalBits ? ~uint64_t(0) >> (64 - totalBits) : ~uint64_t(0);
                unsigned word = slab->nextFreeCell / 64;
                uint64_t free = 0;
                while (word * 64 < slab->capacity) {
                    free = ~slab->allocated[word];
                    if (word == (slab->capacity - 1) / 64)
                        free &= tailMask;
                    // Discard any cells before the previous run's end.
                    const unsigned bit = slab->nextFreeCell % 64;
                    if (word == slab->nextFreeCell / 64)
                        free &= ~uint64_t(0) << bit;
                    if (free) break;
                    ++word;
                }
                if (word * 64 >= slab->capacity) {
                    tls.slab[kind][cls] = nullptr;
                    continue;
                }
                const unsigned start = word * 64 + std::countr_zero(free);
                // Find the end of the free run once. All cells in this
                // interval can be allocated with a simple cursor advance.
                unsigned end = start + 1;
                while (end < slab->capacity &&
                       !(slab->allocated[end / 64] &
                         (uint64_t(1) << (end % 64))))
                    ++end;
                slab->nextFreeCell = start;
                slab->freeRunEnd = end;
            }
            index = slab->nextFreeCell++;
            slab->allocated[index / 64] |= uint64_t(1) << (index % 64);
        } else {
            const unsigned lastWord = (slab->capacity - 1) / 64;
            const unsigned totalBits = slab->capacity & 63u;
            const uint64_t tailMask =
                totalBits ? ~uint64_t(0) >> (64 - totalBits) : ~uint64_t(0);
            unsigned word = slab->firstFreeWord;
            uint64_t free = 0;
            while (word * 64 < slab->capacity) {
                free = ~slab->allocated[word];
                if (word == lastWord) free &= tailMask;
                if (free) break;
                ++word;
            }
            if (word * 64 >= slab->capacity || !free) {
                tls.slab[kind][cls] = nullptr;
                continue;
            }
            const unsigned bit = std::countr_zero(free);
            slab->allocated[word] |= uint64_t(1) << bit;
            slab->firstFreeWord = word;
            index = word * 64 + bit;
        }
        ++slab->live;
        auto* h = reinterpret_cast<GcHeader*>(reinterpret_cast<char*>(slab) +
            kSlabDataOffset + size_t(index) * kCellBytes[cls]);
        if (collecting_.load(std::memory_order_relaxed)) {
            h->mark = GcHeader::kSlabBit | GcHeader::kMarkBit;
            if (index < slab->capacity)
                slab->liveBits[index / 64] |= uint64_t(1) << (index % 64);
        }
        GC_UNPOISON(h, total);
        return h;
    }
}

void Gc::sweepSmallSlabs(size_t& live) {
    // Called with workers joined. General slabs contain only flat strings
    // (composites own external bodies and are allocated unpooled), so their
    // allocated bitmap can be rebuilt directly from mark-phase live bits.
    // That makes collection O(slabs + live) instead of O(allocated cells).
    for (SmallSlab* slab : poolSlabs_) {
        const size_t stride = kCellBytes[slab->classIndex];
        char* base = reinterpret_cast<char*>(slab) + kSlabDataOffset;
#if defined(XYO_GC_ASAN)
        const bool fastSweep = false;
#else
        // liveBits are tracked for both pools. A slab whose strings ever
        // materialized a malloc body needs destroyPayload on dead cells;
        // slabs without bodies can rebuild allocated directly from liveBits.
        const bool fastSweep = slab->hasBody == 0;
#endif
        if (fastSweep) {
            uint32_t liveCells = 0;
            for (unsigned word = 0; word < 16; ++word) {
                uint64_t bits = slab->liveBits[word];
                slab->liveBits[word] = 0;
                slab->allocated[word] = bits;
                while (bits) {
                    const unsigned bit = std::countr_zero(bits);
                    bits &= bits - 1;
                    const size_t index = size_t(word) * 64 + bit;
                    auto* h = reinterpret_cast<GcHeader*>(base + index * stride);
                    h->mark = GcHeader::kSlabBit;
                    live += sizeof(GcHeader) + h->size;
                    ++liveCells;
                }
            }
            slab->live = liveCells;
        } else {
            for (unsigned word = 0; word < 16; ++word) {
                slab->liveBits[word] = 0;
                uint64_t bits = slab->allocated[word];
                while (bits) {
                    const unsigned bit = std::countr_zero(bits);
                    bits &= bits - 1;
                    const size_t index = size_t(word) * 64 + bit;
                    if (index >= slab->capacity) break;
                    auto* h = reinterpret_cast<GcHeader*>(base + index * stride);
                    if (h->mark & GcHeader::kMarkBit) {
                        h->mark &= ~GcHeader::kMarkBit;
                        live += sizeof(GcHeader) + h->size;
                    } else {
                        destroyPayload(h);
                        GC_POISON(h, stride);
                        slab->allocated[word] &= ~(uint64_t(1) << bit);
                        --slab->live;
                    }
                }
            }
        }
        slab->firstFreeWord = 0;
        slab->nextFreeCell = slab->freeRunEnd = 0;
    }
}

void Gc::rebuildSmallSlabs() {
    // Called only after sweep, with workers joined. No freelist may retain a
    // pointer into a retired slab. Cache at most one empty slab per pool/class.
    bool emptyKept[2][3] = {};
    for (auto& pool : availableSlabs_)
        for (auto& available : pool) available = nullptr;
    slabBases_.clear();
    size_t kept = 0;
    for (SmallSlab* slab : poolSlabs_) {
        const unsigned cls = slab->classIndex;
        const unsigned kind = static_cast<unsigned>(slab->pool);
        assert(kind < 2 && cls < 3);
        assert(reinterpret_cast<uintptr_t>(slab) % kSlabBytes == 0);
        if (!slab->live && emptyKept[kind][cls]) {
            GC_UNPOISON(slab, kSlabBytes);
            SlabArena* arena = slab->arena;
            slab->availableNext = arena->freeSlabs;
            arena->freeSlabs = slab;
            if (--arena->used == 0) {
                for (auto it = arenas_.begin(); it != arenas_.end(); ++it) {
                    if (*it == arena) { arenas_.erase(it); break; }
                }
                ::operator delete(arena->block, std::align_val_t{kSlabBytes});
                delete arena;
            }
            continue;
        }
        if (!slab->live) emptyKept[kind][cls] = true;
        if (slab->live < slab->capacity) {
            slab->firstFreeWord = 0;
            slab->availableNext = availableSlabs_[kind][cls];
            availableSlabs_[kind][cls] = slab;
        }
        poolSlabs_[kept++] = slab;
        slabBases_.insert(reinterpret_cast<uintptr_t>(slab));
    }
    poolSlabs_.resize(kept);
    // Invalidate every thread's cached slab: the next allocation re-acquires.
    const uint64_t nextGen =
        g_poolGenCounter.fetch_add(1, std::memory_order_relaxed) + 1;
    poolGen_.store(nextGen, std::memory_order_release);
}

bool Gc::validHeader(uintptr_t address) const {
    SmallSlab* slab = slabBase(address);
    if (slabBases_.count(reinterpret_cast<uintptr_t>(slab))) {
        const size_t offset = address - reinterpret_cast<uintptr_t>(slab);
        if (offset < kSlabDataOffset) return false;
        const size_t stride = kCellBytes[slab->classIndex];
        const size_t relative = offset - kSlabDataOffset;
        if (relative % stride != 0) return false;
        const size_t index = relative / stride;
        return index < slab->capacity &&
               (slab->allocated[index / 64] & (uint64_t(1) << (index % 64)));
    }
    // The page set is a rejection filter, never permission to dereference an
    // arbitrary header candidate. Exact malloc membership must come first.
    return (pageSet_.count(address >> 12) ||
            pageSet_.count((address + sizeof(GcHeader)) >> 12)) && objSet_.count(address);
}

bool Gc::isObject(void* p) const {
    return validHeader(reinterpret_cast<uintptr_t>(p));
}

// Objects that can reach other GC payloads need the iterative drain pass.
// Flat strings, append-log payloads and leaf-only objects do not.
static inline bool gcHeaderNeedsDrain(const GcHeader* h) {
    static const bool filterEnabled = [] {
        const char* v = std::getenv("XYO_GC_NEEDDRAIN");
        return !(v && v[0] == '0');
    }();
    if (!filterEnabled) return true;
    if (h->type == GcType::List) return true;
    if (h->type == GcType::Str) {
        const auto* s = reinterpret_cast<const SStr*>(h + 1);
        return s->isComposite();
    }
    return false;
}

void Gc::markHeader(uintptr_t address) {
    if (address < sizeof(GcHeader)) return;
    SmallSlab* slab = slabBase(address);
    if (slabBases_.count(reinterpret_cast<uintptr_t>(slab))) {
        const size_t offset = address - reinterpret_cast<uintptr_t>(slab);
        if (offset < kSlabDataOffset) return;
        const size_t stride = kCellBytes[slab->classIndex];
        const size_t rel = offset - kSlabDataOffset;
        if (rel % stride != 0) return;
        const size_t index = rel / stride;
        if (index >= slab->capacity ||
            !(slab->allocated[index / 64] & (uint64_t(1) << (index % 64))))
            return;
        auto* h = reinterpret_cast<GcHeader*>(address);
        if (!(h->mark & GcHeader::kMarkBit)) {
            h->mark |= GcHeader::kMarkBit;
            slab->liveBits[index / 64] |= uint64_t(1) << (index % 64);
            if (gcHeaderNeedsDrain(h)) pending_.push_back(h);
        }
        return;
    }
    if ((pageSet_.count(address >> 12) ||
         pageSet_.count((address + sizeof(GcHeader)) >> 12)) &&
        objSet_.count(address)) {
        auto* h = reinterpret_cast<GcHeader*>(address);
        if (!(h->mark & GcHeader::kMarkBit)) {
            h->mark |= GcHeader::kMarkBit;
            if (gcHeaderNeedsDrain(h)) pending_.push_back(h);
        }
    }
}

#ifdef _WIN32
namespace {
// メインスレッドのコミット済みスタック範囲 — Gc::get() 初回呼出し
// （実質メインスレッドでの初期化）で記録する。ファイバ上の collect は
// TIB がファイバの範囲を返すため、メインスタックを別途走査する必要がある。
ULONG_PTR g_mainStackLo = 0, g_mainStackHi = 0;
DWORD g_mainTid = 0;
} // namespace
#endif

Gc& Gc::get() {
    static Gc gc;
#ifdef _WIN32
    if (g_mainTid == 0) {
        g_mainTid = GetCurrentThreadId();
        GetCurrentThreadStackLimits(&g_mainStackLo, &g_mainStackHi);
    }
#endif
    return gc;
}

void* Gc::alloc(GcType type, uint32_t bytes) {
    const size_t total = sizeof(GcHeader) + size_t(bytes);
    const bool pooled = poolEnabled_ && type == GcType::Str && total <= kCellBytes[2];
    if (pooled) {
        // Hot path: the slab is owned by this thread, so no lock and no global
        // object list are touched. Byte accounting is accumulated in TLS and
        // published in batches; a per-allocation atomic add would cost more
        // than the lock it replaced.
        //
        // The pendingBytes flush must run BEFORE claiming a cell: if it
        // triggers collect(), the sweep walks every bit-set cell and would
        // destroyPayload() a freshly claimed cell whose payload the caller
        // has not initialized yet (stale bytes look like a bogus body
        // pointer). Claiming after the flush keeps the new cell out of any
        // in-flight collection entirely.
        PoolTls& tls = g_poolTls;
        tls.pendingBytes += total;
        if (tls.pendingBytes >= (4u << 10)) {
            const size_t pending = tls.pendingBytes;
            tls.pendingBytes = 0;
            const size_t now =
                bytesAllocated_.fetch_add(pending, std::memory_order_relaxed) + pending;
            if (!deferredCollect_.load(std::memory_order_relaxed) && now > threshold_ &&
                !collecting_.load(std::memory_order_relaxed)) {
                std::lock_guard<std::recursive_mutex> lk(allocMtx_);
                if (!deferredCollect_.load(std::memory_order_relaxed) &&
                    bytesAllocated_.load(std::memory_order_relaxed) > threshold_ &&
                    !collecting_.load(std::memory_order_relaxed))
                    collect();
            }
        }
        GcHeader* h = allocSmallTls(total, PoolKind::General);
        if (h) {
            h->next = nullptr;
            h->size = bytes;
            h->type = type;
            h->mark = GcHeader::kSlabBit |
                      (collecting_.load(std::memory_order_relaxed)
                           ? GcHeader::kMarkBit : 0);
            return static_cast<void*>(h + 1);
        }
        // Slab alignment unavailable: fall through to the malloc path below.
    }
    return allocUnpooled(type, bytes);
}

void* Gc::allocLeafFast(uint32_t bytes) {
    const size_t total = sizeof(GcHeader) + size_t(bytes);
    if (!poolEnabled_ || !poolRunAlloc_ || total > kCellBytes[2])
        return alloc(GcType::Str, bytes);
    PoolTls& tls = g_poolTls;
    const uint64_t gen = poolGen_.load(std::memory_order_acquire);
    if (tls.owner != this || tls.gen != gen ||
        tls.pendingBytes + total >= (4u << 10) ||
        collecting_.load(std::memory_order_relaxed))
        return alloc(GcType::Str, bytes);
    const unsigned cls = total <= kCellBytes[0] ? 0
                       : (total <= kCellBytes[1] ? 1 : 2);
    auto* slab = static_cast<SmallSlab*>(tls.slab[0][cls]);
    if (!slab) return alloc(GcType::Str, bytes);
    const unsigned index = slab->nextFreeCell;
    if (index >= slab->freeRunEnd) return alloc(GcType::Str, bytes);
    slab->nextFreeCell = index + 1;
    slab->allocated[index / 64] |= uint64_t(1) << (index % 64);
    ++slab->live;
    tls.pendingBytes += total;
    auto* h = reinterpret_cast<GcHeader*>(
        reinterpret_cast<char*>(slab) + kSlabDataOffset +
        size_t(index) * kCellBytes[cls]);
    h->next = nullptr;
    h->size = bytes;
    h->type = GcType::Str;
    h->mark = GcHeader::kSlabBit;
    GC_UNPOISON(h, total);
    return static_cast<void*>(h + 1);
}

void* Gc::allocUnpooled(GcType type, uint32_t bytes) {
    const size_t total = sizeof(GcHeader) + size_t(bytes);
    std::lock_guard<std::recursive_mutex> lk(allocMtx_);
    if (!deferredCollect_.load() &&
        bytesAllocated_.load(std::memory_order_relaxed) + bytes > threshold_ &&
        !collecting_.load(std::memory_order_relaxed)) {
        collect();
    }
    auto* h = static_cast<GcHeader*>(std::malloc(total));
    if (!h) std::abort(); // The runtime is built with -fno-exceptions.
    h->next = allObjects_;
    h->size = bytes;
    h->type = type;
    // collect のマークフェーズ中に割り当てられたオブジェクトは、
    // ルート走査（Mutation::parseArgs 等）が作った生存オブジェクト
    // —— mark=0 のままだと同じ sweep で即座に解放されてしまうため
    // 黒色割当（割当時に生扱い）にする。
    h->mark = collecting_.load(std::memory_order_relaxed)
                  ? GcHeader::kMarkBit : 0;
    allObjects_ = h;
    objSet_.insert(reinterpret_cast<uintptr_t>(h));
    uintptr_t p1 = reinterpret_cast<uintptr_t>(h) >> 12;
    uintptr_t p2 = reinterpret_cast<uintptr_t>(h + 1) >> 12;
    if (p1 != lastPage_) { pageSet_.insert(p1); lastPage_ = p1; }
    if (p2 != lastPage_) pageSet_.insert(p2);
    bytesAllocated_.fetch_add(total, std::memory_order_relaxed);
    return static_cast<void*>(h + 1);
}

#if defined(XYO_STRING_CONS_POOL)
void* Gc::allocCons(uint32_t bytes) {
    const size_t total = sizeof(GcHeader) + size_t(bytes);
    if (!poolEnabled_ || total > kCellBytes[2])
        return allocUnpooled(GcType::Str, bytes);

    // This is deliberately a separate entry point rather than a third defaulted
    // alloc argument: the ordinary allocation ABI and call sites stay unchanged.
    // Flush pending bytes before claiming the cell — see Gc::alloc for why a
    // collect() must never observe a claimed-but-uninitialized cell.
    PoolTls& tls = g_poolTls;
    tls.pendingBytes += total;
    if (tls.pendingBytes >= (4u << 10)) {
        const size_t pending = tls.pendingBytes;
        tls.pendingBytes = 0;
        const size_t now =
            bytesAllocated_.fetch_add(pending, std::memory_order_relaxed) + pending;
        if (!deferredCollect_.load(std::memory_order_relaxed) && now > threshold_ &&
            !collecting_.load(std::memory_order_relaxed)) {
            std::lock_guard<std::recursive_mutex> lk(allocMtx_);
            if (!deferredCollect_.load(std::memory_order_relaxed) &&
                bytesAllocated_.load(std::memory_order_relaxed) > threshold_ &&
                !collecting_.load(std::memory_order_relaxed))
                collect();
        }
    }
    GcHeader* h = allocSmallTls(total, PoolKind::Cons);
    if (!h) return allocUnpooled(GcType::Str, bytes);
    h->next = nullptr;
    h->size = bytes;
    h->type = GcType::Str;
    h->mark = GcHeader::kSlabBit |
              (collecting_.load(std::memory_order_relaxed)
                   ? GcHeader::kMarkBit : 0);
    return static_cast<void*>(h + 1);
}
#endif

void Gc::noteSlabBody(const void* payload) {
    const uintptr_t address = reinterpret_cast<uintptr_t>(payload) -
                              sizeof(GcHeader);
    SmallSlab* slab = slabBase(address);
    if (slabBases_.count(reinterpret_cast<uintptr_t>(slab)))
        slab->hasBody = 1;
}

void Gc::markValue(Value v) {
    if ((v.bits >> 48) == val::kTagStr >> 48) {
        markPtr(v.asStrPtr());
    }
}

void Gc::markPtr(void* p) {
    const uintptr_t address = reinterpret_cast<uintptr_t>(p);
    if (address >= sizeof(GcHeader)) markHeader(address - sizeof(GcHeader));
}

/// マーク済みオブジェクトの子を積む（**再帰しない**）。cons string は
/// 1 本の鎖が数万ノードになる（`s = s ++ "ab"`）ので、ここで再帰すると
/// マーク中にスタックを溢れさせる。積むだけにして collect が反復で
/// 消化する（リストの入れ子も同じ経路）。
void Gc::markObject(GcHeader* h) {
    markHeader(reinterpret_cast<uintptr_t>(h));
}

void Gc::drainPending() {
    static const bool slabFlagFast = [] {
        const char* v = std::getenv("XYO_GC_SLABFLAG_FAST");
        return !(v && v[0] == '0');
    }();
    while (!pending_.empty()) {
        GcHeader* h = pending_.back();
        pending_.pop_back();
        if (h->type == GcType::List) {
            auto* list = reinterpret_cast<SList*>(h + 1);
            for (uint32_t i = 0; i < list->len; ++i) {
                markValue(list->get0(i));
            }
        } else if (h->type == GcType::Str) {
            auto* s = reinterpret_cast<SStr*>(h + 1);
            if (s->isCons()) {
                auto markChild = [&](SStr* child) {
                    if (!child) return;
                    if (fastConsChildMark_) {
                        // Known cons edges always reference exact SStr payloads.
                        // Slab cells carry kSlabBit in their header, so the
                        // membership hash lookup is unnecessary for them.
                        uintptr_t address = uintptr_t(child) - sizeof(GcHeader);
                        auto* header = reinterpret_cast<GcHeader*>(address);
                        if (slabFlagFast && (header->mark & GcHeader::kSlabBit)) {
                            if (!(header->mark & GcHeader::kMarkBit)) {
                                header->mark |= GcHeader::kMarkBit;
                                SmallSlab* slab = slabBase(address);
                                const size_t rel = address -
                                    reinterpret_cast<uintptr_t>(slab) -
                                    kSlabDataOffset;
                                const size_t index =
                                    rel / kCellBytes[slab->classIndex];
                                if (index < slab->capacity)
                                    slab->liveBits[index / 64] |=
                                        uint64_t(1) << (index % 64);
                                if (gcHeaderNeedsDrain(header))
                                    pending_.push_back(header);
                            }
                            return;
                        }
                        if (!slabFlagFast) {
                            // A/B fallback: original membership-checked path.
                            SmallSlab* slab = slabBase(address);
                            if (slabBases_.count(uintptr_t(slab))) {
                                auto* header = reinterpret_cast<GcHeader*>(address);
                                if (!(header->mark & GcHeader::kMarkBit)) {
                                    header->mark |= GcHeader::kMarkBit;
                                    const size_t rel = address -
                                        reinterpret_cast<uintptr_t>(slab) -
                                        kSlabDataOffset;
                                    const size_t index =
                                        rel / kCellBytes[slab->classIndex];
                                    if (index < slab->capacity)
                                        slab->liveBits[index / 64] |=
                                            uint64_t(1) << (index % 64);
                                    if (gcHeaderNeedsDrain(header))
                                        pending_.push_back(header);
                                }
                                return;
                            }
                        }
                    }
                    markPtr(child);
                };
                markChild(s->left);
                markChild(s->right);
            } else if (s->isAppend()) {
                // Prefix snapshot: its single GC-owned log holds immutable chunks.
                markPtr(s->left);
            }
        }
    }
}

XYO_NO_ASAN
void Gc::scanRange(const void* begin, const void* end) {
    const uint64_t* lo = static_cast<const uint64_t*>(begin);
    const uint64_t* hi = static_cast<const uint64_t*>(end);
    for (const uint64_t* w = lo; w < hi; ++w) {
        uint64_t v = *w;
        const bool tagged = (v >> 48) == (val::kTagStr >> 48);
        const uintptr_t candidate = uintptr_t(tagged ? v & val::kPtrMask : v);
        if (!slabBases_.count(reinterpret_cast<uintptr_t>(slabBase(candidate))) &&
            !pageSet_.count(candidate >> 12)) continue;
        if (tagged) {
            const uintptr_t p = uintptr_t(v & val::kPtrMask);
            if (p >= sizeof(GcHeader)) markHeader(p - sizeof(GcHeader));
        } else {
            const uintptr_t p = uintptr_t(v);
            if (p >= sizeof(GcHeader)) markHeader(p - sizeof(GcHeader));
            markHeader(p);
        }
    }
}

void Gc::collectIfNeeded() {
    std::lock_guard<std::recursive_mutex> lk(allocMtx_);
    if (!collecting_.load(std::memory_order_relaxed) &&
        deferredExplicitDepth_.load(std::memory_order_acquire) == 0 &&
        (pendingExplicitCollect_.load(std::memory_order_acquire) ||
         bytesAllocated_.load(std::memory_order_relaxed) > threshold_))
        collect();
}

void Gc::removeRootProvider(void* owner) {
    std::lock_guard<std::mutex> lk(rootMtx_);
    for (auto it = rootProviders_.begin(); it != rootProviders_.end(); ++it) {
        if (it->owner == owner) { rootProviders_.erase(it); return; }
    }
}

void Gc::collect() {
    std::lock_guard<std::recursive_mutex> lk(allocMtx_);
    // Explicit calls from inside an opt-in native Fiber cannot safely
    // scan its uncheckpointed LLVM SSA registers. Remember the request
    // rather than collecting partial source state. A serial scheduler
    // safe point may drain it after the outermost guard has ended.
    if (deferredExplicitDepth_.load(std::memory_order_acquire) != 0) {
        pendingExplicitCollect_.store(true, std::memory_order_release);
        return;
    }
    if (collecting_.load(std::memory_order_relaxed)) return;
    // RT-001 opt-in: an unrelated suspended JIT Fiber may own live
    // LLVM SSA words solely in its native activation. A conservative
    // saved-stack scan does not certify all machine registers/temporaries.
    // Only actually started, non-retired native activations can own
    // such SSA. An unstarted/finished Fiber may be leased or pooled but
    // cannot resume an active LLVM frame. Defer while any unsafe native
    // activation remains, globally across Runtimes.
    static const bool protectNativeSsa = [] {
        const char* roots =
            std::getenv("XYO_RT_REQUIRE_GENERATED_SSA_ROOTS");
        return roots && roots[0] == '1';
    }();
    if (protectNativeSsa && FiberPool::unsafeCount() != 0) {
        pendingExplicitCollect_.store(true, std::memory_order_release);
        return;
    }
    pendingExplicitCollect_.store(false, std::memory_order_release);
    // This is still a stop-the-world operation. Workers must be joined before
    // collecting; the mutex only serializes allocator bookkeeping.
    collecting_.store(true, std::memory_order_relaxed);
    const bool phaseDebug = std::getenv("XYO_GC_PHASE_DEBUG") != nullptr;
    std::chrono::steady_clock::time_point tAfterStack, tAfterRoots,
        tAfterMallocSweep, tAfterPoolSweep;
    // 診断（既定 off）: collect 回数・live・累計時間を stderr へ。
    // MemBalancer は回収ごとに2回だけ時計を読み、割当/回収速度を推定する。
    static const bool gcDebug = std::getenv("XYO_GC_DEBUG") != nullptr;
    const auto tStart = std::chrono::steady_clock::now();
    const size_t bytesAtStart = bytesAllocated_.load(std::memory_order_relaxed);
    XYO_RT_PROF(kGc);
    ++collectCount_;

    // 保守的ルート: callee-saved レジスタを jmp_buf 経由でスタックに
    // 退避させ、ネイティブスタック全域をワード走査する。
    // ローカル変数の Value / SStr* もここで捕捉される。
    {
        jmp_buf jb;
        memset(jb, 0, sizeof(jb));
        if (setjmp(jb) == 0) {
            volatile char* jbBase = reinterpret_cast<volatile char*>(jb);
            (void)jbBase;
        }
#ifdef _WIN32
        // Linuxと同一方針: ファイバ上ではファイバ範囲を走査せず
        // （Runtime::markRoots が精密に見る）、スケジューラ退避rspから
        // メインスタック頂までを保守走査する。ファイバ外は現範囲を走査。
        if (xyo::currentFiber() != nullptr) {
            if (g_mainStackLo < g_mainStackHi) {
                uintptr_t lo = static_cast<uintptr_t>(
                    xyo::detail::gSchedulerRegs.XYO_SCHED_SP);
                const uintptr_t hi = static_cast<uintptr_t>(g_mainStackHi);
                if (lo < g_mainStackLo) lo = g_mainStackLo;
                if (lo < hi)
                    scanRange(reinterpret_cast<void*>(lo),
                              reinterpret_cast<void*>(hi));
            }
        } else {
            ULONG_PTR lo, hi;
            GetCurrentThreadStackLimits(&lo, &hi);
            uintptr_t cur = reinterpret_cast<uintptr_t>(
                __builtin_alloca(0));
            if (cur < lo) cur = lo;
            if (cur < hi)
                scanRange(reinterpret_cast<void*>(cur),
                          reinterpret_cast<void*>(hi));
            // 別スレッド上の collect では現在範囲がメインをカバーしない。
            if (GetCurrentThreadId() != g_mainTid) {
                if (g_mainStackLo < g_mainStackHi)
                    scanRange(reinterpret_cast<void*>(g_mainStackLo),
                              reinterpret_cast<void*>(g_mainStackHi));
            }
        }
#elif defined(__linux__)
#if defined(__GLIBC__)
        pthread_attr_t attr;
        if (pthread_getattr_np(pthread_self(), &attr) == 0) {
            void* stackAddr = nullptr;
            size_t stackSize = 0;
            if (pthread_attr_getstack(&attr, &stackAddr, &stackSize) == 0 &&
                stackAddr != nullptr) {
                // 現 rsp からスタック底まで走査（alloca(0) は現 rsp 相当 —
                // jmp_buf を含む全ローカルが範囲に入る）。
                // **ファイバ上では rsp が pthread スタックの外**にあるため、
                // そのままクランプすると未使用の 8MiB 全域を毎回走査して
                // しまう（JIT の文字列ループで collect 1 回 2.9ms の主因）。
                // ファイバ自身のスタックは Runtime::markRoots が走査するので、
                // ここではスケジューラ（呼出し元）の退避 rsp から先だけ見る。
                uintptr_t lo = xyo::currentFiber()
                    ? reinterpret_cast<uintptr_t>(xyo::detail::gSchedulerRegs.XYO_SCHED_SP)
                    : reinterpret_cast<uintptr_t>(__builtin_alloca(0));
                uintptr_t base = reinterpret_cast<uintptr_t>(stackAddr);
                uintptr_t top = base + stackSize;
                if (lo < base) lo = base;
                if (lo < top) {
                    scanRange(reinterpret_cast<void*>(lo),
                              reinterpret_cast<void*>(top));
                }
            }
            pthread_attr_destroy(&attr);
        }
#else
        // Non-glibc Linux (notably musl on 32-bit ARM): avoid musl's
        // pthread_getattr_np() mremap probing loop.  Use the mapping that
        // contains the current (or saved scheduler) stack pointer.
        const bool onFiber = xyo::currentFiber() != nullptr;
        const uintptr_t probe = onFiber
            ? static_cast<uintptr_t>(xyo::detail::gSchedulerRegs.XYO_SCHED_SP)
            : reinterpret_cast<uintptr_t>(__builtin_alloca(0));
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
        uintptr_t base = 0, top = 0;
        if (stackMappingContaining(probe, &base, &top) && top > base) {
            uintptr_t lo = onFiber
                ? static_cast<uintptr_t>(xyo::detail::gSchedulerRegs.XYO_SCHED_SP)
                : reinterpret_cast<uintptr_t>(__builtin_alloca(0));
            if (lo < base) lo = base;
            if (lo < top)
                scanRange(reinterpret_cast<void*>(lo),
                          reinterpret_cast<void*>(top));
        }
#else
        (void)probe;
#endif
#endif
#elif defined(__APPLE__)
        // pthread_get_stackaddr_np returns the high end of the *native*
        // thread stack. During a fiber switch SP points into mmap memory;
        // scan from the saved scheduler SP instead of an unrelated fiber SP.
        {
            const pthread_t thread = pthread_self();
            const uintptr_t hi = reinterpret_cast<uintptr_t>(
                pthread_get_stackaddr_np(thread));
            const size_t size = pthread_get_stacksize_np(thread);
            if (hi != 0 && size != 0 && size <= hi) {
                const uintptr_t base = hi - size;
                uintptr_t lo = reinterpret_cast<uintptr_t>(__builtin_alloca(0));
                if (xyo::currentFiber()) {
#if defined(__aarch64__)
                    lo = static_cast<uintptr_t>(xyo::detail::gSchedulerRegs.XYO_SCHED_SP);
#else
                    lo = static_cast<uintptr_t>(xyo::detail::gSchedulerRegs.XYO_SCHED_SP);
#endif
                }
                if (lo < base) lo = base;
                if (lo < hi)
                    scanRange(reinterpret_cast<void*>(lo),
                              reinterpret_cast<void*>(hi));
            }
        }
#elif defined(__EMSCRIPTEN__)
        // WASM: スタックは下方向成長。現 SP（alloca(0)）から base までを
        // ワード走査する（Linux 経路と同じ「jmp_buf を含む全ローカルが
        // 範囲に入る」方針）。emscripten_stack_get_base は
        // <emscripten/stack.h>（Emscripten のスタック管理 API）。
        {
            uintptr_t lo = reinterpret_cast<uintptr_t>(__builtin_alloca(0));
            uintptr_t hi = reinterpret_cast<uintptr_t>(
                emscripten_stack_get_base());
            if (lo < hi)
                scanRange(reinterpret_cast<void*>(lo),
                          reinterpret_cast<void*>(hi));
        }
#endif
    }

    if (phaseDebug) tAfterStack = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(rootMtx_);
        for (auto& rp : rootProviders_) rp.fn(*this);
    }
    // 根から辿った子を反復で消化（マーク中の再帰を無くす）
    drainPending();
    if (phaseDebug) tAfterRoots = std::chrono::steady_clock::now();

    // sweep
    GcHeader** prev = &allObjects_;
    size_t live = 0;
    size_t listBytes = 0;
    size_t liveObjects = 0;
    for (GcHeader* h = allObjects_; h; ) {
        GcHeader* next = h->next;
        if (h->mark & GcHeader::kMarkBit) {
            h->mark &= ~GcHeader::kMarkBit;
            *prev = h;
            prev = &h->next;
            live += sizeof(GcHeader) + h->size;
            ++liveObjects;
            // SList の items バッファは Gc::alloc を通らず malloc で
            // 管理している。これを live に数えないと、巨大リストを
            // 持つプロジェクトで「文字列を少し確保するたびに全リストを
            // 走査する GC」が頻発する（voxelRenderer では 1 回 17ms ×
            // 数百回が支配的になる）。cap を外部メモリとして算入し、
            // 次回閾値を live 比例で引き上げる。
            if (h->type == GcType::List) {
                auto* list = reinterpret_cast<SList*>(h + 1);
                listBytes += list->externalBytes();
            } else if (h->type == GcType::AppendLog) {
                listBytes += appendLogExternalBytes(h + 1);
            }
        } else {
            destroyPayload(h);
            std::free(h);
        }
        h = next;
    }
    *prev = nullptr;
    if (phaseDebug) tAfterMallocSweep = std::chrono::steady_clock::now();
    // Pooled strings are swept through their slab bitmaps (they are not in
    // allObjects_), then empty slabs are released and the generation bumps.
    sweepSmallSlabs(live);
    if (phaseDebug) tAfterPoolSweep = std::chrono::steady_clock::now();
    rebuildSmallSlabs();
    // sweep で pageSet を生存オブジェクトから再構築（解放済みの
    // ページは malloc 再利用で偽陽性が増えるため残さない）
    pageSet_.resetForRebuild(liveObjects * 2);
    lastPage_ = ~uintptr_t(0);
    // Reclaim high-water metadata as well as dead payloads. Insert pages
    // directly: a temporary per-object page vector duplicates the registry.
    objSet_.resetForRebuild(liveObjects);
    for (GcHeader* h = allObjects_; h; h = h->next) {
        objSet_.insert(reinterpret_cast<uintptr_t>(h));
        const uintptr_t p1 = reinterpret_cast<uintptr_t>(h) >> 12;
        const uintptr_t p2 = reinterpret_cast<uintptr_t>(h + 1) >> 12;
        if (p1 != lastPage_) { pageSet_.insert(p1); lastPage_ = p1; }
        if (p2 != lastPage_) { pageSet_.insert(p2); lastPage_ = p2; }
    }
    const size_t liveTotal = live + listBytes;
    bytesAllocated_.store(liveTotal, std::memory_order_relaxed);
    const auto tEnd = std::chrono::steady_clock::now();
    threshold_ = memBalancer_.finishCollection(
        liveTotal, bytesAtStart, tStart, tEnd, minThreshold_, maxThreshold_);
    if (phaseDebug) {
        auto ms = [](auto a, auto b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        std::fprintf(stderr,
            "[gc phase] stack=%.2f roots=%.2f mallocSweep=%.2f poolSweep=%.2f rebuild=%.2f\n",
            ms(tStart, tAfterStack), ms(tAfterStack, tAfterRoots),
            ms(tAfterRoots, tAfterMallocSweep),
            ms(tAfterMallocSweep, tAfterPoolSweep),
            ms(tAfterPoolSweep, tEnd));
    }
    if (gcDebug) {
        static uint64_t ncoll = 0;
        static double tsum = 0;
        ++ncoll;
        tsum += std::chrono::duration<double, std::milli>(tEnd - tStart).count();
        const size_t generalSlabs = smallPoolSlabCount(PoolKind::General);
        const size_t consSlabs = smallPoolSlabCount(PoolKind::Cons);
        std::fprintf(stderr,
                     "[gc] collect #%llu live=%.1fMB objs=%zu "
                     "total=%.1fms pool=%.1fMB threshold=%.1fMB "
                     "general=%zu/%zuB cons=%zu/%zuB\n",
                     (unsigned long long)ncoll, live / 1048576.0,
                     objectCount(), tsum, smallPoolReservedBytes() / 1048576.0,
                     threshold_ / 1048576.0,
                     smallPoolObjectCount(PoolKind::General), generalSlabs * kSlabBytes,
                     smallPoolObjectCount(PoolKind::Cons), consSlabs * kSlabBytes);
    }
    collecting_.store(false, std::memory_order_relaxed);
}

void Gc::destroyPayload(GcHeader* h) {
    if (h->type == GcType::List) {
        auto* list = reinterpret_cast<SList*>(h + 1);
        list->destroyStorage();
    } else if (h->type == GcType::Str) {
        // cons の flatten 結果は GC オブジェクトではないので明示的に返す。
        auto* s = reinterpret_cast<SStr*>(h + 1);
        if ((s->isComposite() || s->isLatin1()) && s->body)
            std::free(s->body);
    } else if (h->type == GcType::AppendLog) {
        destroyAppendLog(h + 1);
    }
}

} // namespace xyo
