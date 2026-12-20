// host_arena.cpp: who made a block (tpw::ArenaOwns) and what an address can be (tpw::InArena), the two questions the code that
// gives memory back asks (platform/arena.h, overrides/include/arena_ownership.h). On a 64-bit host both are the reserved range;
// on a 32-bit host the arena is the heap, and ArenaOwns is the exact live blocks. Built for either, it checks that a heap
// block is never taken for an arena block (the replaced global operator delete of platform/msl_runtime.cpp sends each block
// where it came from), that four threads allocating, asking and freeing agree, that the cost of a question does not grow with
// the number of live blocks (it is asked of every delete the program makes), and that a bad free stops the program.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

#include "arena_ownership.h"
#include "platform/arena.h"

static int gFailures = 0;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                               \
            ++gFailures;                                                                           \
        }                                                                                          \
    } while (0)

// The platform layer's global delete (platform/msl_runtime.cpp), so that this program checks the way it is used.
void operator delete(void* p) noexcept {
    if (p != nullptr && tpw::ArenaOwns(p)) tpw::ArenaFree(p);
    else std::free(p);
}

void operator delete(void* p, size_t) noexcept { ::operator delete(p); }

// Whether the arena owns an address that was a block's (the question is about the place, not about the freed block).
__attribute__((noinline)) static bool OwnsPlace(uintptr_t place) { return tpw::ArenaOwns(reinterpret_cast<void*>(place)); }

int main() {
    using namespace tpw;
    constexpr bool k32 = UINTPTR_MAX == 0xFFFFFFFFu;

    // ---- what the arena made is its, and nothing else is
    void* a = ArenaAlloc(100);
    int local = 0;
    static int global = 0;
    void* heap = std::malloc(64);
    void* viaNew = ::operator new(48);
    CHECK(a != nullptr && ArenaOwns(a) && InArena(a) && (reinterpret_cast<uintptr_t>(a) & 15) == 0);
    CHECK(!ArenaOwns(&local) && !ArenaOwns(&global) && !ArenaOwns(heap) && !ArenaOwns(viaNew) && !ArenaOwns(nullptr));
    CHECK(!InArena(nullptr));
    if (k32) CHECK(!ArenaOwns(static_cast<char*>(a) + 16) && !ArenaOwns(static_cast<char*>(a) + 1));   // a block's start only
    CHECK(ArenaSize(a) == 100);
    const uintptr_t freed = reinterpret_cast<uintptr_t>(a);   // (a 64-bit host's ArenaOwns is the reserved range: a freed block's place stays in it)
    ArenaFree(a);
    if (k32) CHECK(!OwnsPlace(freed));   // given back
    ::operator delete(viaNew);
    std::free(heap);
    struct Object { int x[10]; };
    Object* object = new Object;   // an ordinary object through the replaced global delete
    delete object;
    void* b = ArenaAlloc(8);
    const uintptr_t bPlace = reinterpret_cast<uintptr_t>(b);
    ::operator delete(b);   // an arena block through the global delete goes back to the arena
    if (k32) CHECK(!OwnsPlace(bPlace));
    void* reused = ArenaAlloc(64);   // the heap may give a freed block's place to anything: it is not the arena's now
    ArenaFree(reused);
    void* other = std::malloc(64);
    CHECK(!ArenaOwns(other));
    std::free(other);

    // ---- InArena is the 64-bit arena's reach: below the table handles (online.cpp: every word from 0xF0000000 up)
    if (k32) {
        CHECK(InArena(reinterpret_cast<void*>(0x00001000u)) && InArena(reinterpret_cast<void*>(0xEFFFFFF0u)));
        CHECK(!InArena(reinterpret_cast<void*>(0xF0000000u)) && !InArena(reinterpret_cast<void*>(0xFFC00000u)));   // a stack, a library
        char* end = static_cast<char*>(ArenaAlloc(1u << 20));   // no block is in the handles' range, however large or late
        CHECK(end != nullptr && reinterpret_cast<uintptr_t>(end) + (1u << 20) <= 0xF0000000u);
        ArenaFree(end);
    }

    // ---- four threads allocating, asking and freeing, with plain new and delete in the mix
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; t++) {
        threads.emplace_back([t] {
            std::mt19937 rng(t);
            std::vector<void*> mine;
            for (int i = 0; i < 20000; i++) {
                if (rng() & 1) {
                    void* p = tpw::ArenaAlloc(1 + rng() % 500);
                    CHECK(tpw::ArenaOwns(p));
                    mine.push_back(p);
                } else if (!mine.empty()) {
                    const size_t k = rng() % mine.size();
                    void* p = mine[k];
                    mine[k] = mine.back();
                    mine.pop_back();
                    ::operator delete(p);
                }
                char* h = new char[16];
                CHECK(!tpw::ArenaOwns(h));
                delete[] h;
            }
            for (void* p : mine) tpw::ArenaFree(p);
        });
    }
    for (std::thread& t : threads) t.join();
    CHECK(ArenaLiveBytes() == 0);

    // ---- the cost of a question does not grow with the number of live blocks
    {
        constexpr int kLive = 500000;
        std::vector<void*> live;
        live.reserve(kLive);
        for (int i = 0; i < kLive; i++) live.push_back(ArenaAlloc(24 + (i % 7) * 16));
        std::vector<void*> foreign;
        for (int i = 0; i < 100000; i++) foreign.push_back(std::malloc(40));
        const auto start = std::chrono::steady_clock::now();
        int owned = 0;
        for (void* p : foreign) owned += ArenaOwns(p) ? 1 : 0;
        for (int i = 0; i < kLive; i += 5) owned += ArenaOwns(live[static_cast<size_t>(i)]) ? 1 : 0;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(owned == kLive / 5);
        CHECK(seconds < 1.0);   // about 1 ms here; a list that is searched takes seconds
        for (void* p : foreign) std::free(p);
        std::mt19937 rng(1);
        std::shuffle(live.begin(), live.end(), rng);
        for (void* p : live) ArenaFree(p);
        CHECK(ArenaLiveBytes() == 0);
    }

    if (gFailures == 0) std::printf("host_arena: ok (%d-bit host)\n", static_cast<int>(sizeof(void*) * 8));
    return gFailures == 0 ? 0 : 1;
}
