// port_endian.h: byte order of the host, for the places where the port itself (not the Mac's code) reorders bytes.
#pragma once
#include <cstdint>

namespace tpw {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
constexpr bool kBigEndianHost = true;
#else
constexpr bool kBigEndianHost = false;
#endif
// A word read natively from big-endian (Mac) data, or to be written as such: reversed on a little-endian host only.
inline uint32_t BigEndian32(uint32_t value) { return kBigEndianHost ? value : __builtin_bswap32(value); }
}  // namespace tpw
