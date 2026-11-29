#ifndef TKYC_STATIC_DATA_HPP
#define TKYC_STATIC_DATA_HPP
#include<IR/IR.hpp>

namespace tky {
class CompilerContext;
// Flat-image data formation, not an executable-code optimization pass.
void initializeStaticData(ParseResult& tree, CompilerContext& context);
}
#endif
