// Built without fast maths: see airproc/finite.h.
#include "airproc/finite.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>

#if defined(__FAST_MATH__) || defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
#error "src/finite.cpp must be built without -ffast-math (the build files do this): its tests are otherwise removed"
#endif

namespace airproc {

bool finiteBits(double v) { uint64_t b; std::memcpy(&b, &v, sizeof b); return (b & 0x7FF0000000000000ull) != 0x7FF0000000000000ull; }
bool finiteBits(float v) { uint32_t b; std::memcpy(&b, &v, sizeof b); return (b & 0x7F800000u) != 0x7F800000u; }
float finiteOrZero(float v) { return finiteBits(v) ? v : 0.0f; }

bool allFinite(const float* p, size_t n) {
    uint32_t all = 0;                                   // exponent all ones in any sample
    for (size_t i = 0; i < n; ++i) {
        uint32_t b;
        std::memcpy(&b, p + i, sizeof b);
        all |= uint32_t((b & 0x7F800000u) == 0x7F800000u);
    }
    return all == 0;
}

bool parseFinite(const std::string& text, double& v) {
    char* end = nullptr;
    double x = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !finiteBits(x)) return false;
    v = x;
    return true;
}

} // namespace airproc
