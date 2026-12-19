// arena.cpp: the allocator behind Ptr32 (include/platform/arena.h, include/Ptr32.h).
//
// One range of address space, reserved once and committed by the system as it is touched.
// Small blocks come from size classes with a free list each (16-byte steps up to 512
// bytes, then powers of two up to 1 MB); a class's memory is never given to another
// class. Larger blocks are cut from the range in 64 KB steps and kept, when freed, in a
// list that later large requests search first. Every block has a 16-byte header in front
// of it with its size and class.
//
// Self-contained (the C++ library and mmap only), so that test libraries can link it
// without the rest of the platform layer.
#include "platform/arena.h"

// TPW_PORT_FIX win Reserve/Carve | Mac: mmap reserves the arena's range and the system commits each page when it is first touched | Port: on Windows VirtualAlloc reserves the range and Carve commits it up to the new top, 4 MB at a time | Why: Windows has no mmap and commits nothing on touch, and a file read into an uncommitted page fails instead of faulting; contributed by samueleagle91 (tpw-port PR #1)
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "log_file.h"   // the failure reports go to the log file too

#if UINTPTR_MAX == 0xFFFFFFFFu
// TPW_PORT_FIX host32 ArenaAlloc/ArenaFree/ArenaOffset | Mac: one reserved range of address space (0xF0000000 bytes) that every Ptr32 is an offset into | Port: on a 32-bit host the arena is the heap itself with its base at 0, so a Ptr32's offset is the block's own address, every address can be kept in a 32-bit field, and a block is a 16-byte-aligned heap block behind its 16-byte header | Why: a 32-bit process cannot reserve that range; with the base at 0 the offset is also the host address (as on a 4 GB-aligned 64-bit arena, where gMslMacAddressHigh is 0), so the translation's other pointer model, a 32-bit word, names the same bytes as its Ptr32s
#ifdef _WIN32
#include <malloc.h>
#endif
namespace tpw {

uint8_t* gArenaBase = nullptr;   // 0: an offset is an address (platform/arena.h)

namespace {

constexpr size_t kHeader = 16;
constexpr uint32_t kLive = 0x4c495645, kFree = 0x46524545;

struct Header {
    uint64_t size;     // what the caller asked for
    uint32_t bin;      // next header in the ownership registry (a 32-bit address); no size class here
    uint32_t state;    // kLive or kFree
};
static_assert(sizeof(Header) == kHeader, "arena block header");

// online.cpp keeps every word from 0xF0000000 up for its table handles, so no block may be there. A process on a 64-bit system
// can be given addresses that high (the system puts big blocks just under the libraries it maps near the top of 4 GB), so the
// free span that starts at 0xF0000000 is reserved, with no access, before the first block: nothing else is then given an address
// in it, and what lies above the span is already something else's (a library, the stack). The span is as long as the free
// space goes, found by halving, because the libraries and the stack are in the way of a longer one. Where nothing can be had
// (a system whose processes stop lower, where there are no such addresses) the check in ArenaAlloc remains.
constexpr uintptr_t kTopBase = 0xF0000000u;
constexpr size_t kTopLimit = 0x0FFF0000u;     // to 0xFFFF0000: the last 64 KB are never mapped
constexpr size_t kTopStep = 0x10000u;         // the granularity of the reservation (a block of 128 KB or more cannot fit in less)

// Reserves [kTopBase, kTopBase + length); false if any of it is taken.
bool TryReserveTop(size_t length) {
#ifdef _WIN32
    return VirtualAlloc(reinterpret_cast<void*>(kTopBase), length, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
#else
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#ifdef MAP_FIXED_NOREPLACE
    flags |= MAP_FIXED_NOREPLACE;
#endif
    void* top = mmap(reinterpret_cast<void*>(kTopBase), length, PROT_NONE, flags, -1, 0);
    if (top == MAP_FAILED) return false;
    if (top == reinterpret_cast<void*>(kTopBase)) return true;
    munmap(top, length);   // a hint the system did not take
    return false;
#endif
}

void ReleaseTop(size_t length) {
#ifdef _WIN32
    VirtualFree(reinterpret_cast<void*>(kTopBase), 0, MEM_RELEASE);
    (void)length;
#else
    munmap(reinterpret_cast<void*>(kTopBase), length);
#endif
}

void ReserveTop() {
    if (TryReserveTop(kTopLimit)) return;   // the whole range was free
    size_t good = 0, bad = kTopLimit;       // good: a length that was free; bad: one that was not
    while (bad - good > kTopStep) {
        const size_t mid = good + ((bad - good) / 2 & ~(kTopStep - 1));
        if (mid == good) break;
        if (TryReserveTop(mid)) { ReleaseTop(mid); good = mid; } else { bad = mid; }
    }
    if (good != 0) TryReserveTop(good);
}

// Never destroyed: the game's global objects free arena blocks from their destructors while the program exits.
std::mutex& gLock = *new std::mutex;
size_t gLive = 0;   // the sizes asked for in the live blocks
size_t gPeak = 0;   // the most gLive has been

// InArena means that a pointer fits the 32-bit pointer model, not that ArenaAlloc made it. Track exact live allocations
// separately so the global operator delete can distinguish these blocks from ordinary malloc/new allocations. The link
// occupies Header::bin, which is otherwise unused on this host; the registry itself never allocates and cannot recurse
// through operator new.
constexpr size_t kRegistryBuckets = 1024;
static_assert((kRegistryBuckets & (kRegistryBuckets - 1)) == 0, "registry bucket count is a power of two");
Header* gRegistry[kRegistryBuckets] = {};

size_t RegistryBucket(const void* block) {
    return (reinterpret_cast<uintptr_t>(block) >> 4) & (kRegistryBuckets - 1);
}
Header* RegistryNext(const Header* header) {
    return reinterpret_cast<Header*>(static_cast<uintptr_t>(header->bin));
}
void SetRegistryNext(Header* header, Header* next) {
    header->bin = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(next));
}
Header* FindBlockLocked(const void* block, Header** previousOut = nullptr) {
    Header* previous = nullptr;
    for (Header* header = gRegistry[RegistryBucket(block)]; header != nullptr; header = RegistryNext(header)) {
        if (reinterpret_cast<const uint8_t*>(header) + kHeader == block) {
            if (previousOut != nullptr) *previousOut = previous;
            return header;
        }
        previous = header;
    }
    if (previousOut != nullptr) *previousOut = nullptr;
    return nullptr;
}

[[noreturn]] void Fail(const char* what, const void* address) {
    ::tpw::LogRawF("arena: %s (%p)\n", what, address);
    std::abort();
}

}  // namespace

uint8_t* ArenaBase() { return gArenaBase; }

void* ArenaAlloc(size_t size) {
    static const bool reserved = (ReserveTop(), true);
    (void)reserved;
    if (size > SIZE_MAX - kHeader - 16) return nullptr;
    const size_t total = kHeader + size;
#ifdef _WIN32
    void* raw = _aligned_malloc(total, 16);
#else
    void* raw = nullptr;
    if (posix_memalign(&raw, 16, total) != 0) raw = nullptr;
#endif
    if (raw == nullptr) return nullptr;   // the address space is used up
    // The fallback of ReserveTop: a block that reaches the table handles' range is refused, as a full arena refuses.
    const uintptr_t rawAddress = reinterpret_cast<uintptr_t>(raw);
    if (rawAddress >= kTopBase || total > kTopBase - rawAddress) {
#ifdef _WIN32
        _aligned_free(raw);
#else
        std::free(raw);
#endif
        return nullptr;
    }
    Header* header = static_cast<Header*>(raw);
    header->size = size;
    header->state = kLive;
    {
        std::lock_guard<std::mutex> lock(gLock);
        const size_t bucket = RegistryBucket(reinterpret_cast<uint8_t*>(header) + kHeader);
        SetRegistryNext(header, gRegistry[bucket]);
        gRegistry[bucket] = header;
        gLive += size;
        if (gLive > gPeak) gPeak = gLive;
    }
    return reinterpret_cast<uint8_t*>(header) + kHeader;
}

void* ArenaAllocZeroed(size_t size) {
    void* block = ArenaAlloc(size);
    if (block != nullptr) std::memset(block, 0, size);
    return block;
}

void ArenaFree(void* block) {
    if (block == nullptr) return;
    if ((reinterpret_cast<uintptr_t>(block) & 15) != 0) Fail("freeing a block that is not from the arena", block);
    Header* header = nullptr;
    {
        std::lock_guard<std::mutex> lock(gLock);
        Header* previous = nullptr;
        header = FindBlockLocked(block, &previous);
        if (header == nullptr)
            Fail("freeing what is not a block", block);
        // Remove it before returning its storage to malloc: a concurrent ownership query must not claim a freed block.
        Header* next = RegistryNext(header);
        if (previous != nullptr) SetRegistryNext(previous, next);
        else gRegistry[RegistryBucket(block)] = next;
        SetRegistryNext(header, nullptr);
        if (header->state != kLive) Fail(header->state == kFree ? "block freed twice" : "freeing what is not a block", block);
        header->state = kFree;
        gLive -= static_cast<size_t>(header->size);
    }
#ifdef _WIN32
    _aligned_free(header);
#else
    std::free(header);
#endif
}

size_t ArenaSize(const void* block) {
    if (block == nullptr || (reinterpret_cast<uintptr_t>(block) & 15) != 0)
        Fail("size of what is not a live block", block);
    std::lock_guard<std::mutex> lock(gLock);
    const Header* header = FindBlockLocked(block);
    if (header == nullptr || header->state != kLive) Fail("size of what is not a live block", block);
    return static_cast<size_t>(header->size);
}

bool ArenaOwns(const void* address) {
    if (address == nullptr || (reinterpret_cast<uintptr_t>(address) & 15) != 0) return false;
    std::lock_guard<std::mutex> lock(gLock);
    const Header* header = FindBlockLocked(address);
    return header != nullptr && header->state == kLive;
}

bool InArena(const void* address) { return address != nullptr; }   // every address is, with the base at 0

uint32_t ArenaOffset(const void* address) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(address)); }

