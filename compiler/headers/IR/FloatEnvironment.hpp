#ifndef TKYC_FLOAT_ENVIRONMENT_HPP
#define TKYC_FLOAT_ENVIRONMENT_HPP
#include<cfenv>

namespace tky {
// Compile-time numeric work uses target rounding without leaking host status,
// trap controls, rounding, FTZ/DAZ settings or errno to an embedding caller.
class FloatEnvironment {
    std::fenv_t environment;
    unsigned control = 0;
    int savedErrno = 0;
    public:
    FloatEnvironment();
    ~FloatEnvironment();
    FloatEnvironment(const FloatEnvironment&) = delete;
    FloatEnvironment& operator=(const FloatEnvironment&) = delete;
};
}
#endif
