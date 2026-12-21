#include<iostream>
#include<string>
#include<cstdint>
#include<map>
#include<vector>
#include<sstream>
#include<regex>
#include<cctype>
#include<unordered_map>

#include<LexicalAnalyzer/Tokenizer.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<Assembler.hpp>

using std::string;
using std::vector;

vector<Token> Tokenizer::tokenize(string source) {

    resetGlobalState();

    src = source;
    auto getSourceLine = [this](int targetRow) {
        std::stringstream lines(src);
        std::string line;
        for (int rowNumber = 0; rowNumber <= targetRow && std::getline(lines, line); ++rowNumber) {
            if (rowNumber == targetRow) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return line;
            }
        }
        return std::string();
    };

    while (!isAtEnd()) {
        // single char tokens
        colstart = col;
        
        char cur = src[counter];

        // handle single character tokens
        if (cur == ' ' || cur == '\t') skip();

        else if (cur == '\n') {
            consume();
            row++;
            col = 0;
            colstart = 0;
            toklist.emplace_back(current, MainType::NEWLINE, SubType::NONE, row, colstart);
        }

        else if (cur == '[') {
            consume();
            toklist.emplace_back(current, MainType::OPEN_BRACE, SubType::NONE, row, colstart);
        }
        
        else if (cur == ']') {
            consume();
            toklist.emplace_back(current, MainType::CLOSE_BRACE, SubType::NONE, row, colstart);
        }

        else if (cur == '(') {
            consume();
            toklist.emplace_back(current, MainType::OPEN_PAREN, SubType::NONE, row, colstart);
        }
        else if (cur == ')') {
            consume();
            toklist.emplace_back(current, MainType::CLOSE_PAREN, SubType::NONE, row, colstart);
        }

        else if (cur == ',') {
            consume();
            toklist.emplace_back(current, MainType::COMMA, SubType::NONE, row, colstart);
        }

        else if (cur == '$') {
            consume();
            SubType s = SubType::SPECIAL_PROG_OFFSET;
            if (getCurChar() == '$'){ // check if the next character is another dollar sign.
                consume();
                s = SubType::SPECIAL_SECT_OFFSET;
            }
            toklist.emplace_back(current, MainType::SPECIAL, s, row, colstart);
        }
        else if (cur == ':') {
            consume();
            toklist.emplace_back(current, MainType::SEMICOLON, SubType::NONE, row, colstart);
        }

        else if (Lexer::isOperator(cur)) {
            consume();
            if ((cur == '<' && (getCurChar() == '<' || getCurChar() == '=')) ||
                (cur == '>' && (getCurChar() == '>' || getCurChar() == '=')) ||
                ((cur == '=' || cur == '!') && getCurChar() == '=') ||
                (cur == '&' && getCurChar() == '&') || (cur == '|' && getCurChar() == '|')) consume();
            SubType s = Lexer::decideSubType(current, MainType::OPER);
            toklist.emplace_back(current, MainType::OPER, s, row, colstart);
        }

        // handle multi character tokens
        else if (isdigit(cur)) {
            while ( isdigit( getCurChar() ) && !isAtEnd() ) consume();
            toklist.emplace_back(current, MainType::NUM, SubType::NONE, row, colstart);
        }

        else if (cur == '"') {
            const int stringRow = row;
            const int stringColumn = colstart;
            skip();
            bool terminated = false;
            while (!isAtEnd() && getCurChar() != '\n') {
                consume();
                if (current.back() == '"') {
                    current.pop_back();
                    terminated = true;
                    break;
                }
            }
            toklist.emplace_back(current, MainType::STR, SubType::NONE, row, colstart);
            if (!terminated) {
                const Token errorToken(current, MainType::STR, SubType::NONE, stringRow, stringColumn);
                std::vector<Token> errorLine;
                errorLine.push_back(errorToken);
                ErrorBucket::addError(
                    errorLine, errorToken, Assembler::filename,
                    "unterminated string literal", getSourceLine(stringRow)
                );
            }
        }

        else if (cur == '.') {
            do {
                consume();
            } while ( ( isalnum(getCurChar()) || Lexer::isSeperator(getCurChar()) ) && !isAtEnd());
            toklist.emplace_back(current, MainType::DECL, SubType::NONE, row, colstart);
        }

        else if (Lexer::isAlpha(cur) || Lexer::isSeperator(cur)) {
            while (((isalnum(getCurChar())) || Lexer::isSeperator(getCurChar())) && !isAtEnd()) consume();
            MainType m = Lexer::decideMainType(current);
            SubType s = Lexer::decideSubType(current, m);
            toklist.emplace_back(current, m, s, row, colstart);
        }

        else {
            consume();
            toklist.emplace_back(current, MainType::UNDEFINED, SubType::NONE, row, colstart);
            vector<Token> x;
            x.emplace_back(toklist[toklist.size() - 1]);
            ErrorBucket::addError(
                x, x[0], Assembler::filename, "undefined token", getSourceLine(row)
            );
        }

        current.clear();
    }

    toklist.emplace_back("", MainType::ENOF, SubType::NONE, row, col);
    return toklist;
}

bool Tokenizer::isAtEnd() {
    return counter >= src.length();
}

