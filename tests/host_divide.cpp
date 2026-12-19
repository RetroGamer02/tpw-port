// host_divide.cpp: the Mac's answers to the divisions an x86 traps (platform/host_linux.cpp, platform/host_win.cpp), for every kind of div and idiv the
// handler decodes: the divisor in a register or in memory (a displacement of 1 or 4 bytes, an absolute address, a scaled index),
// of 8, 16 and 32 bits (and 64 on x86-64). A division by zero answers a quotient of 0 and the dividend as the remainder;
// INT_MIN / -1 answers INT_MIN and a remainder of 0. Built for 32-bit x86 (-m32) and for x86-64, it is the check that the
// handler is right for each; on any other processor there is nothing to trap and nothing to test.
#if (defined(__linux__) || defined(_WIN32)) && (defined(__x86_64__) || defined(__i386__))
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>

#ifdef _WIN32
#include "host_win.h"
#define TPW_DIVIDE_LIKE_THE_MAC() tpw::win32::DivideLikeTheMac()
#else
#include "host_linux.h"
#define TPW_DIVIDE_LIKE_THE_MAC() tpw::host_linux::DivideLikeTheMac()
#endif

namespace tpw {   // what the host files call of the platform and of the log file, which this test does not link
int LogFileDescriptor() { return -1; }
#ifndef _WIN32   // (an inline function of log_file.h there)
void WriteScrubbed(int, const char*, size_t) {}
#endif
void EnsureScrubIdentity() {}
void Log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    std::fputc('\n', stderr);
    va_end(args);
}
}  // namespace tpw

static int gFailures = 0;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                               \
            ++gFailures;                                                                           \
        }                                                                                          \
    } while (0)

namespace {

int32_t gZero32 = 0;          // an absolute address (32-bit code) or RIP-relative operand (x86-64)

struct Pair { uint32_t quotient, remainder; };

// edx:eax / the divisor in the register ecx.
Pair IdivReg(int32_t dividend, int32_t divisor) {
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl %%ecx" : "+a"(eax), "=&d"(edx) : "c"(divisor) : "cc");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair DivReg(uint32_t dividend, uint32_t divisor) {
    uint32_t eax = dividend, edx = 0;
    __asm__ volatile("divl %%ecx" : "+a"(eax), "+d"(edx) : "c"(divisor) : "cc");
    return {eax, edx};
}
// The same with the divisor in memory, by the addressing form.
Pair IdivAbsolute(int32_t dividend) {   // [gZero32]: disp32 only in 32-bit code, RIP-relative in x86-64
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl %2" : "+a"(eax), "=&d"(edx) : "m"(gZero32) : "cc");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair IdivMemory(int32_t dividend, const int32_t* divisor) {   // [reg]
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl (%2)" : "+a"(eax), "=&d"(edx) : "r"(divisor) : "cc", "memory");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair IdivDisp8(int32_t dividend, const int32_t* divisor) {    // [reg + 4]
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl 4(%2)" : "+a"(eax), "=&d"(edx) : "r"(divisor) : "cc", "memory");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair IdivDisp32(int32_t dividend, const int32_t* divisor) {   // [reg + 1024]
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl 1024(%2)" : "+a"(eax), "=&d"(edx) : "r"(divisor) : "cc", "memory");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair IdivScaled(int32_t dividend, const int32_t* table, intptr_t index) {   // [reg + index * 4 + 8]
    int32_t eax = dividend, edx;
    __asm__ volatile("cltd\n\tidivl 8(%2,%3,4)" : "+a"(eax), "=&d"(edx) : "r"(table), "r"(index) : "cc", "memory");
    return {static_cast<uint32_t>(eax), static_cast<uint32_t>(edx)};
}
Pair DivMemoryUnsigned(uint32_t dividend, const uint32_t* divisor) {
    uint32_t eax = dividend, edx = 0;
    __asm__ volatile("divl (%2)" : "+a"(eax), "+d"(edx) : "r"(divisor) : "cc", "memory");
    return {eax, edx};
}
// 16 bits: dx:ax / cx (0x66 prefix).
Pair IdivReg16(int16_t dividend, int16_t divisor) {
    uint32_t eax = static_cast<uint32_t>(static_cast<uint16_t>(dividend)) | 0xABCD0000u, edx = 0x12340000u;
    uint32_t ecx = static_cast<uint16_t>(divisor);
    __asm__ volatile("cwtd\n\tidivw %%cx" : "+a"(eax), "+d"(edx) : "c"(ecx) : "cc");
    return {eax, edx};
}
Pair DivMemory16(uint16_t dividend, const int16_t* divisor) {
    uint32_t eax = dividend | 0xABCD0000u, edx = 0x12340000u;
    __asm__ volatile("divw (%2)" : "+a"(eax), "+d"(edx) : "r"(divisor) : "cc", "memory");
    return {eax, edx};
}
// 8 bits: ax / r/m8, AL the quotient and AH the remainder.
uint16_t IdivReg8(int16_t dividend, int8_t divisor) {
    uint32_t eax = 0xABCD0000u | static_cast<uint16_t>(dividend);
    uint32_t ecx = static_cast<uint8_t>(divisor);
    __asm__ volatile("idivb %%cl" : "+a"(eax) : "c"(ecx) : "cc");
    return static_cast<uint16_t>(eax);
}
uint16_t DivMemory8(uint16_t dividend, const uint8_t* divisor) {
    uint32_t eax = 0xABCD0000u | dividend;
    __asm__ volatile("divb (%1)" : "+a"(eax) : "r"(divisor) : "cc", "memory");
    return static_cast<uint16_t>(eax);
}
}  // namespace

