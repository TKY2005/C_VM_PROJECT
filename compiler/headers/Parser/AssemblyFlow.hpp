#ifndef TKYC_ASSEMBLY_FLOW_HPP
#define TKYC_ASSEMBLY_FLOW_HPP

#include<Parser/AST.hpp>
#include<map>

namespace tky {
// The final node is the region's continuing exit. Calls are assumed to return;
// branches outside this region transfer control to programmer-owned code.
inline std::vector<std::vector<size_t>> assemblyFlow(const std::vector<InlineAssemblyLine>& lines) {
    std::map<std::string, size_t> labels;
    for (size_t i = 0; i < lines.size(); ++i)
        if (lines[i].label) labels[lines[i].parts.at(0).text.substr(7)] = i;
    std::vector<std::vector<size_t>> edges(lines.size() + 1);
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        if (line.opcode == "ret" || line.opcode == "iret" || line.opcode == "ext") continue;
        if (line.opcode != "jmp") edges[i].push_back(i + 1);
        if ((!line.opcode.empty() && line.opcode[0] == 'j') || line.opcode == "loop") {
            auto found = labels.find(line.branchTarget);
            if (found != labels.end()) edges[i].push_back(found->second);
        }
    }
    return edges;
}
inline bool assemblyFallsThrough(const std::vector<InlineAssemblyLine>& lines) {
    auto edges = assemblyFlow(lines);
    std::vector<bool> seen(edges.size()); std::vector<size_t> pending {0};
    while (!pending.empty()) {
        auto at = pending.back(); pending.pop_back();
        if (at == lines.size()) return true;
        if (seen[at]) continue;
        seen[at] = true;
        pending.insert(pending.end(), edges[at].begin(), edges[at].end());
    }
    return false;
}
}
#endif