void Tokenizer::consume() {
    current.push_back(src[counter++]);
    col++;
}

void Tokenizer::skip() {
    counter++;
    col++;
}

char Tokenizer::getCurChar() {
    return src[counter];
}

void Tokenizer::resetGlobalState() {
    counter = 0;
    row = 0;
    col = 0;
    colstart = 0;
    toklist.clear();
    src.clear();
    current.clear();
}

// Convert binary string (without 0b) to decimal
long long binToDec(const std::string& bin) {
    long long value = 0;
    for (char c : bin) {
        value = value * 2 + (c - '0');
    }
    return value;
}

// Convert hex string (without 0x) to decimal
long long hexToDec(const std::string& hex) {
    return std::stoll(hex, nullptr, 16);
}

// Generic regex replace with custom transformer
template<typename Transformer>
std::string regexReplaceWith(const std::string& s, const std::regex& r, Transformer transform) {
    std::string result;
    std::sregex_iterator it(s.begin(), s.end(), r);
    std::sregex_iterator end;

    size_t last = 0;
    for (; it != end; ++it) {
        const std::smatch& m = *it;
        result.append(s, last, m.position() - last);
        result += transform(m);
        last = m.position() + m.length();
    }
    result.append(s, last, std::string::npos);
    return result;
}

std::string Tokenizer::preProcessCode(const std::string& input) {
    std::stringstream ss(input);
    std::string line;
    std::string output;

    std::regex charRegex("'(.)'");
    std::regex hexRegex("0x([0-9A-Fa-f]+)");
    std::regex binRegex("0b([01]+)");

    std::unordered_map<std::string, std::string> defines;

    // First pass: preprocess everything and collect macros
    std::vector<std::string> processedLines;

    while (std::getline(ss, line)) {

        // Trim for checks
        std::string trimmed = line;
        trimmed.erase(trimmed.begin(),
                      std::find_if(trimmed.begin(), trimmed.end(),
                                   [](unsigned char c){ return !std::isspace(c); }));

        // Skip full-line comments
        if (!trimmed.empty() && trimmed[0] == ';') {
            processedLines.push_back("");
            continue;
        }

        // Handle define (case-insensitive)
        {
            std::string lowered = trimmed;
            std::transform(lowered.begin(), lowered.end(), lowered.begin(), ::tolower);

            if (lowered.rfind("define ", 0) == 0) {
                std::stringstream defStream(trimmed);
                std::string keyword, symbol, value;

                defStream >> keyword >> symbol;
                std::getline(defStream, value);

                // Remove inline comments before storing the macro value.
                size_t commentPos = value.find(';');
                if (commentPos != std::string::npos) {
                    value = value.substr(0, commentPos);
                }

                // Trim surrounding whitespace
                value.erase(value.begin(),
                            std::find_if(value.begin(), value.end(),
                                         [](unsigned char c){ return !std::isspace(c); }));
                value.erase(
                    std::find_if(value.rbegin(), value.rend(),
                                 [](unsigned char c){ return !std::isspace(c); }).base(),
                    value.end()
                );

                // Preprocess the macro value BEFORE storing it
                value = regexReplaceWith(value, charRegex,
                    [](const std::smatch& m){
                        return std::to_string((unsigned char)m.str(1)[0]);
                    }
                );

                value = regexReplaceWith(value, hexRegex,
                    [](const std::smatch& m){
                        return std::to_string(hexToDec(m.str(1)));
                    }
                );

                value = regexReplaceWith(value, binRegex,
                    [](const std::smatch& m){
                        return std::to_string(binToDec(m.str(1)));
                    }
                );

                defines[symbol] = value;
                processedLines.push_back("");
                continue;
            }
        }

        // Remove trailing whitespace
        line.erase(
            std::find_if(line.rbegin(), line.rend(),
                        [](unsigned char c){ return !std::isspace(c); }).base(),
            line.end()
        );
                        

        // Remove inline comments
        size_t commentPos = line.find(';');
        if (commentPos != std::string::npos) {
            line = line.substr(0, commentPos);
        }

        // Preprocess literals
        line = regexReplaceWith(line, charRegex,
            [](const std::smatch& m){
                return std::to_string((unsigned char)m.str(1)[0]);
            }
        );

        line = regexReplaceWith(line, hexRegex,
            [](const std::smatch& m){
                return std::to_string(hexToDec(m.str(1)));
            }
        );

        line = regexReplaceWith(line, binRegex,
            [](const std::smatch& m){
                return std::to_string(binToDec(m.str(1)));
            }
        );

        processedLines.push_back(line);
    }

    // Second pass: macro expansion
    for (std::string& ln : processedLines) {

        std::string rebuilt;
        size_t i = 0;

        while (i < ln.size()) {

            // Identifier token
            if (std::isalnum(ln[i]) || ln[i] == '_') {
                size_t start = i;
                while (i < ln.size() &&
                       (std::isalnum(ln[i]) || ln[i] == '_'))
                {
                    i++;
                }

                std::string token = ln.substr(start, i - start);

                if (defines.count(token)) {
                    rebuilt += defines[token];
                } else {
                    rebuilt += token;
                }
            }
            else {
                rebuilt += ln[i];
                i++;
            }
        }

        output += rebuilt + "\n";
    }

    return output;
}
