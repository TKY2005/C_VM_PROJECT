#ifndef TKYC_INTEGER_MATH_HPP
#define TKYC_INTEGER_MATH_HPP

#include<cmath>
#include<cstdint>
#include<optional>

namespace tky {
// Match the ISA's unsigned operands and double-precision libm calculation.
// Never fold POW when its floating-to-uint32 conversion is out of range.
inline std::optional<uint32_t> integerPower(uint32_t base, uint32_t exponent) {
    const double result = std::pow(double(base), double(exponent));
    if (!std::isfinite(result) || result < 0 || result >= 4294967296.0) return {};
    return uint32_t(result);
}
inline uint32_t integerSquareRoot(uint32_t value) {
    return uint32_t(std::sqrt(double(value)));
}
}

#endif
