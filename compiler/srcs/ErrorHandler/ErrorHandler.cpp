#include<ErrorHandler/ErrorHandler.hpp>
#include<sstream>

namespace tky {
void ErrorBucket::add(const Token& token, const std::string& stage, const std::string& message) {
    errors.push_back({token, stage, message});
}
void ErrorBucket::warn(const Token& token, const std::string& stage, const std::string& message) {
    warnings.push_back({token, stage, message});
}
void ErrorBucket::addSource(const std::string& file, const std::string& source) {
    std::istringstream input(source);
    std::string line;
    auto& lines = sourceLines[file];
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
}
namespace {
void report(std::ostream& output, const std::vector<Error>& messages,
            const std::map<std::string, std::vector<std::string>>& sourceLines, bool warning) {
    for (const auto& error : messages) {
        const auto& token = error.token;
        output << token.sourceFile << ':' << token.row << ':' << token.column
               << ": " << (warning ? "warning: " : "") << error.stage << ": " << error.message << '\n';
        auto found = sourceLines.find(token.sourceFile);
        if (found != sourceLines.end() && token.row > 0 && size_t(token.row) <= found->second.size()) {
            const auto& line = found->second[token.row - 1];
            output << line << '\n';
            for (int i = 1; i < token.column; ++i)
                output << (size_t(i) <= line.size() && line[i - 1] == '\t' ? '\t' : ' ');
            output << "^\n";
        }
    }
}
}
void ErrorBucket::reportErrors(std::ostream& output) const {
    report(output, errors, sourceLines, false);
    reportWarnings(output);
}
void ErrorBucket::reportWarnings(std::ostream& output) const {
    report(output, warnings, sourceLines, true);
}
}
