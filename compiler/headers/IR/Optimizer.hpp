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
// Optional wrapping reduction schedule; callers must reprice full lowering.
bool irReassociateWrappingReductions(IRFunction&);
// Caller separately proves compiler-controlled, preserving call effects.
bool irCountdownConditionalLoops(IRFunction&);
bool irScheduleLoopRecurrences(IRFunction&);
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
// Conservative bit-pattern intervals. Unknown or wrapping operations keep the
// complete target range; a high bound below 2^31 proves a nonnegative int32.
struct IRIntegerRanges {
    using Range = std::pair<uint32_t, uint32_t>;
    std::map<std::string, Range> values;
    explicit IRIntegerRanges(const IRFunction&);
    Range get(const std::string&) const;
    bool nonnegative(const std::string& value) const { return get(value).second <= INT32_MAX; }
};
class OptimizationPass {
public:
    bool verify(CompilerContext&) const;
    bool run(CompilerContext&) const;
};
}
#endif
