#include<LexicalAnalyzer/Preprocessor.hpp>
#include<cctype>
#include<cstdint>
#include<functional>
#include<sstream>

namespace tky {
namespace {
bool first(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool rest(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
size_t quotedEnd(const std::string& text, size_t start, size_t end) {
    const char quote = text[start];
    size_t i = start + 1;
    while (i < end && text[i] != '\n' && text[i] != '\r') {
        if (text[i++] == quote) break;
        if (text[i - 1] == '\\' && i < end && text[i] != '\n' && text[i] != '\r') ++i;
    }
    return i;
}
std::string characterValue(const std::string& literal, std::string& error) {
    if (literal.size() < 2 || literal.back() != '\'') {
        error = "unterminated character literal"; return {};
    }
    const size_t end = literal.size() - 1;
    size_t i = 1;
    if (i == end) { error = "empty character literal"; return {}; }
    unsigned value = static_cast<unsigned char>(literal[i++]);
    if (value == '\\') {
        if (i == end) { error = "unterminated character escape"; return {}; }
        const char escape = literal[i++];
        const std::string escapes = "abfnrtv\\\'\"?";
        const std::string values = "\a\b\f\n\r\t\v\\\'\"?";
        const auto index = escapes.find(escape);
        if (index != std::string::npos) value = static_cast<unsigned char>(values[index]);
        else if (escape == 'x' || (escape >= '0' && escape <= '7')) {
            const bool hex = escape == 'x';
            const unsigned base = hex ? 16 : 8;
            value = hex ? 0 : unsigned(escape - '0');
            size_t digits = hex ? 0 : 1;
            while (i < end && (hex || digits < 3)) {
                const char c = literal[i];
                const unsigned digit = c >= '0' && c <= '9' ? unsigned(c - '0') :
                    c >= 'a' && c <= 'f' ? unsigned(c - 'a' + 10) :
                    c >= 'A' && c <= 'F' ? unsigned(c - 'A' + 10) : base;
                if (digit >= base) break;
                value = value * base + digit; ++i; ++digits;
                if (value > 255) { error = "character escape exceeds one byte"; return {}; }
            }
            if (!digits) { error = "hexadecimal character escape needs digits"; return {}; }
        } else { error = "invalid character escape"; return {}; }
    }
    if (i != end) { error = "character literal must contain exactly one byte"; return {}; }
    return std::to_string(value);
}
}
PreprocessResult Preprocessor::process(const std::string& input, ErrorBucket& errors,
                                      const std::string& file) const {
    std::string clean = input;
    std::vector<Token> locations;
    int row = 1, column = 1;
    for (char c : input) {
        locations.push_back({"", TokenType::End, row, column, file, locations.size(), 1});
        if (c == '\n') { ++row; column = 1; } else ++column;
    }
    if (clean.size() >= 3 && clean.compare(0, 3, "\xef\xbb\xbf") == 0)
        clean.replace(0, 3, "   ");
    // Erase comments in place so adjacent tokens cannot merge and rows survive.
    auto directiveAt = [&](size_t position) {
        auto previousLine = clean.rfind('\n', position);
        size_t start = previousLine == std::string::npos ? 0 : previousLine + 1;
        while (start < position && std::isspace(static_cast<unsigned char>(clean[start]))) ++start;
        return clean[start] == '#';
    };
    bool asmPending = false, asmBlock = false, asmSingle = false;
    for (size_t i = 0; i < clean.size(); ++i) {
        if (clean[i] == '\n') asmSingle = false;
        if (asmPending && !std::isspace(static_cast<unsigned char>(clean[i])) &&
            clean.compare(i, 2, "//") != 0 && clean.compare(i, 2, "/*") != 0) {
            asmBlock = clean[i] == '{'; asmSingle = !asmBlock; asmPending = false;
        }
        // Quoted contents cannot start comments or alter assembly brace tracking.
        if (clean[i] == '"' || clean[i] == '\'') {
            i = quotedEnd(clean, i, clean.size()) - 1; continue;
        }
        if ((asmBlock || asmSingle) && clean[i] == ';') {
            while (i < clean.size() && clean[i] != '\n') clean[i++] = ' ';
            asmSingle = false;
            if (i == clean.size()) break;
            continue;
        }
        if (asmBlock && clean[i] == '}') asmBlock = false;
        if (clean.compare(i, 5, "__asm") == 0 && !directiveAt(i) && (i == 0 || !rest(clean[i - 1])) &&
            (i + 5 == clean.size() || !rest(clean[i + 5]))) {
            asmPending = true; i += 4; continue;
        }
        if (clean.compare(i, 2, "//") == 0) {
            while (i < clean.size() && clean[i] != '\n') clean[i++] = ' ';
            asmSingle = false;
            if (i == clean.size()) break;
        } else if (clean.compare(i, 2, "/*") == 0) {
            size_t start = i;
            clean[i++] = ' '; clean[i++] = ' ';
            while (i < clean.size() && clean.compare(i, 2, "*/") != 0) {
                if (clean[i] != '\n' && clean[i] != '\r') clean[i] = ' ';
                ++i;
            }
            if (i == clean.size()) { errors.add(locations[start], "preprocessor", "unterminated block comment"); break; }
            clean[i++] = ' '; clean[i] = ' ';
        }
    }
    std::map<std::string, std::string> macros;
    PreprocessResult result;
    auto append = [&](const std::string& text, const Token& location) {
        result.source += text;
        result.locations.insert(result.locations.end(), text.size(), location);
    };
    std::function<std::string(const std::string&, std::set<std::string>, const Token&)> expand;
    expand = [&](const std::string& text, std::set<std::string> active, const Token& location) {
        std::string output;
        for (size_t i = 0; i < text.size();) {
            size_t start = i;
            if (text[i] == '"' || text[i] == '\'') {
                i = quotedEnd(text, i, text.size());
                output += text.substr(start, i - start);
            } else if (std::isdigit(static_cast<unsigned char>(text[i]))) {
                while (++i < text.size() && (rest(text[i]) || text[i] == '.')) {}
                output += text.substr(start, i - start);
            } else if (first(text[i])) {
                while (++i < text.size() && rest(text[i])) {}
                auto word = text.substr(start, i - start);
                auto found = macros.find(word);
                if (found == macros.end()) output += word;
                else if (active.count(word) || active.size() >= 128) {
                    errors.add(location, "preprocessor", "recursive macro expansion: " + word);
                    output += word;
                } else {
                    auto chain = active; chain.insert(word);
                    output += expand(found->second, std::move(chain), location);
                }
            } else output += text[i++];
        }
        return output;
    };
    for (size_t begin = 0; begin < clean.size();) {
        size_t end = clean.find('\n', begin);
        if (end == std::string::npos) end = clean.size();
        size_t p = begin;
        while (p < end && (clean[p] == ' ' || clean[p] == '\t' || clean[p] == '\r')) ++p;
        if (p < end && clean[p] == '#') {
            const auto location = locations[p];
            std::istringstream line(clean.substr(p + 1, end - p - 1));
            std::string directive, name, replacement;
            line >> directive >> name;
            std::getline(line, replacement);
            if (directive != "define" || name.empty() || !first(name[0]) ||
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") != std::string::npos) {
                errors.add(location, "preprocessor", "expected #define NAME replacement");
            } else if (macros.count(name)) {
                errors.add(location, "preprocessor", "duplicate macro: " + name);
            } else {
                auto nonspace = replacement.find_first_not_of(" \t\r");
                macros[name] = nonspace == std::string::npos ? "" : replacement.substr(nonspace);
            }
            for (size_t i = begin; i < end; ++i) append(" ", locations[i]);
        } else {
            for (size_t i = begin; i < end;) {
                size_t start = i;
                if (clean[i] == '"' || clean[i] == '\'') {
                    i = quotedEnd(clean, i, end);
                    for (size_t j = start; j < i; ++j) append(clean.substr(j, 1), locations[j]);
                } else if (std::isdigit(static_cast<unsigned char>(clean[i]))) {
                    while (++i < end && (rest(clean[i]) || clean[i] == '.')) {}
                    for (size_t j = start; j < i; ++j) append(clean.substr(j, 1), locations[j]);
                } else if (first(clean[i])) {
                    while (++i < end && rest(clean[i])) {}
                    auto word = clean.substr(start, i - start);
                    if (macros.count(word)) {
                        auto location = locations[start]; location.sourceLength = i - start;
                        append(expand(word, {}, location), location);
                    }
                    else for (size_t j = start; j < i; ++j) append(clean.substr(j, 1), locations[j]);
                } else { append(clean.substr(i, 1), locations[i]); ++i; }
            }
        }
        if (end < clean.size()) append("\n", locations[end]);
        begin = end + 1;
    }
    // Normalize complete numeric and character literals after macro expansion.
    // Identifier fragments and strings retain their original text.
    PreprocessResult normalized;
    for (size_t i = 0; i < result.source.size();) {
        const size_t start = i;
        const auto& source = result.source;
        std::string replacement;
        if (source[i] == '"') {
            i = quotedEnd(source, i, source.size());
        } else if (source[i] == '\'') {
            i = quotedEnd(source, i, source.size());
            std::string error;
            const auto literal = source.substr(start, i - start);
            const auto value = characterValue(literal, error);
            // Keep neighboring literals/identifiers as separate tokens.
            if (error.empty()) replacement = " " + value + " ";
            else {
                auto location = result.locations[start]; location.tokenstr = literal; location.type = TokenType::Integer;
                errors.add(location, "preprocessor", error);
            }
        } else if (std::isdigit(static_cast<unsigned char>(source[i]))) {
            while (++i < source.size() && (rest(source[i]) || source[i] == '.')) {}
            const auto literal = source.substr(start, i - start);
            if (literal.size() >= 2 && literal[0] == '0' &&
                (literal[1] == 'x' || literal[1] == 'X' || literal[1] == 'b' || literal[1] == 'B')) {
                const bool binary = literal[1] == 'b' || literal[1] == 'B';
                const unsigned base = binary ? 2 : 16;
                uint32_t value = 0;
                std::string error;
                if (literal.size() == 2) error = binary ? "binary literal needs digits" : "hexadecimal literal needs digits";
                for (size_t digit = 2; error.empty() && digit < literal.size(); ++digit) {
                    const char c = literal[digit];
                    const unsigned n = c >= '0' && c <= '9' ? unsigned(c - '0') :
                        c >= 'a' && c <= 'f' ? unsigned(c - 'a' + 10) :
                        c >= 'A' && c <= 'F' ? unsigned(c - 'A' + 10) : base;
                    if (n >= base) error = binary && std::isdigit(static_cast<unsigned char>(c)) ?
                        "invalid digit in binary literal" : "invalid suffix on numeric literal";
                    else if (value > (UINT32_MAX - n) / base) error = "integer literal exceeds 32 bits";
                    else value = value * base + n;
                }
                if (error.empty()) replacement = std::to_string(value);
                else {
                    auto location = result.locations[start]; location.tokenstr = literal; location.type = TokenType::Integer;
                    errors.add(location, "preprocessor", error);
                }
            }
        } else if (first(source[i])) {
            while (++i < source.size() && rest(source[i])) {}
        } else ++i;
        if (!replacement.empty()) {
            normalized.source += replacement;
            auto location = result.locations[start];
            const auto& last = result.locations[i - 1];
            location.sourceLength = last.sourceOffset + last.sourceLength - location.sourceOffset;
            normalized.locations.insert(normalized.locations.end(), replacement.size(), location);
        } else {
            normalized.source.append(source, start, i - start);
            normalized.locations.insert(normalized.locations.end(), result.locations.begin() + start, result.locations.begin() + i);
        }
    }
    normalized.locations.push_back({"", TokenType::End, row, column, file, input.size(), 0});
    return normalized;
}
}
