#ifndef TKYC_ASSEMBLY_LOWERING_HPP
#define TKYC_ASSEMBLY_LOWERING_HPP

#include<string>

namespace tky {
class CompilerContext;
// Emits source-ordered flat assembly with statically initialized global data.
// The execution environment supplies the stack and chooses which code to invoke.
class AssemblyLoweringPass {
    public:
    // Plans scratch usage, finalizes context.frames, then emits assembly without
    // changing IR. Failure adds diagnostics and preserves both output and frames.
    bool run(CompilerContext& context, std::string& output) const;
};
}
#endif
