#include<IR/InterruptWarnings.hpp>
#include<Parser/AssemblyFlow.hpp>
#include<Visitors/Visitors.hpp>
#include<deque>

namespace tky {
namespace {
struct StackNode {
    std::vector<size_t> edges;
    Token location;
    int delta = 0;
    bool unknown = false, returning = false;
};
void check(const IRFunction& function, ErrorBucket& errors) {
    if (function.blocks.empty()) return;
    std::vector<StackNode> nodes;
    std::vector<std::vector<size_t>> positions;
    std::map<std::string, size_t> blocks;
    for (const auto& block : function.blocks) {
        blocks[block.label] = nodes.size();
        positions.emplace_back();
        for (const auto& ins : block.instructions) {
            positions.back().push_back(nodes.size());
            size_t count = ins.opcode == "asm" || ins.opcode == "asm_exit" ? ins.assembly.size() + 1 : 1;
            nodes.resize(nodes.size() + count);
        }
    }
    for (size_t bi = 0; bi < function.blocks.size(); ++bi) {
        const auto& block = function.blocks[bi];
        for (size_t ii = 0; ii < block.instructions.size(); ++ii) {
            const auto& ins = block.instructions[ii]; auto at = positions[bi][ii];
            bool hasNext = ii + 1 < block.instructions.size();
            auto continuation = [&](StackNode& node) { if (hasNext) node.edges.push_back(positions[bi][ii + 1]); };
            if (ins.opcode == "asm" || ins.opcode == "asm_exit") {
                auto edges = assemblyFlow(ins.assembly);
                for (size_t i = 0; i < ins.assembly.size(); ++i) {
                    auto& node = nodes[at + i]; const auto& line = ins.assembly[i];
                    node.location = line.location;
                    node.delta = line.opcode == "push" ? 1 : line.opcode == "pop" ? -1 : 0;
                    // A-F, SI, DI, CS, DS, SS: eleven four-byte slots.
                    if (line.opcode == "pshall") node.delta = 11;
                    if (line.opcode == "popall") node.delta = -11;
                    node.unknown = line.writesSP;
                    for (auto target : edges[i]) node.edges.push_back(at + target);
                }
                continuation(nodes[at + ins.assembly.size()]);
            } else {
                auto& node = nodes[at]; node.location = ins.location;
                node.returning = ins.opcode == "ret";
                auto edge = [&](const std::string& target) {
                    auto found = blocks.find(target); if (found != blocks.end()) node.edges.push_back(found->second);
                };
                if (ins.opcode == "br") edge(ins.operands.at(0));
                else if (ins.opcode == "br_if") { edge(ins.operands.at(1)); edge(ins.operands.at(2)); }
                else if (ins.opcode == "switch") {
                    edge(ins.operands.at(1));
                    for (size_t i = 3; i < ins.operands.size(); i += 2) edge(ins.operands[i]);
                } else if (!node.returning && ins.opcode != "unreachable") continuation(node);
            }
        }
    }
    if (nodes.empty()) return;
    // Bound loops/state explosion. Unknown SP manipulation is deliberately not
    // diagnosed as proven imbalance; calls are assumed to balance their stacks.
    constexpr int unknown = 1000;
    std::vector<std::set<int>> seen(nodes.size()); std::set<size_t> warned;
    std::deque<std::pair<size_t, int>> pending {{0, 0}};
    while (!pending.empty()) {
        auto [at, depth] = pending.front(); pending.pop_front();
        if (seen[at].size() >= 32 || depth < -64 || depth > 64) depth = unknown;
        if (!seen[at].insert(depth).second) continue;
        const auto& node = nodes[at];
        if (node.returning && depth != 0 && depth != unknown && warned.insert(at).second)
            errors.warn(node.location, "interrupt stack", "interrupt return may bypass restoration of manually saved stack values (net " +
                std::to_string(depth) + " four-byte slot(s)); restore them before returning");
        if (node.unknown) depth = unknown;
        else if (depth != unknown) depth += node.delta;
        for (auto next : node.edges) pending.push_back({next, depth});
    }
}
}
void warnInterruptStack(CompilerContext& context) {
    for (const auto& function : context.ir.functions)
        if (function.mode == FunctionMode::Interrupt) check(function, context.errors);
}
}
