#ifndef TKYC_INLINE_ASSEMBLY_HPP
#define TKYC_INLINE_ASSEMBLY_HPP
#include<Parser/AST.hpp>
namespace tky {
class CompilerContext;
void analyzeInlineAssembly(Statement&, size_t function, CompilerContext&);
}
#endif
