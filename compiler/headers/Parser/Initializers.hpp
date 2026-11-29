#ifndef TKYC_INITIALIZERS_HPP
#define TKYC_INITIALIZERS_HPP

#include<Parser/AST.hpp>

namespace tky {
class CompilerContext;
namespace initializers {
StructDefinition* structure(const Type&, CompilerContext&);
uint32_t children(const Type&, CompilerContext&);
Type childType(const Type&, uint32_t, CompilerContext&);
Type pathType(const Type&, const std::vector<uint32_t>&, CompilerContext&);
void nextSubobject(const Type&, std::vector<uint32_t>&, CompilerContext&);
std::optional<uint32_t> arrayBound(const Type& element, const Expression&, CompilerContext&);
}
}
#endif
