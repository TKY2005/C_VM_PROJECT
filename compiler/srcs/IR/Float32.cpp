#include<IR/Float32.hpp>
#include<IR/FloatEnvironment.hpp>
#include<charconv>
#include<cerrno>
#include<cmath>
#include<cstring>
#include<limits>
#include<stdexcept>
#if defined(__SSE__)
#include<xmmintrin.h>
#endif

namespace tky {
FloatEnvironment::FloatEnvironment() : savedErrno(errno) {
#if defined(__SSE__)
    control = _mm_getcsr();
#endif
    if (std::feholdexcept(&environment)) throw std::runtime_error("cannot preserve compiler floating environment");
    if (std::fesetenv(FE_DFL_ENV) || std::fesetround(FE_TONEAREST)) {
        std::fesetenv(&environment);
#if defined(__SSE__)
        _mm_setcsr(control);
#endif
        errno = savedErrno; throw std::runtime_error("cannot select compiler floating rounding");
    }
#if defined(__SSE__)
    _mm_setcsr(0x1f80);
#endif
}
FloatEnvironment::~FloatEnvironment() {
    std::fesetenv(&environment);
#if defined(__SSE__)
    _mm_setcsr(control);
#endif
    errno = savedErrno;
}
uint32_t float32Bits(const std::string& literal) {
    FloatEnvironment environment;
    static_assert(sizeof(float) == sizeof(uint32_t) && std::numeric_limits<float>::is_iec559,
                  "TKYC literal decoding requires IEEE 754 binary32 float");
    float value = 0;
    const auto parsed = std::from_chars(literal.data(), literal.data() + literal.size(), value,
                                        std::chars_format::fixed);
    if (parsed.ec == std::errc::result_out_of_range || !std::isfinite(value))
        throw std::runtime_error("floating literal exceeds float32 range");
    if (parsed.ec != std::errc{} || parsed.ptr != literal.data() + literal.size())
        throw std::runtime_error("invalid floating literal '" + literal + "'");
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}
}
