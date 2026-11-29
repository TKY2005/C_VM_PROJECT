#include<Compiler.hpp>
#include<LexicalAnalyzer/Preprocessor.hpp>
#include<filesystem>
#include<fstream>
#include<functional>
#include<iterator>
#include<set>

namespace tky {
Compilation Compiler::compileSource(const std::string& source, const std::string& file, SourceLoader loader,
                                    CompilationMode mode, OptimizationLevel optimization) const {
    Compilation output;
    output.context.optimization = optimization;
    if (!loader) loader = [](const std::string& path) -> std::optional<std::string> {
        std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
        if (!input) return {};
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    auto normalized = [](const std::string& path) {
        if (!path.empty() && path.front() == '<') return path;
        return std::filesystem::absolute(std::filesystem::u8path(path)).lexically_normal().generic_u8string();
    };
    std::set<std::string> active, loaded;
    std::function<std::vector<Token>(const std::string&, const std::string&, bool)> expand;
    expand = [&](const std::string& text, const std::string& path, bool root) {
        active.insert(path); loaded.insert(path);
        auto& errors = output.context.errors; errors.addSource(path, text);
        auto preprocessed = Preprocessor{}.process(text, errors, path);
        if (root) output.preprocessed = preprocessed.source;
        size_t errorStart = errors.errors.size();
        auto tokens = Tokenizer{}.tokenize(preprocessed.source, errors, path);
        std::vector<size_t> rows {0};
        for (size_t i = 0; i < preprocessed.source.size(); ++i) if (preprocessed.source[i] == '\n') rows.push_back(i + 1);
        auto remap = [&](Token& token) {
            size_t offset = rows.at(size_t(token.row - 1)) + size_t(token.column - 1);
            const auto& original = preprocessed.locations.at(offset);
            const auto& last = preprocessed.locations.at(std::min(offset + (token.tokenstr.empty() ? 0 : token.tokenstr.size() - 1),
                                                                  preprocessed.locations.size() - 1));
            token.sourceOffset = original.sourceOffset;
            token.sourceLength = last.sourceOffset + last.sourceLength - original.sourceOffset;
            token.row = original.row; token.column = original.column;
        };
        for (auto& token : tokens) remap(token);
        for (size_t i = errorStart; i < errors.errors.size(); ++i) remap(errors.errors[i].token);
        std::vector<Token> expanded;
        int depth = 0;
        for (size_t i = 0; i + 1 < tokens.size(); ++i) {
            auto token = tokens[i]; expanded.push_back(token);
            if (token.tokenstr == "{") ++depth;
            if (token.tokenstr == "}") --depth;
            if (depth || token.tokenstr != "import" || tokens[i + 1].type != TokenType::String) continue;
            auto importToken = tokens[++i]; expanded.push_back(importToken);
            if (i + 1 < tokens.size() && tokens[i + 1].tokenstr == ";") expanded.push_back(tokens[++i]);
            auto relative = decodeString(importToken);
            if (relative.find('\0') != std::string::npos || relative.empty()) { errors.add(importToken, "import", "invalid import path"); continue; }
            auto target = normalized((std::filesystem::u8path(path).parent_path() / std::filesystem::u8path(relative)).generic_u8string());
            if (active.count(target)) { errors.add(importToken, "import", "cyclic import: " + target); continue; }
            if (loaded.count(target)) continue;
            auto imported = loader(target);
            if (!imported) { errors.add(importToken, "import", "cannot read import: " + target); continue; }
            auto children = expand(*imported, target, false);
            expanded.insert(expanded.end(), std::make_move_iterator(children.begin()), std::make_move_iterator(children.end()));
        }
        active.erase(path);
        if (root) expanded.push_back(tokens.back());
        return expanded;
    };
    output.tokens = expand(source, normalized(file), true);
    Parser parser(output.tokens, output.context.errors, mode == CompilationMode::Query); output.tree = parser.parse();
    output.context.scopeParents = output.tree->scopeParents;
    if (mode == CompilationMode::Query) {
        // Recovered nodes are structurally valid. Keep syntax diagnostics while
        // allowing queries to inspect declarations around an unfinished edit.
        auto syntaxErrors = std::move(output.context.errors.errors);
        output.context.errors.errors.clear();
        SemanticAnalysisVisitor{}.analyze(*output.tree, output.context);
        output.context.errors.errors.insert(output.context.errors.errors.begin(), syntaxErrors.begin(), syntaxErrors.end());
    } else CompilerPipeline{}.run(*output.tree, output.context, mode == CompilationMode::Full);
    return output;
}
}
