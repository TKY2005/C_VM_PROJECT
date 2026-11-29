#ifndef TKYC_ERRORHANDLER_HPP
#define TKYC_ERRORHANDLER_HPP

#include<LexicalAnalyzer/Tokenizer.hpp>
#include<ostream>
#include<map>

namespace tky {
struct Error {
    Token token;
    std::string stage, message;
};
class ErrorBucket {
    public:
    std::vector<Error> errors;
    std::vector<Error> warnings;
    std::map<std::string, std::vector<std::string>> sourceLines;
    void add(const Token& token, const std::string& stage, const std::string& message);
    void warn(const Token& token, const std::string& stage, const std::string& message);
    void addSource(const std::string& file, const std::string& source);
    bool hasFailed() const { return !errors.empty(); }
    void reportErrors(std::ostream& output) const;
    void reportWarnings(std::ostream& output) const;
};
}
#endif
