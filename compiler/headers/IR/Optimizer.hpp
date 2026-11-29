#ifndef TKYC_OPTIMIZER_HPP
#define TKYC_OPTIMIZER_HPP
#include<IR/IR.hpp>
#include<map>
#include<set>

namespace tky {
class CompilerContext;
// Shared operand/effect rules: printed call arguments and phi labels are not SSA uses.
std::pair<std::string, std::string> irPhiInput(const std::string&);
std::vector<std::string> irValueUses(const IRInstruction&);
bool irPure(const IRInstruction&);
struct IRControlFlow {
    std::map<std::string, size_t> indices;
    std::vector<std::set<size_t>> predecessors, successors, dominators;
    std::set<size_t> reachable;
    explicit IRControlFlow(const IRFunction&);
};
struct IRLiveness {
    std::vector<std::set<std::string>> incoming, outgoing;
    std::map<std::string, std::set<std::string>> interference;
    explicit IRLiveness(const IRFunction&);
};
class OptimizationPass {
public:
    bool verify(CompilerContext&) const;
    bool run(CompilerContext&) const;
};
}
#endif
