#ifndef TKYC_COMPILER_HPP
#define TKYC_COMPILER_HPP

#include<Parser/Parser.hpp>
#include<Visitors/Visitors.hpp>
#include<functional>

namespace tky {
struct Compilation {
    std::string preprocessed;
    std::vector<Token> tokens;
    std::unique_ptr<ParseResult> tree;
    CompilerContext context;
    bool succeeded() const { return !context.errors.hasFailed(); }
};
// Import callback receives a path resolved relative to the importing source file.
using SourceLoader = std::function<std::optional<std::string>(const std::string&)>;
enum class CompilationMode { Full, Analysis, Query };
class Compiler {
    public:
    Compilation compileSource(const std::string& source, const std::string& file = "<source>",
                              SourceLoader loader = {}, CompilationMode mode = CompilationMode::Full,
                              OptimizationLevel optimization = OptimizationLevel::O1) const;
};
}
#endif
