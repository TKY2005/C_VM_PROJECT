#ifndef TKYC_FLOAT32_HPP
#define TKYC_FLOAT32_HPP

#include<cstdint>
#include<string>

namespace tky {
// Decode a decimal literal to target binary32 bits. Throws on invalid/range
// errors; independent of the compiler process's locale and FP rounding mode.
uint32_t float32Bits(const std::string& literal);
}
#endif
