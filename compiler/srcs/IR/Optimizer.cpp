#include<IR/Optimizer.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>
#include<functional>
#include<iterator>
#include<stdexcept>

namespace tky {
namespace {
using Names = std::set<std::string>;
bool integerType(const Type& t) {
    return t.kind == Type::Kind::Value && (t.name == "bool" || t.name == "char" ||
        t.name == "int8" || t.name == "uint8" || t.name == "int16" || t.name == "uint16" ||
        t.name == "int32" || t.name == "uint32");
}
bool wordType(const Type& t) { return integerType(t) || t.kind == Type::Kind::Pointer; }
bool terminator(const std::string& op) {
    return op == "br" || op == "br_if" || op == "switch" || op == "ret" || op == "unreachable" || op == "asm_exit";
}
std::optional<uint32_t> number(const std::string& s) {
    if (s.empty() || (s.front() != '-' && (s.front() < '0' || s.front() > '9'))) return {};
    try {
        size_t used = 0; auto n = std::stoll(s, &used);
        if (used != s.size() || n < INT32_MIN || n > int64_t(UINT32_MAX)) return {};
        return uint32_t(n);
    } catch (const std::exception&) { return {}; }
}
int64_t signedWord(uint32_t n) { return n & 0x80000000u ? int64_t(n) - 0x100000000ll : int64_t(n); }
uint32_t canonical(uint32_t n, const Type& t) {
    if (t.kind != Type::Kind::Value) return n;
    if (t.name == "bool") return n != 0;
    uint32_t mask = t.name == "char" || t.name == "uint8" || t.name == "int8" ? 255u :
        t.name == "uint16" || t.name == "int16" ? 65535u : UINT32_MAX;
    n &= mask;
    if ((t.name == "int8" || t.name == "int16") && (n & ((mask + 1u) >> 1))) n |= ~mask;
    return n;
}
std::string typed(const std::string& op) {
    auto at = op.rfind('<'); return at == std::string::npos || op.back() != '>' ? "" : op.substr(at + 1, op.size() - at - 2);
}
bool typedInteger(const std::string& op) {
    Type t; t.name = typed(op); return integerType(t) || (!t.name.empty() && t.name.back() == '*');
}
std::vector<std::string> targets(const IRInstruction& i) {
    if (i.opcode == "br" && i.operands.size() == 1) return i.operands;
    if (i.opcode == "br_if" && i.operands.size() == 3) return {i.operands[1], i.operands[2]};
    if (i.opcode == "switch" && i.operands.size() >= 2 && i.operands.size() % 2 == 0) {
        std::vector<std::string> result {i.operands[1]};
        for (size_t k = 3; k < i.operands.size(); k += 2) result.push_back(i.operands[k]);
        return result;
    }
    if (i.opcode == "ret" || i.opcode == "unreachable" || i.opcode == "asm_exit") return {};
    throw std::runtime_error("malformed IR terminator");
}
using Replacements = std::map<std::string, std::string>;
std::string resolve(std::string name, const Replacements& replacements) {
    Names visited;
    while (replacements.count(name) && visited.insert(name).second) name = replacements.at(name);
    return name;
}
void rewrite(IRInstruction& i, const Replacements& replacements) {
    if (i.opcode == "phi") {
        for (auto& op : i.operands) {
            auto [value, pred] = irPhiInput(op); op = "[" + resolve(value, replacements) + ", " + pred + "]";
        }
    } else if (i.opcode == "call" || i.opcode == "call_raw") {
        i.operands[0] = resolve(i.operands[0], replacements);
        for (size_t k = 0; k < i.callArguments.size(); ++k) {
            auto& a = i.callArguments[k]; a.value = resolve(a.value, replacements);
            i.operands[k + 1] = a.type.str() + " " + a.value;
        }
    } else if (i.opcode == "br_if" || i.opcode == "switch") i.operands[0] = resolve(i.operands[0], replacements);
    else if (i.opcode != "br") for (auto& op : i.operands) op = resolve(op, replacements);
}
void rewrite(IRFunction& f, const Replacements& replacements) {
    for (auto& b : f.blocks) for (auto& i : b.instructions) rewrite(i, replacements);
}
std::optional<std::string> fold(const IRInstruction& i) {
    const auto& op = i.opcode;
    if (i.result.empty() || !wordType(i.type) || op == "alloca" ||
        op.find("<float32>") != std::string::npos) return {};
    std::vector<uint32_t> a;
    for (const auto& s : i.operands) { auto n = number(s); if (!n) return {}; a.push_back(*n); }
    auto done = [&](uint32_t n) { return std::optional<std::string>(std::to_string(canonical(n, i.type))); };
    if (a.size() == 1) {
        if (op == "neg") return done(0u - a[0]);
        if (op == "bit_not") return done(~a[0]);
        if (op.find("cast<") == 0 && typedInteger(op)) return done(a[0]);
        if (op.find("truth<") == 0 && typedInteger(op)) return done(a[0] != 0);
        if (op.find("logical_not<") == 0 && typedInteger(op)) return done(a[0] == 0);
    }
    if (op == "element_addr" && a.size() == 3) return done(a[0] + a[1] * a[2]);
    if (op == "field_addr" && a.size() == 2) return done(a[0] + a[1]);
    if (a.size() != 2) return {};
    if (op.find("compare.") == 0 && typedInteger(op)) {
        auto comparison = op.substr(8, op.rfind('<') - 8);
        bool sign = typed(op).find("int") == 0;
        int64_t x = sign ? signedWord(a[0]) : int64_t(a[0]), y = sign ? signedWord(a[1]) : int64_t(a[1]);
        if (comparison == "==") return done(x == y);
        if (comparison == "!=") return done(x != y);
        if (comparison == "<") return done(x < y);
        if (comparison == "<=") return done(x <= y);
        if (comparison == ">") return done(x > y);
        if (comparison == ">=") return done(x >= y);
    }
    auto operation = op == "add" ? "+" : op == "sub" ? "-" : op.find("binary.") == 0 ? op.substr(7) : "";
    if (operation == "+") return done(a[0] + a[1]);
    if (operation == "-") return done(a[0] - a[1]);
    if (operation == "*") return done(a[0] * a[1]);
    if (operation == "&") return done(a[0] & a[1]);
    if (operation == "|") return done(a[0] | a[1]);
    if (operation == "^") return done(a[0] ^ a[1]);
    if (operation == "<<") return done(a[1] >= 32 ? 0 : a[0] << a[1]);
    if (operation == ">>") {
        if (i.type.name == "int32" && (a[0] & 0x80000000u)) return done(a[1] >= 32 ? UINT32_MAX : ~(~a[0] >> a[1]));
        return done(a[1] >= 32 ? 0 : a[0] >> a[1]);
    }
    if ((operation == "/" || operation == "%") && a[1]) {
        if (i.type.name == "int32") {
            // int64_t handles the target's wrapping INT32_MIN / -1 case safely.
            auto x = signedWord(a[0]), y = signedWord(a[1]);
            return done(uint32_t(operation == "/" ? x / y : x % y));
        }
        return done(operation == "/" ? a[0] / a[1] : a[0] % a[1]);
    }
    return {};
}
std::optional<std::string> identity(IRInstruction& i) {
    if ((i.opcode == "binary./" || i.opcode == "binary.%") && wordType(i.type) && i.operands.size() == 2) {
        auto divisor = number(i.operands[1]);
        if (divisor && *divisor == 1) return i.opcode == "binary./" ? i.operands[0] : std::string("0");
        if (i.type.name == "uint32" && divisor && *divisor && ((*divisor & (*divisor - 1)) == 0)) {
            if (i.opcode == "binary.%") { i.opcode = "binary.&"; i.operands[1] = std::to_string(*divisor - 1); }
            else {
                unsigned shift = 0; for (auto n = *divisor; n > 1; n >>= 1) ++shift;
                i.opcode = "binary.>>"; i.operands[1] = std::to_string(shift);
            }
        }
    }
    if (!irPure(i) || !wordType(i.type)) return {};
    if (i.opcode == "phi") {
        std::string candidate;
        for (const auto& op : i.operands) {
            auto value = irPhiInput(op).first;
            if (value == i.result) continue;
            if (!candidate.empty() && candidate != value) return {};
            candidate = value;
        }
        if (!candidate.empty()) return candidate;
    }
    // A narrowing operation still canonicalizes its result even with a zero RHS.
    if (i.type.kind == Type::Kind::Value && i.type.name != "int32" && i.type.name != "uint32") return {};
    if (i.opcode.find("cast<") == 0 && typed(i.opcode) == i.type.str(false) && i.operands.size() == 1) return i.operands[0];
    // A zero offset can change the pointer's pointee type (first field/element).
    // Keep that typed IR definition; instruction selection removes its arithmetic.
    if (i.operands.size() != 2) return {};
    auto op = i.opcode == "add" ? "+" : i.opcode == "sub" ? "-" : i.opcode.find("binary.") == 0 ? i.opcode.substr(7) : "";
    auto& a = i.operands[0]; auto& b = i.operands[1];
    if (op == "+" || op == "*" || op == "&" || op == "|" || op == "^")
        if (number(a) && !number(b)) std::swap(a, b);
    if ((op == "+" || op == "-" || op == "|" || op == "^" || op == "<<" || op == ">>") && b == "0") return a;
    if (op == "*" && b == "1") return a;
    if ((op == "*" || op == "&") && b == "0") return std::string("0");
    if ((op == "-" || op == "^") && a == b) return std::string("0");
    if ((op == "&" || op == "|") && a == b) return a;
    if (op == "&" && number(b) == std::optional<uint32_t>(UINT32_MAX)) return a;
    if (op == "*" && number(b) && *number(b) && ((*number(b) & (*number(b) - 1)) == 0)) {
        unsigned shift = 0; for (auto n = *number(b); n > 1; n >>= 1) ++shift;
        i.opcode = "binary.<<"; b = std::to_string(shift);
    }
    return {};
}
bool cleanCFG(IRFunction& f) {
    bool changed = false;
    for (auto& b : f.blocks) {
        auto& t = b.instructions.back();
        if (t.opcode == "br_if") {
            auto n = number(t.operands[0]);
            if (n || t.operands[1] == t.operands[2]) {
                auto target = t.operands[n ? (*n ? 1 : 2) : 1]; t.opcode = "br"; t.operands = {target}; changed = true;
            }
        } else if (t.opcode == "switch") {
            auto n = number(t.operands[0]);
            if (n) {
                auto target = t.operands[1];
                for (size_t k = 2; k < t.operands.size(); k += 2) if (number(t.operands[k]) == n) { target = t.operands[k + 1]; break; }
                t.opcode = "br"; t.operands = {target}; changed = true;
            }
        }
    }
    IRControlFlow cfg(f);
    std::vector<IRBlock> kept;
    for (size_t k = 0; k < f.blocks.size(); ++k) {
        if (!cfg.reachable.count(k)) { changed = true; continue; }
        auto& b = f.blocks[k];
        for (auto& i : b.instructions) if (i.opcode == "phi") {
            auto before = i.operands.size();
            i.operands.erase(std::remove_if(i.operands.begin(), i.operands.end(), [&](const std::string& op) {
                auto p = cfg.indices.at(irPhiInput(op).second);
                return !cfg.reachable.count(p) || !cfg.predecessors[k].count(p);
            }), i.operands.end());
            changed = changed || before != i.operands.size();
        }
        kept.push_back(std::move(b));
    }
    f.blocks = std::move(kept);
    // Merge only when there are no phi nodes to translate at the joined entry.
    cfg = IRControlFlow(f);
    for (size_t k = 0; k < f.blocks.size(); ++k) {
        auto& a = f.blocks[k]; const auto& t = a.instructions.back();
        if (t.opcode != "br") continue;
        auto j = cfg.indices.at(t.operands[0]);
        if (!j || j == k || cfg.predecessors[j].size() != 1 || f.blocks[j].instructions.front().opcode == "phi") continue;
        auto old = f.blocks[j].label;
        a.instructions.pop_back();
        auto& ins = f.blocks[j].instructions;
        a.instructions.insert(a.instructions.end(), std::make_move_iterator(ins.begin()), std::make_move_iterator(ins.end()));
        for (auto& b : f.blocks) for (auto& i : b.instructions) if (i.opcode == "phi") for (auto& op : i.operands) {
            auto [v, p] = irPhiInput(op); if (p == old) op = "[" + v + ", " + a.label + "]";
        }
        f.blocks.erase(f.blocks.begin() + j); return true;
    }
    return changed;
}
Names privateSlots(const IRFunction& f) {
    Names slots;
    // Assembly can name objects in structured fragments, not just operands.
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) if (i.opcode == "asm" || i.opcode == "asm_exit") return {};
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "alloca" && wordType(i.type)) slots.insert(i.result);
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        auto values = irValueUses(i);
        for (const auto& v : values) if (slots.count(v)) {
            bool direct = (i.opcode == "load" && i.operands.size() == 1 && i.operands[0] == v) ||
                (i.opcode == "store" && i.operands.size() == 2 && i.operands[1] == v && i.operands[0] != v);
            if (!direct) slots.erase(v);
        }
    }
    return slots;
}
void splitAggregates(IRFunction& f, CompilerContext& c, size_t& next) {
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "asm" || i.opcode == "asm_exit") return;
    Names parameters(f.parameterLocals.begin(), f.parameterLocals.end());
    std::vector<IRInstruction> objects;
    for (const auto& i : f.blocks.front().instructions)
        if (i.opcode == "alloca" && !c.scalar(i.type) && !parameters.count(i.result) && number(i.operands[0]) && *number(i.operands[0]) <= 4096) objects.push_back(i);
    for (const auto& object : objects) {
        uint32_t size = *number(object.operands[0]); bool valid = true;
        std::map<std::string, uint32_t> offsets {{object.result, 0}};
        bool changed = true;
        while (changed && valid) {
            changed = false;
            for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
                if ((i.opcode != "field_addr" && i.opcode != "element_addr") || !offsets.count(i.operands[0]) || offsets.count(i.result)) continue;
                auto index = number(i.operands[1]);
                auto stride = i.opcode == "field_addr" ? std::optional<uint32_t>(1) : number(i.operands[2]);
                if (!index || !stride || signedWord(*index) < 0 || uint64_t(*index) * *stride + offsets.at(i.operands[0]) > size) { valid = false; break; }
                offsets[i.result] = uint32_t(uint64_t(*index) * *stride + offsets.at(i.operands[0])); changed = true;
            }
        }
        struct Cell { Type type; uint32_t width; std::string name; };
        std::map<uint32_t, Cell> cells;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            for (const auto& value : irValueUses(i)) if (offsets.count(value)) {
                if ((i.opcode == "field_addr" || i.opcode == "element_addr") && i.operands[0] == value && offsets.count(i.result)) continue;
                if (i.opcode == "zero" && i.operands[0] == value && number(i.operands[1]) && uint64_t(offsets.at(value)) + *number(i.operands[1]) <= size) continue;
                bool direct = (i.opcode == "load" && i.operands[0] == value) ||
                    (i.opcode == "store" && i.operands[1] == value && i.operands[0] != value);
                if (!direct || !c.scalar(i.type)) { valid = false; continue; }
                auto offset = offsets.at(value), width = c.sizeOf(i.type, i.location);
                if (uint64_t(offset) + width > size) { valid = false; continue; }
                auto cell = cells.find(offset);
                if (cell != cells.end() && cell->second.type.str(false) != i.type.str(false)) { valid = false; continue; }
                cells.emplace(offset, Cell{i.type, width, ""});
            }
        }
        uint32_t end = 0;
        for (const auto& [offset, cell] : cells) { if (offset < end) valid = false; end = offset + cell.width; }
        if (!valid || cells.size() > 64) continue;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "zero" && offsets.count(i.operands[0])) {
                auto start = offsets.at(i.operands[0]), finish = start + *number(i.operands[1]);
                for (const auto& [offset, cell] : cells)
                    if (offset < finish && offset + cell.width > start && !(offset >= start && offset + cell.width <= finish)) valid = false;
            }
        if (!valid) continue;
        for (auto& [offset, cell] : cells) { (void)offset; cell.name = "%opt" + std::to_string(next++); }
        for (auto& b : f.blocks) {
            std::vector<IRInstruction> kept;
            for (auto& i : b.instructions) {
                if (i.result == object.result || ((i.opcode == "field_addr" || i.opcode == "element_addr") && offsets.count(i.result))) continue;
                if (i.opcode == "zero" && offsets.count(i.operands[0])) {
                    auto start = offsets.at(i.operands[0]), finish = start + *number(i.operands[1]);
                    for (const auto& [offset, cell] : cells) if (offset >= start && offset + cell.width <= finish)
                        kept.push_back({"", "store", cell.type, {cell.type.name == "float32" ? "0.0" : "0", cell.name}, i.location});
                    continue;
                }
                if (i.opcode == "load" && offsets.count(i.operands[0])) i.operands[0] = cells.at(offsets.at(i.operands[0])).name;
                if (i.opcode == "store" && offsets.count(i.operands[1])) i.operands[1] = cells.at(offsets.at(i.operands[1])).name;
                kept.push_back(std::move(i));
            }
            b.instructions = std::move(kept);
        }
        std::vector<IRInstruction> allocations;
        for (const auto& [offset, cell] : cells) { (void)offset; allocations.push_back({cell.name, "alloca", cell.type, {std::to_string(cell.width)}, object.location}); }
        auto& entry = f.blocks.front().instructions;
        entry.insert(entry.begin(), allocations.begin(), allocations.end());
    }
}
void promote(IRFunction& f, size_t& next) {
    auto slots = privateSlots(f);
    IRControlFlow cfg(f);
    for (const auto& slot : slots) {
        const size_t n = f.blocks.size();
        std::vector<bool> assignedIn(n, true), assignedOut(n, true), needIn(n), needOut(n);
        assignedIn[0] = false;
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t k = 0; k < n; ++k) {
                bool in = k != 0 && !cfg.predecessors[k].empty();
                for (auto p : cfg.predecessors[k]) in = in && assignedOut[p];
                bool out = in;
                for (const auto& i : f.blocks[k].instructions) if (i.opcode == "store" && i.operands[1] == slot) out = true;
                if (assignedIn[k] != in || assignedOut[k] != out) { assignedIn[k] = in; assignedOut[k] = out; changed = true; }
            }
        }
        bool valid = true; Type type; Token location;
        for (size_t k = 0; k < n; ++k) {
            bool assigned = assignedIn[k];
            for (const auto& i : f.blocks[k].instructions) {
                if (i.opcode == "alloca" && i.result == slot) { type = i.type; location = i.location; }
                if (i.opcode == "load" && i.operands[0] == slot && !assigned) valid = false;
                if (i.opcode == "store" && i.operands[1] == slot) assigned = true;
            }
        }
        if (!valid) continue; // Never introduce LLVM-style undef semantics.
        for (auto& binding : f.parameterLocals) if (binding == slot) binding.clear();
        changed = true;
        while (changed) {
            changed = false;
            for (size_t k = n; k-- > 0;) {
                bool out = false;
                for (auto s : cfg.successors[k]) out = out || needIn[s];
                bool in = out;
                for (auto it = f.blocks[k].instructions.rbegin(); it != f.blocks[k].instructions.rend(); ++it) {
                    if (it->opcode == "store" && it->operands[1] == slot) in = false;
                    if (it->opcode == "load" && it->operands[0] == slot) in = true;
                }
                if (needIn[k] != in || needOut[k] != out) { needIn[k] = in; needOut[k] = out; changed = true; }
            }
        }
        std::vector<std::string> phis(n), outgoing(n);
        for (size_t k = 1; k < n; ++k) if (needIn[k]) phis[k] = "%opt" + std::to_string(next++);
        Replacements replacements;
        for (size_t k = 0; k < n; ++k) {
            std::string value = phis[k]; std::vector<IRInstruction> kept;
            for (auto& i : f.blocks[k].instructions) {
                if (i.opcode == "alloca" && i.result == slot) continue;
                if (i.opcode == "store" && i.operands[1] == slot) { value = resolve(i.operands[0], replacements); continue; }
                if (i.opcode == "load" && i.operands[0] == slot) { replacements[i.result] = value; continue; }
                kept.push_back(std::move(i));
            }
            outgoing[k] = value; f.blocks[k].instructions = std::move(kept);
        }
        for (size_t k = 1; k < n; ++k) if (!phis[k].empty()) {
            IRInstruction phi {phis[k], "phi", type, {}, location};
            for (auto p : cfg.predecessors[k]) {
                if (outgoing[p].empty()) throw std::runtime_error("promotion lost a reaching definition");
                phi.operands.push_back("[" + outgoing[p] + ", " + f.blocks[p].label + "]");
            }
            f.blocks[k].instructions.insert(f.blocks[k].instructions.begin(), std::move(phi));
        }
        rewrite(f, replacements);
    }
}
bool simplify(IRFunction& f) {
    bool changed = false; Replacements replacements;
    for (auto& b : f.blocks) {
        std::map<std::string, std::string> available;
        std::vector<IRInstruction> kept;
        for (auto& i : b.instructions) {
            rewrite(i, replacements);
            auto result = fold(i); if (!result) result = identity(i);
            if (result && *result != i.result && resolve(*result, replacements) != i.result) {
                replacements[i.result] = *result; changed = true; continue;
            }
            if (irPure(i) && i.opcode != "phi") {
                std::string key = i.opcode + ":" + i.type.str(false);
                for (const auto& op : i.operands) key += ":" + op;
                auto found = available.find(key);
                if (found != available.end()) { replacements[i.result] = found->second; changed = true; continue; }
                available[key] = i.result;
            }
            kept.push_back(std::move(i));
        }
        b.instructions = std::move(kept);
    }
    rewrite(f, replacements);
    return cleanCFG(f) || changed;
}
bool eliminateDead(IRFunction& f) {
    std::map<std::string, const IRInstruction*> definitions;
    std::vector<const IRInstruction*> work; std::set<const IRInstruction*> live;
    Names parameters(f.parameterLocals.begin(), f.parameterLocals.end());
    bool assembly = false;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) if (i.opcode == "asm" || i.opcode == "asm_exit") assembly = true;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        if (!i.result.empty()) definitions[i.result] = &i;
        if ((!irPure(i) && i.opcode != "alloca") || (i.opcode == "alloca" && (assembly || parameters.count(i.result)))) work.push_back(&i);
    }
    while (!work.empty()) {
        auto* i = work.back(); work.pop_back(); if (!live.insert(i).second) continue;
        for (const auto& v : irValueUses(*i)) if (definitions.count(v)) work.push_back(definitions.at(v));
    }
    bool changed = false;
    // Select by stable pointers before compacting vectors.
    for (auto& b : f.blocks) {
        std::vector<IRInstruction> kept;
        for (auto& i : b.instructions) if (live.count(&i)) kept.push_back(std::move(i)); else changed = true;
        b.instructions = std::move(kept);
    }
    return changed;
}
bool localMemory(IRFunction& f) {
    auto slots = privateSlots(f);
    // Preserve the entry parameter-binding prefix consumed by the backend.
    for (const auto& p : f.parameterLocals) slots.erase(p);
    bool changed = false; Replacements replacements;
    for (auto& b : f.blocks) {
        std::map<std::string, std::pair<std::string, size_t>> values;
        std::set<size_t> removed;
        for (size_t k = 0; k < b.instructions.size(); ++k) {
            auto& i = b.instructions[k]; rewrite(i, replacements);
            if (i.opcode == "store" && slots.count(i.operands[1])) {
                auto name = i.operands[1]; auto old = values.find(name);
                if (old != values.end() && old->second.second != SIZE_MAX) removed.insert(old->second.second);
                values[name] = {i.operands[0], k};
            } else if (i.opcode == "load" && slots.count(i.operands[0])) {
                auto old = values.find(i.operands[0]);
                if (old != values.end()) { replacements[i.result] = old->second.first; removed.insert(k); }
                else values[i.operands[0]] = {i.result, SIZE_MAX};
            } else if (!irPure(i) && i.opcode != "alloca") {
                // Keep stores before potential faults or other observable effects.
                values.clear();
            }
        }
        if (!removed.empty()) changed = true;
        std::vector<IRInstruction> kept;
        for (size_t k = 0; k < b.instructions.size(); ++k) if (!removed.count(k)) kept.push_back(std::move(b.instructions[k]));
        b.instructions = std::move(kept);
    }
    rewrite(f, replacements); return changed;
}
bool dominateCSE(IRFunction& f) {
    IRControlFlow cfg(f); Replacements replacements;
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> available;
    Names removed;
    for (size_t k = 0; k < f.blocks.size(); ++k) for (auto& i : f.blocks[k].instructions) {
        rewrite(i, replacements);
        if (!irPure(i) || i.opcode == "phi") continue;
        std::string key = i.opcode + ":" + i.type.str(false);
        for (const auto& op : i.operands) key += ":" + op;
        auto& entries = available[key];
        auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) { return cfg.dominators[k].count(entry.first); });
        if (found != entries.end()) { replacements[i.result] = found->second; removed.insert(i.result); }
        else entries.push_back({k, i.result});
    }
    rewrite(f, replacements);
    for (auto& b : f.blocks) b.instructions.erase(std::remove_if(b.instructions.begin(), b.instructions.end(), [&](const IRInstruction& i) { return removed.count(i.result); }), b.instructions.end());
    return !removed.empty();
}
void inlineSmall(IRModule& module, size_t& next) {
    struct Candidate { std::vector<IRInstruction> body; std::string result; std::vector<std::string> args; };
    std::map<std::string, Candidate> candidates;
    for (const auto& f : module.functions) {
        if (f.mode != FunctionMode::Normal || f.blocks.size() != 1 || !wordType(f.returnType)) continue;
        if (std::any_of(f.parameters.begin(), f.parameters.end(), [](const auto& p) { return !wordType(p.second); })) continue;
        Candidate candidate; Replacements replacements;
        std::map<std::string, std::string> bindings;
        for (size_t k = 0; k < f.parameterLocals.size(); ++k)
            if (!f.parameterLocals[k].empty()) bindings[f.parameterLocals[k]] = f.parameters[k].first;
        for (const auto& p : f.parameters) candidate.args.push_back(p.first);
        bool valid = true;
        for (auto i : f.blocks.front().instructions) {
            rewrite(i, replacements);
            if (i.opcode == "alloca" && bindings.count(i.result)) continue;
            if (i.opcode == "store" && bindings.count(i.operands[1]) && bindings.at(i.operands[1]) == i.operands[0]) continue;
            if (i.opcode == "load" && bindings.count(i.operands[0])) { replacements[i.result] = bindings.at(i.operands[0]); continue; }
            // Parameter objects have callee-owned addresses. Substituting their
            // values is safe only when no other instruction observes that address.
            for (const auto& value : irValueUses(i)) if (bindings.count(value)) valid = false;
            if (!valid) break;
            if (i.opcode == "ret" && i.operands.size() == 1) { candidate.result = i.operands[0]; continue; }
            if (!irPure(i) || i.opcode == "phi") { valid = false; break; }
            candidate.body.push_back(std::move(i));
        }
        if (valid && !candidate.result.empty() && candidate.body.size() <= 3) candidates.emplace(f.name, std::move(candidate));
    }
    for (auto& f : module.functions) {
        if (f.mode != FunctionMode::Normal) continue;
        size_t budget = 24; Replacements replacements;
        for (auto& b : f.blocks) {
            std::vector<IRInstruction> kept;
            for (auto& i : b.instructions) {
                rewrite(i, replacements);
                auto found = i.opcode == "call" ? candidates.find(i.operands[0]) : candidates.end();
                if (found == candidates.end() || found->first == f.name || found->second.args.size() != i.callArguments.size() || budget < found->second.body.size() + 1) { kept.push_back(std::move(i)); continue; }
                const auto& candidate = found->second; Replacements arguments;
                for (size_t k = 0; k < candidate.args.size(); ++k) arguments[candidate.args[k]] = i.callArguments[k].value;
                for (const auto& original : candidate.body) {
                    auto clone = original; rewrite(clone, arguments);
                    clone.result = "%opt" + std::to_string(next++); arguments[original.result] = clone.result;
                    kept.push_back(std::move(clone));
                }
                replacements[i.result] = resolve(candidate.result, arguments);
                budget -= candidate.body.size() + 1;
            }
            b.instructions = std::move(kept);
        }
        rewrite(f, replacements);
    }
}
void hoist(IRFunction& f) {
    IRControlFlow cfg(f);
    for (size_t latch = 0; latch < f.blocks.size(); ++latch) for (auto header : cfg.successors[latch]) {
        if (!cfg.dominators[latch].count(header)) continue;
        std::set<size_t> loop {header, latch}; std::vector<size_t> pending;
        if (latch != header) pending.push_back(latch);
        while (!pending.empty()) {
            auto k = pending.back(); pending.pop_back();
            for (auto p : cfg.predecessors[k]) if (loop.insert(p).second && p != header) pending.push_back(p);
        }
        std::vector<size_t> outside;
        for (auto p : cfg.predecessors[header]) if (!loop.count(p)) outside.push_back(p);
        if (outside.size() != 1 || cfg.successors[outside[0]].size() != 1) continue;
        auto pre = outside[0];
        Names inside;
        for (auto k : loop) for (const auto& i : f.blocks[k].instructions) if (!i.result.empty()) inside.insert(i.result);
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto k : loop) {
                std::vector<IRInstruction> kept;
                for (auto& i : f.blocks[k].instructions) {
                    bool invariant = irPure(i) && i.opcode != "phi";
                    for (const auto& v : irValueUses(i)) if (inside.count(v)) invariant = false;
                    if (invariant) {
                        inside.erase(i.result); auto& target = f.blocks[pre].instructions;
                        target.insert(target.end() - 1, std::move(i)); changed = true;
                    } else kept.push_back(std::move(i));
                }
                f.blocks[k].instructions = std::move(kept);
            }
        }
    }
}
void reduceLoopAddresses(IRFunction& f, size_t& next) {
    IRControlFlow cfg(f);
    std::map<std::string, std::pair<size_t, IRInstruction>> definitions;
    Names arguments;
    for (const auto& p : f.parameters) arguments.insert(p.first);
    for (size_t k = 0; k < f.blocks.size(); ++k) for (const auto& i : f.blocks[k].instructions)
        if (!i.result.empty()) definitions[i.result] = {k, i};
    Replacements replacements;
    for (size_t header = 0; header < f.blocks.size(); ++header) {
        if (cfg.predecessors[header].size() != 2) continue;
        std::vector<size_t> outside, back;
        for (auto p : cfg.predecessors[header]) (cfg.dominators[p].count(header) ? back : outside).push_back(p);
        if (outside.size() != 1 || back.size() != 1 || cfg.successors[outside[0]].size() != 1) continue;
        auto pre = outside[0], latch = back[0];
        std::set<size_t> loop {header, latch}; std::vector<size_t> work;
        if (latch != header) work.push_back(latch);
        while (!work.empty()) {
            auto b = work.back(); work.pop_back();
            for (auto p : cfg.predecessors[b]) if (loop.insert(p).second && p != header) work.push_back(p);
        }
        // Snapshot the induction nodes before inserting pointer phi nodes.
        auto headerInstructions = f.blocks[header].instructions;
        for (const auto& induction : headerInstructions) {
            if (induction.opcode != "phi" || (induction.type.name != "int32" && induction.type.name != "uint32")) continue;
            std::string initial, update;
            for (const auto& op : induction.operands) {
                auto [v, p] = irPhiInput(op); (cfg.indices.at(p) == pre ? initial : update) = v;
            }
            auto nextInduction = definitions.find(update);
            if (nextInduction == definitions.end() || nextInduction->second.first != latch) continue;
            const auto& increment = nextInduction->second.second;
            if ((increment.opcode != "add" && increment.opcode != "sub" && increment.opcode != "binary.+" && increment.opcode != "binary.-") ||
                increment.operands.size() != 2 || increment.operands[0] != induction.result || !number(increment.operands[1])) continue;
            auto step = *number(increment.operands[1]);
            if (increment.opcode == "sub" || increment.opcode == "binary.-") step = 0u - step;
            for (auto b : loop) {
                auto original = f.blocks[b].instructions;
                for (const auto& address : original) {
                    if (address.opcode != "element_addr" || address.operands[1] != induction.result || !number(address.operands[2]) || replacements.count(address.result)) continue;
                    auto stride = *number(address.operands[2]);
                    // Scales 1/2/4 already fit TKY's memory operand. A recurrence
                    // is useful for packed structures whose stride needs a multiply.
                    if (stride == 1 || stride == 2 || stride == 4 || !stride) continue;
                    auto base = address.operands[0];
                    auto d = definitions.find(base);
                    if (d != definitions.end() && !cfg.dominators[pre].count(d->second.first)) continue;
                    if (d == definitions.end() && base[0] == '%' && !arguments.count(base)) continue;
                    auto first = "%opt" + std::to_string(next++), phi = "%opt" + std::to_string(next++), following = "%opt" + std::to_string(next++);
                    IRInstruction start {first, "element_addr", address.type, {base, initial, address.operands[2]}, address.location};
                    IRInstruction recurrence {phi, "phi", address.type, {"[" + first + ", " + f.blocks[pre].label + "]", "[" + following + ", " + f.blocks[latch].label + "]"}, address.location};
                    IRInstruction advance {following, "field_addr", address.type, {phi, std::to_string(step * stride)}, address.location};
                    auto& preIns = f.blocks[pre].instructions; preIns.insert(preIns.end() - 1, std::move(start));
                    f.blocks[header].instructions.insert(f.blocks[header].instructions.begin(), std::move(recurrence));
                    auto& latchIns = f.blocks[latch].instructions; latchIns.insert(latchIns.end() - 1, std::move(advance));
                    replacements[address.result] = phi;
                }
            }
        }
    }
    rewrite(f, replacements);
    for (auto& b : f.blocks) b.instructions.erase(std::remove_if(b.instructions.begin(), b.instructions.end(), [&](const IRInstruction& i) { return replacements.count(i.result); }), b.instructions.end());
}
}

