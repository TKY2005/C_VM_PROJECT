#ifndef TKYC_ASSEMBLY_LOWERING_HPP
#define TKYC_ASSEMBLY_LOWERING_HPP

#include<string>

namespace tky {
class CompilerContext;
// Object compilations emit sectioned, relocatable assembly with explicit linkage
// and entry metadata. Legacy Full compilations retain flat source-order lowering.
// The execution environment supplies runtime state; no startup is synthesized.
class AssemblyLoweringPass {
    public:
    // Plans scratch usage, finalizes context.frames, then emits assembly without
    // changing IR. Failure adds diagnostics and preserves both output and frames.
    bool run(CompilerContext& context, std::string& output) const;
};
}
#endif
