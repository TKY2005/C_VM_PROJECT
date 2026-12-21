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
// Object compiles one relocatable translation unit; unresolved public declarations
// are resolved by the linker. Full retains the legacy combined/flat library API.
enum class CompilationMode { Full, Analysis, Query, Object };
struct SourceInput {
    std::string source, file;
};
class Compiler {
    public:
    Compilation compileSource(const std::string& source, const std::string& file = "<source>",
                              SourceLoader loader = {}, CompilationMode mode = CompilationMode::Full,
                              OptimizationLevel optimization = OptimizationLevel::O1) const;
    // Legacy Full/Analysis/Query inputs form one program in supplied order, with
    // imports sharing an include-once guard. Object mode requires one source;
    // the driver compiles independent units with separate calls and links them.
    Compilation compileSources(const std::vector<SourceInput>& inputs, SourceLoader loader = {},
                               CompilationMode mode = CompilationMode::Full,
                               OptimizationLevel optimization = OptimizationLevel::O1) const;
};
}
#endif