#if defined(__x86_64__)
struct Pair64 { uint64_t quotient, remainder; };
static Pair64 IdivReg64(int64_t dividend, int64_t divisor) {
    int64_t rax = dividend, rdx;
    __asm__ volatile("cqto\n\tidivq %%rcx" : "+a"(rax), "=&d"(rdx) : "c"(divisor) : "cc");
    return {static_cast<uint64_t>(rax), static_cast<uint64_t>(rdx)};
}
static Pair64 DivMem64(uint64_t dividend, const uint64_t* divisor) {
    uint64_t rax = dividend, rdx = 0;
    __asm__ volatile("divq (%2)" : "+a"(rax), "+d"(rdx) : "r"(divisor) : "cc", "memory");
    return {rax, rdx};
}
#endif

int main() {
    TPW_DIVIDE_LIKE_THE_MAC();

    // ---- 32 bits, by zero: a quotient of 0, the dividend as the remainder
    Pair r = IdivReg(1234, 0);        CHECK(r.quotient == 0 && r.remainder == 1234);
    r = IdivReg(-77, 0);              CHECK(r.quotient == 0 && r.remainder == static_cast<uint32_t>(-77));
    r = DivReg(0xFFFFFFF0u, 0);       CHECK(r.quotient == 0 && r.remainder == 0xFFFFFFF0u);
    int32_t zeros[4] = {9, 0, 9, 9};
    r = IdivAbsolute(99);             CHECK(r.quotient == 0 && r.remainder == 99);
    r = IdivMemory(-50, &zeros[1]);   CHECK(r.quotient == 0 && r.remainder == static_cast<uint32_t>(-50));
    r = IdivDisp8(31, &zeros[0]);     CHECK(r.quotient == 0 && r.remainder == 31);
    static int32_t big[400] = {};     // a displacement of 1024 bytes: 256 words on
    big[0] = 7; big[256] = 0;
    r = IdivDisp32(-9, &big[0]);      CHECK(r.quotient == 0 && r.remainder == static_cast<uint32_t>(-9));
    r = IdivScaled(1000, zeros, -1);  CHECK(r.quotient == 0 && r.remainder == 1000);   // 8 + (-1 * 4): zeros[1]
    uint32_t uz[3] = {5, 0, 5};
    r = DivMemoryUnsigned(4321, &uz[1]); CHECK(r.quotient == 0 && r.remainder == 4321);

    // ---- INT_MIN / -1: a quotient of INT_MIN, a remainder of 0
    r = IdivReg(INT32_MIN, -1);       CHECK(r.quotient == static_cast<uint32_t>(INT32_MIN) && r.remainder == 0);
    int32_t m1 = -1;
    r = IdivMemory(INT32_MIN, &m1);   CHECK(r.quotient == static_cast<uint32_t>(INT32_MIN) && r.remainder == 0);

    // ---- 16 bits (the upper half of each register is left as it was)
    Pair r16 = IdivReg16(1234, 0);    CHECK((r16.quotient & 0xFFFF) == 0 && (r16.remainder & 0xFFFF) == 1234);
    CHECK((r16.quotient >> 16) == 0xABCD && (r16.remainder >> 16) == 0x1234);   // the upper halves are left as they were
    int16_t z16 = 0;
    r16 = DivMemory16(4000, &z16);    CHECK((r16.quotient & 0xFFFF) == 0 && (r16.remainder & 0xFFFF) == 4000);
    r16 = IdivReg16(INT16_MIN, -1);   CHECK((r16.quotient & 0xFFFF) == 0x8000 && (r16.remainder & 0xFFFF) == 0);

    // ---- 8 bits: AL the quotient, AH the remainder
    uint16_t r8 = IdivReg8(5, 0);     CHECK((r8 & 0xFF) == 0 && (r8 >> 8) == 5);
    uint8_t z8 = 0;
    r8 = DivMemory8(7, &z8);          CHECK((r8 & 0xFF) == 0 && (r8 >> 8) == 7);

#if defined(__x86_64__)
    Pair64 q = IdivReg64(5, 0);       CHECK(q.quotient == 0 && q.remainder == 5);
    q = IdivReg64(INT64_MIN, -1);     CHECK(q.quotient == static_cast<uint64_t>(INT64_MIN) && q.remainder == 0);
    uint64_t z64 = 0;
    q = DivMem64(123456789012ull, &z64); CHECK(q.quotient == 0 && q.remainder == 123456789012ull);
#endif

    // ---- a division that does not trap is untouched
    r = IdivReg(1234, 7);             CHECK(r.quotient == 176 && r.remainder == 2);
    r = DivReg(100, 3);               CHECK(r.quotient == 33 && r.remainder == 1);
    r = IdivMemory(-100, &m1);        CHECK(r.quotient == 100 && r.remainder == 0);
    r16 = IdivReg16(100, 7);          CHECK((r16.quotient & 0xFFFF) == 14 && (r16.remainder & 0xFFFF) == 2);
    r8 = IdivReg8(100, 7);            CHECK((r8 & 0xFF) == 14 && (r8 >> 8) == 2);

    if (gFailures == 0) std::printf("host_divide: all divisions answered as the Mac does (%zu-bit x86)\n", sizeof(void*) * 8);
    return gFailures == 0 ? 0 : 1;
}
#else
int main() { return 0; }   // nothing traps here
#endif
