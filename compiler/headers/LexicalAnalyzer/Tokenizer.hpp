#ifndef TKYC_TOKENIZER_HPP
#define TKYC_TOKENIZER_HPP

#include<string>
#include<vector>

namespace tky {
enum class TokenType { Name, Type, Keyword, Integer, Float, String, Operator, Punctuation, End, Assembly, SourceBoundary };

struct Token {
    std::string tokenstr;
    TokenType type = TokenType::End;
    int row = 1, column = 1;
    std::string sourceFile;
    // Original UTF-8 byte span, populated by Compiler after preprocessing.
    size_t sourceOffset = 0, sourceLength = 0;
};

class ErrorBucket;
class Tokenizer {
    public:
    std::vector<Token> tokenize(const std::string& source, ErrorBucket& errors,
                                const std::string& sourceFile = "") const;
};
bool isBuiltinType(const std::string& name);
std::string decodeString(const Token& token);
}
#endif
