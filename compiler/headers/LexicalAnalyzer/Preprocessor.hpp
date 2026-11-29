#ifndef TKYC_PREPROCESSOR_HPP
#define TKYC_PREPROCESSOR_HPP

#include<ErrorHandler/ErrorHandler.hpp>
#include<map>
#include<set>

namespace tky {
struct PreprocessResult {
    std::string source;
    // One original location for each output byte, including macro expansions.
    std::vector<Token> locations;
};
class Preprocessor {
    public:
    PreprocessResult process(const std::string& source, ErrorBucket& errors,
                             const std::string& file = "") const;
};
}
#endif
