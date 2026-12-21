#include<LexicalAnalyzer/Tokenizer.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<cctype>
#include<set>

namespace tky {
bool isBuiltinType(const std::string& name) {
    static const std::set<std::string> names {"void", "char", "bool", "int", "uint", "float",
        "int8", "uint8", "int16", "uint16", "int32", "uint32", "float32"};
    return names.count(name) != 0;
}
std::string decodeString(const Token& token) {
    std::string result;
    for (size_t i = 1; i + 1 < token.tokenstr.size(); ++i) {
        char c = token.tokenstr[i];
        if (c == '\\') {
            c = token.tokenstr[++i];
            if (c == 'n') c = '\n'; else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t'; else if (c == '0') c = '\0';
        }
        result += c;
    }
    return result;
}
std::vector<Token> Tokenizer::tokenize(const std::string& source, ErrorBucket& errors,
                                      const std::string& file) const {
    static const std::set<std::string> keywords {"struct", "funcptr", "if", "else", "for", "while",
        "switch", "case", "default", "break", "return", "import", "const", "static", "extern", "private", "sizeof", "bitseq", "ADDRESS", "ALIGN", "SECTION", "DEFAULT", "NONE", "__asm", "__interrupt", "__freestanding", "__entry"};
    static const std::vector<std::string> operators {"...", "**=", "<<=", ">>=", "**", "->", "++", "--", "<<", ">>", "<=", ">=",
        "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=",
        "+", "-", "*", "/", "%", "!", "~", "&", "|", "^", "=", "<", ">", "@", "$"};
    std::vector<Token> result;
    int row = 1, column = 1;
    size_t i = 0;
    auto advance = [&]() { if (source[i++] == '\n') { ++row; column = 1; } else ++column; };
    while (i < source.size()) {
        unsigned char c = static_cast<unsigned char>(source[i]);
        if (std::isspace(c)) { advance(); continue; }
        size_t begin = i;
        Token token {"", TokenType::Punctuation, row, column, file};
        if (std::isalpha(c) || c == '_') {
            do { advance(); } while (i < source.size() &&
                (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '_'));
            token.tokenstr = source.substr(begin, i - begin);
            token.type = isBuiltinType(token.tokenstr) ? TokenType::Type :
                keywords.count(token.tokenstr) ? TokenType::Keyword : TokenType::Name;
        } else if (std::isdigit(c)) {
            token.type = TokenType::Integer;
            while (i < source.size() && std::isdigit(static_cast<unsigned char>(source[i]))) advance();
            if (i + 1 < source.size() && source[i] == '.' && std::isdigit(static_cast<unsigned char>(source[i + 1]))) {
                token.type = TokenType::Float; advance();
                while (i < source.size() && std::isdigit(static_cast<unsigned char>(source[i]))) advance();
            }
            if (i < source.size() && (std::isalpha(static_cast<unsigned char>(source[i])) || source[i] == '_'))
                errors.add(token, "tokenizer", "invalid suffix on numeric literal");
        } else if (c == '"') {
            token.type = TokenType::String; advance();
            bool closed = false;
            while (i < source.size() && source[i] != '\n' && source[i] != '\r') {
                if (source[i] == '"') { advance(); closed = true; break; }
                if (source[i] == '\\') {
                    advance();
                    if (i == source.size() || source[i] == '\n' || source[i] == '\r') break;
                    if (std::string("\"\\nrt0").find(source[i]) == std::string::npos)
                        errors.add({"", TokenType::String, row, column, file}, "tokenizer", "invalid string escape");
                }
                advance();
            }
            if (!closed) errors.add(token, "tokenizer", "unterminated string literal");
        } else {
            bool found = false;
            for (const auto& op : operators) if (source.compare(i, op.size(), op) == 0) {
                for (size_t j = 0; j < op.size(); ++j) advance();
                token.type = TokenType::Operator; found = true; break;
            }
            if (!found) {
                if (std::string("(){}[];,:.").find(char(c)) == std::string::npos)
                    errors.add(token, "tokenizer", "unexpected character");
                advance();
            }
        }
        token.tokenstr = source.substr(begin, i - begin);
        result.push_back(std::move(token));
        if (result.back().tokenstr == "__asm") {
            // Assembly has its own lexical grammar. Preserve each physical line,
            // bypassing C numeric/string/operator rules and retaining source maps.
            while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i]))) advance();
            const bool block = i < source.size() && source[i] == '{';
            if (block) { result.push_back({"{", TokenType::Punctuation, row, column, file}); advance(); }
            while (i < source.size()) {
                if (source[i] == '}' || (!block && source.compare(i, 5, "__asm") == 0 &&
                    (i + 5 == source.size() || !(std::isalnum(static_cast<unsigned char>(source[i + 5])) || source[i + 5] == '_')))) break;
                if (source[i] == '\n' || source[i] == '\r') {
                    advance(); if (!block) break; else continue;
                }
                Token line {"", TokenType::Assembly, row, column, file};
                size_t start = i;
                while (i < source.size() && source[i] != '\n' && source[i] != '\r' && source[i] != '}') {
                    if (source[i] == '\'' && i + 2 < source.size() && source[i + 2] == '\'') {
                        advance(); advance(); advance(); continue;
                    }
                    if (!block && i > start && source.compare(i, 5, "__asm") == 0 &&
                        !(std::isalnum(static_cast<unsigned char>(source[i - 1])) || source[i - 1] == '_') &&
                        (i + 5 == source.size() || !(std::isalnum(static_cast<unsigned char>(source[i + 5])) || source[i + 5] == '_'))) break;
                    advance();
                }
                line.tokenstr = source.substr(start, i - start);
                if (line.tokenstr.find_first_not_of(" \t") != std::string::npos) result.push_back(std::move(line));
            }
            if (block && i < source.size() && source[i] == '}') {
                result.push_back({"}", TokenType::Punctuation, row, column, file}); advance();
            } else if (block) errors.add(result.back(), "tokenizer", "unterminated __asm block");
        }
    }
    result.push_back({"", TokenType::End, row, column, file});
    return result;
}
}