std::pair<std::string, std::string> irPhiInput(const std::string& text) {
    auto trim = [](std::string s) {
        auto first = s.find_first_not_of(" \t"), last = s.find_last_not_of(" \t");
        return first == std::string::npos ? std::string{} : s.substr(first, last - first + 1);
    };
    auto comma = text.find(',');
    if (text.size() < 5 || text.front() != '[' || text.back() != ']' || comma == std::string::npos || text.find(',', comma + 1) != std::string::npos)
        throw std::runtime_error("malformed phi input");
    auto value = trim(text.substr(1, comma - 1)), pred = trim(text.substr(comma + 1, text.size() - comma - 2));
    if (value.empty() || pred.empty()) throw std::runtime_error("empty phi input");
    return {value, pred};
}
std::vector<std::string> irValueUses(const IRInstruction& i) {
    if (i.opcode == "phi") {
        std::vector<std::string> result; for (const auto& op : i.operands) result.push_back(irPhiInput(op).first); return result;
    }
    if (i.opcode == "br" || i.opcode == "alloca") return {};
    if (i.opcode == "br_if" || i.opcode == "switch") return {i.operands.at(0)};
    if (i.opcode == "call" || i.opcode == "call_raw") {
        std::vector<std::string> result {i.operands.at(0)};
        for (const auto& a : i.callArguments) result.push_back(a.value);
        return result;
    }
    return i.operands;
}
bool irPure(const IRInstruction& i) {
    if (i.result.empty() || !wordType(i.type)) return false;
    const auto& op = i.opcode;
    if (op == "phi" || op == "neg" || op == "bit_not" || op == "add" || op == "sub" || op == "field_addr" || op == "element_addr" || op == "section_addr") return true;
    if (op.find("binary.") == 0) {
        auto s = op.substr(7); return s == "+" || s == "-" || s == "*" || s == "&" || s == "|" || s == "^" || s == "<<" || s == ">>";
    }
    return typedInteger(op) && (op.find("cast<") == 0 || op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0);
}
IRControlFlow::IRControlFlow(const IRFunction& f) {
    size_t n = f.blocks.size(); if (!n) throw std::runtime_error("function has no entry block");
    predecessors.resize(n); successors.resize(n); dominators.resize(n);
    for (size_t k = 0; k < n; ++k) if (!indices.emplace(f.blocks[k].label, k).second) throw std::runtime_error("duplicate block label");
    for (size_t k = 0; k < n; ++k) {
        auto& b = f.blocks[k];
        if (!b.terminated || b.instructions.empty()) throw std::runtime_error("unterminated IR block");
        for (const auto& target : targets(b.instructions.back())) {
            auto found = indices.find(target); if (found == indices.end()) throw std::runtime_error("unknown IR branch target");
            successors[k].insert(found->second); predecessors[found->second].insert(k);
        }
    }
    std::vector<size_t> pending {0};
    while (!pending.empty()) { auto k = pending.back(); pending.pop_back(); if (reachable.insert(k).second) for (auto s : successors[k]) pending.push_back(s); }
    for (auto k : reachable) dominators[k] = k ? reachable : std::set<size_t>{0};
    bool changed = true;
    while (changed) {
        changed = false;
        for (auto k : reachable) if (k) {
            auto dom = reachable;
            for (auto p : predecessors[k]) if (reachable.count(p)) {
                std::set<size_t> intersection;
                std::set_intersection(dom.begin(), dom.end(), dominators[p].begin(), dominators[p].end(), std::inserter(intersection, intersection.end()));
                dom = std::move(intersection);
            }
            dom.insert(k); if (dom != dominators[k]) { dominators[k] = std::move(dom); changed = true; }
        }
    }
}
IRLiveness::IRLiveness(const IRFunction& f) {
    IRControlFlow cfg(f); auto n = f.blocks.size(); incoming.resize(n); outgoing.resize(n);
    std::vector<Names> uses(n), defs(n);
    std::map<std::pair<size_t, size_t>, Names> edges;
    for (size_t k = 0; k < n; ++k) for (const auto& i : f.blocks[k].instructions) {
        if (i.opcode == "phi") {
            for (const auto& op : i.operands) { auto [v, p] = irPhiInput(op); if (v[0] == '%') edges[{cfg.indices.at(p), k}].insert(v); }
        } else for (const auto& v : irValueUses(i)) if (!v.empty() && v[0] == '%' && !defs[k].count(v)) uses[k].insert(v);
        if (!i.result.empty()) defs[k].insert(i.result);
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            Names out;
            for (auto s : cfg.successors[k]) { out.insert(incoming[s].begin(), incoming[s].end()); auto& e = edges[{k, s}]; out.insert(e.begin(), e.end()); }
            auto in = uses[k]; for (const auto& v : out) if (!defs[k].count(v)) in.insert(v);
            if (out != outgoing[k] || in != incoming[k]) { outgoing[k] = std::move(out); incoming[k] = std::move(in); changed = true; }
        }
    }
    for (size_t k = 0; k < n; ++k) {
        auto live = outgoing[k];
        for (auto it = f.blocks[k].instructions.rbegin(); it != f.blocks[k].instructions.rend(); ++it) {
            if (!it->result.empty()) {
                for (const auto& v : live) if (v != it->result) { interference[v].insert(it->result); interference[it->result].insert(v); }
                live.erase(it->result);
            }
            if (it->opcode != "phi") for (const auto& v : irValueUses(*it)) if (!v.empty() && v[0] == '%') live.insert(v);
        }
    }
    // Incoming arguments have no defining instruction in the entry block. They
    // still interfere when their lifetimes overlap (including parallel phi uses).
    for (const auto& p : f.parameters) if (incoming[0].count(p.first))
        for (const auto& v : incoming[0]) if (v != p.first) {
            interference[p.first].insert(v); interference[v].insert(p.first);
        }
}
bool OptimizationPass::verify(CompilerContext& c) const {
    if (c.errors.hasFailed()) return false;
    for (const auto& f : c.ir.functions) try {
        IRControlFlow cfg(f);
        std::map<std::string, std::pair<size_t, size_t>> definitions;
        Names parameters;
        for (const auto& p : f.parameters) if (!parameters.insert(p.first).second) throw std::runtime_error("duplicate parameter");
        for (size_t k = 0; k < f.blocks.size(); ++k) {
            bool pastPhi = false;
            for (size_t j = 0; j < f.blocks[k].instructions.size(); ++j) {
                const auto& i = f.blocks[k].instructions[j];
                if (terminator(i.opcode) != (j + 1 == f.blocks[k].instructions.size())) throw std::runtime_error("terminator is not last");
                if (i.opcode == "phi" && pastPhi) throw std::runtime_error("phi is not at block entry");
                if (i.opcode != "phi") pastPhi = true;
                if (!i.result.empty() && (parameters.count(i.result) || !definitions.emplace(i.result, std::make_pair(k, j)).second)) throw std::runtime_error("duplicate IR result");
                if ((i.opcode == "call" || i.opcode == "call_raw") && i.callArguments.size() + 1 != i.operands.size()) throw std::runtime_error("invalid call metadata");
            }
        }
        auto check = [&](const std::string& v, size_t k, size_t j, bool edge) {
            if (v.empty()) throw std::runtime_error("empty IR use");
            if (v[0] != '%' || parameters.count(v)) return;
            auto d = definitions.find(v); if (d == definitions.end()) throw std::runtime_error("undefined IR value " + v);
            if (!cfg.reachable.count(k)) return;
            if (!cfg.dominators[k].count(d->second.first) || (!edge && d->second.first == k && d->second.second >= j)) throw std::runtime_error("IR definition does not dominate use " + v);
        };
        auto expect = [&](const std::string& value, const std::string& expected) {
            std::optional<Type> actual;
            auto found = definitions.find(value);
            if (found != definitions.end()) {
                const auto& definition = f.blocks[found->second.first].instructions[found->second.second];
                if (definition.opcode != "alloca") actual = definition.type;
            } else for (const auto& p : f.parameters) if (p.first == value) actual = p.second;
            if (actual && actual->str(false) != expected) {
                // TKYC's array-member/address IR carries pointer-to-array types
                // while expression decay supplies the first-element pointer at
                // the same address, without a generated runtime conversion.
                if (actual->kind == Type::Kind::Pointer && actual->element && actual->element->kind == Type::Kind::Array &&
                    actual->element->element && Type::pointer(*actual->element->element).str(false) == expected) return;
                throw std::runtime_error("IR value type mismatch for " + value + ": expected " + expected + ", got " + actual->str(false));
            }
        };
        for (size_t k = 0; k < f.blocks.size(); ++k) for (size_t j = 0; j < f.blocks[k].instructions.size(); ++j) {
            const auto& i = f.blocks[k].instructions[j];
            if (i.opcode == "phi") {
                std::set<size_t> seen;
                for (const auto& op : i.operands) {
                    auto [v, p] = irPhiInput(op); auto pred = cfg.indices.find(p);
                    if (pred == cfg.indices.end() || !cfg.predecessors[k].count(pred->second) || !seen.insert(pred->second).second) throw std::runtime_error("invalid phi predecessor");
                    check(v, pred->second, 0, true); expect(v, i.type.str(false));
                }
                if (seen != cfg.predecessors[k]) throw std::runtime_error("phi is missing a predecessor");
            } else {
                for (const auto& v : irValueUses(i)) check(v, k, j, false);
                if (i.opcode.find("binary.") == 0 || i.opcode == "add" || i.opcode == "sub" || i.opcode == "neg" || i.opcode == "bit_not" || i.opcode == "ret")
                    for (const auto& v : i.operands) expect(v, i.type.str(false));
                if (i.opcode.find("compare.") == 0 || i.opcode.find("cast<") == 0 || i.opcode.find("truth<") == 0 || i.opcode.find("logical_not<") == 0)
                    for (const auto& v : i.operands) expect(v, typed(i.opcode));
                if (i.opcode == "store" && !i.operands.empty()) expect(i.operands[0], i.type.str(false));
                if (i.opcode == "call" || i.opcode == "call_raw") for (const auto& a : i.callArguments) expect(a.value, a.type.str(false));
            }
        }
    } catch (const std::exception& e) { c.errors.add(f.location, "IR verification", f.name + ": " + e.what()); }
    return !c.errors.hasFailed();
}
bool OptimizationPass::run(CompilerContext& c) const {
    if (!verify(c)) return false;
    size_t next = 0;
    // Optimizer names use a separate namespace; support rerunning on existing IR.
    try {
        for (const auto& f : c.ir.functions) for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.result.find("%opt") == 0 && i.result.size() > 4 && i.result.find_first_not_of("0123456789", 4) == std::string::npos)
                next = std::max(next, size_t(std::stoull(i.result.substr(4))) + 1);
        for (auto& f : c.ir.functions) {
            cleanCFG(f); splitAggregates(f, c, next); promote(f, next);
            for (unsigned iteration = 0; iteration < 16; ++iteration) {
                bool changed = simplify(f);
                changed = dominateCSE(f) || changed;
                changed = localMemory(f) || changed;
                changed = eliminateDead(f) || changed;
                if (!changed) break;
            }
            reduceLoopAddresses(f, next); hoist(f);
            for (unsigned iteration = 0; iteration < 4; ++iteration) if (!simplify(f) && !eliminateDead(f)) break;
        }
        inlineSmall(c.ir, next);
        for (auto& f : c.ir.functions) for (unsigned iteration = 0; iteration < 8; ++iteration) {
            bool changed = simplify(f); changed = eliminateDead(f) || changed;
            if (!changed) break;
        }
    } catch (const std::exception& e) { c.errors.add({}, "optimization", e.what()); return false; }
    return verify(c);
}
}
