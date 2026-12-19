#pragma once

#include <cstdint>
#include "platform/arena.h"

namespace tpw {
#if UINTPTR_MAX == 0xFFFFFFFFu
// On a 32-bit host every process address fits in Ptr32, so InArena cannot identify allocator ownership.
bool ArenaOwns(const void* address);
#else
// The 64-bit arena is one reserved range; retain the existing range-based ownership test there.
inline bool ArenaOwns(const void* address) { return InArena(address); }
#endif
}  // namespace tpw