size_t ArenaLiveBytes() {
    std::lock_guard<std::mutex> lock(gLock);
    return gLive;
}

size_t ArenaHighWater() {
    std::lock_guard<std::mutex> lock(gLock);
    return gPeak;
}

}  // namespace tpw
#else   // 64-bit host: the reserved range below

namespace tpw {

uint8_t* gArenaBase = nullptr;

namespace {

constexpr size_t kArenaBytes = 0xF0000000u;   // under 4 GB: every offset fits in 32 bits
constexpr size_t kHeader = 16;
constexpr size_t kSmallStep = 16, kSmallLimit = 512;
constexpr size_t kLargeLimit = size_t(1) << 20, kLargeStep = size_t(1) << 16;
constexpr int kSmallClasses = kSmallLimit / kSmallStep;   // 16, 32, ... 512
constexpr int kPowerClasses = 11;                         // 1 KB, 2 KB, ... 1 MB
constexpr int kLargeClass = kSmallClasses + kPowerClasses;
constexpr uint32_t kLive = 0x4c495645, kFree = 0x46524545;

struct Header {
    uint64_t size;     // what the caller asked for
    uint32_t bin;      // size class, or kLargeClass
    uint32_t state;    // kLive or kFree
};
static_assert(sizeof(Header) == kHeader, "arena block header");

struct LargeHole {
    size_t offset, bytes;   // of the whole block, header included
};

// Never destroyed: the game's global objects free arena blocks from their destructors
// while the program exits.
std::mutex& gLock = *new std::mutex;
size_t gTop = 0;                               // first byte never handed out
size_t gLive = 0;                              // the sizes asked for in the live blocks
void* gFreeLists[kSmallClasses + kPowerClasses];
std::vector<LargeHole>* gHoles = nullptr;
#ifdef _WIN32
constexpr size_t kCommitStep = size_t(4) << 20;
size_t gCommitted = 0;   // the bytes from the base that are committed
#endif

[[noreturn]] void Fail(const char* what, const void* address) {
    ::tpw::LogRawF("arena: %s (%p)\n", what, address);
    std::abort();
}

// The range starts on a 4 GB boundary when the system allows it, so that an arena offset is also the low half of the host address
// (the translation's other pointer model, a 32-bit word and gMslMacAddressHigh, then names the same byte). mmap reserves 4 GB more
// than the arena and gives back what lies outside the aligned range.
constexpr uint64_t kAlign = uint64_t(1) << 32;

#ifndef _WIN32
void* MapAligned() {
    void* wide = mmap(nullptr, kArenaBytes + kAlign, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (wide == MAP_FAILED) return mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    const uintptr_t start = reinterpret_cast<uintptr_t>(wide);
    const uintptr_t aligned = (start + kAlign - 1) & ~(kAlign - 1);
    if (aligned > start) munmap(wide, aligned - start);
    const uintptr_t end = start + kArenaBytes + kAlign, used = aligned + kArenaBytes;
    if (end > used) munmap(reinterpret_cast<void*>(used), end - used);
    return reinterpret_cast<void*>(aligned);
}
#endif

void Reserve() {
    if (gArenaBase != nullptr) return;
#ifdef _WIN32
    // Windows: reserve the wider range to find an aligned address, free it and reserve the aligned part (another thread may take
    // it between the two; the arena then starts wherever the system puts it).
    void* base = nullptr;
    if (void* wide = VirtualAlloc(nullptr, kArenaBytes + kAlign, MEM_RESERVE, PAGE_READWRITE)) {
        const uintptr_t aligned = (reinterpret_cast<uintptr_t>(wide) + kAlign - 1) & ~(kAlign - 1);
        VirtualFree(wide, 0, MEM_RELEASE);
        base = VirtualAlloc(reinterpret_cast<void*>(aligned), kArenaBytes, MEM_RESERVE, PAGE_READWRITE);
    }
    if (base == nullptr) base = VirtualAlloc(nullptr, kArenaBytes, MEM_RESERVE, PAGE_READWRITE);
    if (base == nullptr) Fail("could not reserve the address range", nullptr);
#else
    void* base = MapAligned();
    if (base == MAP_FAILED) Fail("could not reserve the address range", nullptr);
#endif
    gArenaBase = static_cast<uint8_t*>(base);
    gTop = 4096;   // offset 0 is the null pointer; the first page stays unused
    gHoles = new std::vector<LargeHole>;
}

// The class of a small or medium size and the bytes a block of that class holds.
int ClassOf(size_t size, size_t& capacity) {
    if (size <= kSmallLimit) {
        const size_t steps = size == 0 ? 1 : (size + kSmallStep - 1) / kSmallStep;
        capacity = steps * kSmallStep;
        return static_cast<int>(steps) - 1;
    }
    int bin = kSmallClasses;
    capacity = 1024;
    while (capacity < size) {
        capacity <<= 1;
        ++bin;
    }
    return bin;
}

void* Carve(size_t bytes) {
    if (bytes > kArenaBytes - gTop) return nullptr;
#ifdef _WIN32
    if (gTop + bytes > gCommitted) {
        size_t end = (gTop + bytes + kCommitStep - 1) / kCommitStep * kCommitStep;
        if (end > kArenaBytes) end = kArenaBytes;
        if (VirtualAlloc(gArenaBase + gCommitted, end - gCommitted, MEM_COMMIT, PAGE_READWRITE) == nullptr) return nullptr;
        gCommitted = end;
    }
#endif
    void* block = gArenaBase + gTop;
    gTop += bytes;
    return block;
}

Header* HeaderOf(const void* block) {
    return reinterpret_cast<Header*>(const_cast<uint8_t*>(static_cast<const uint8_t*>(block)) - kHeader);
}

}  // namespace

uint8_t* ArenaBase() {
    std::lock_guard<std::mutex> lock(gLock);
    Reserve();
    return gArenaBase;
}

void* ArenaAlloc(size_t size) {
    std::lock_guard<std::mutex> lock(gLock);
    Reserve();
    Header* header = nullptr;
    if (size <= kLargeLimit) {
        size_t capacity;
        const int bin = ClassOf(size, capacity);
        if (gFreeLists[bin] != nullptr) {
            void* block = gFreeLists[bin];
            std::memcpy(&gFreeLists[bin], block, sizeof(void*));
            header = HeaderOf(block);
        } else {
            header = static_cast<Header*>(Carve(kHeader + capacity));
            if (header == nullptr) return nullptr;
        }
        header->bin = static_cast<uint32_t>(bin);
    } else {
        const size_t bytes = (kHeader + size + kLargeStep - 1) / kLargeStep * kLargeStep;
        // A freed large block is taken again when the request fills at least three
        // quarters of it; the smallest such one.
        size_t best = gHoles->size();
        for (size_t i = 0; i < gHoles->size(); ++i) {
            const LargeHole& hole = (*gHoles)[i];
            if (hole.bytes < bytes || hole.bytes - bytes > hole.bytes / 4) continue;
            if (best == gHoles->size() || hole.bytes < (*gHoles)[best].bytes) best = i;
        }
        if (best != gHoles->size()) {
            header = reinterpret_cast<Header*>(gArenaBase + (*gHoles)[best].offset);
            gHoles->erase(gHoles->begin() + static_cast<std::ptrdiff_t>(best));
        } else {
            header = static_cast<Header*>(Carve(bytes));
            if (header == nullptr) return nullptr;
        }
        header->bin = kLargeClass;
    }
    header->size = size;
    header->state = kLive;
    gLive += size;
    return reinterpret_cast<uint8_t*>(header) + kHeader;
}

void* ArenaAllocZeroed(size_t size) {
    void* block = ArenaAlloc(size);
    if (block != nullptr) std::memset(block, 0, size);
    return block;
}

void ArenaFree(void* block) {
    if (block == nullptr) return;
    std::lock_guard<std::mutex> lock(gLock);
    if (gArenaBase == nullptr || static_cast<uint8_t*>(block) < gArenaBase + kHeader ||
        static_cast<uint8_t*>(block) >= gArenaBase + gTop) {
        Fail("freeing a block that is not from the arena", block);
    }
    Header* header = HeaderOf(block);
    if (header->state != kLive) Fail(header->state == kFree ? "block freed twice" : "freeing what is not a block", block);
    header->state = kFree;
    gLive -= header->size;
    if (header->bin == kLargeClass) {
        const size_t bytes = (kHeader + header->size + kLargeStep - 1) / kLargeStep * kLargeStep;
        gHoles->push_back({static_cast<size_t>(reinterpret_cast<uint8_t*>(header) - gArenaBase), bytes});
    } else {
        std::memcpy(block, &gFreeLists[header->bin], sizeof(void*));
        gFreeLists[header->bin] = block;
    }
}

size_t ArenaSize(const void* block) {
    const Header* header = HeaderOf(block);
    if (!InArena(block) || header->state != kLive) Fail("size of what is not a live block", block);
    return header->size;
}

bool InArena(const void* address) {
    const uint8_t* p = static_cast<const uint8_t*>(address);
    return gArenaBase != nullptr && p >= gArenaBase && p < gArenaBase + kArenaBytes;
}

uint32_t ArenaOffset(const void* address) {
    if (!InArena(address)) Fail("an address outside the arena cannot be kept in a 32-bit pointer field", address);
    return static_cast<uint32_t>(static_cast<const uint8_t*>(address) - gArenaBase);
}

size_t ArenaLiveBytes() {
    std::lock_guard<std::mutex> lock(gLock);
    return gLive;
}

size_t ArenaHighWater() {
    std::lock_guard<std::mutex> lock(gLock);
    return gTop;
}

}  // namespace tpw
#endif  // UINTPTR_MAX
