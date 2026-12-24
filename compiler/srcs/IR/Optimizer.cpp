#include<IR/Optimizer.hpp>
#include<IR/IntegerMath.hpp>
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
        if (op == "sqrt") return done(integerSquareRoot(a[0]));
        if (op.find("cast<") == 0 && typedInteger(op)) return done(a[0]);
        if (op.find("truth<") == 0 && typedInteger(op)) return done(a[0] != 0);
        if (op.find("logical_not<") == 0 && typedInteger(op)) return done(a[0] == 0);
    }
    if (op == "element_addr" && a.size() == 3) return done(a[0] + a[1] * a[2]);
    if (op == "field_addr" && a.size() == 2) return done(a[0] + a[1]);
    if (a.size() != 2) return {};
    if (op == "pow") {
        auto value = integerPower(a[0], a[1]);
        return value ? done(*value) : std::nullopt;
    }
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
    // Thread empty branch blocks, translating phi predecessor names. If an
    // entering predecessor already reaches the destination with a different
    // value, the two edges must stay distinct.
    cfg = IRControlFlow(f);
    for (size_t k = 1; k < f.blocks.size(); ++k) {
        const auto& bridge = f.blocks[k];
        if (bridge.instructions.size() != 1 || bridge.instructions[0].opcode != "br") continue;
        auto target = cfg.indices.at(bridge.instructions[0].operands[0]);
        if (target == k) continue;
        bool safe = true;
        for (const auto& phi : f.blocks[target].instructions) if (phi.opcode == "phi") {
            std::map<std::string, std::string> inputs;
            for (const auto& input : phi.operands) { auto [v, p] = irPhiInput(input); inputs[p] = v; }
            if (!inputs.count(bridge.label)) { safe = false; break; }
            for (auto p : cfg.predecessors[k]) {
                auto existing = inputs.find(f.blocks[p].label);
                if (existing != inputs.end() && existing->second != inputs.at(bridge.label)) safe = false;
            }
        }
        if (!safe) continue;
        auto old = bridge.label, destination = f.blocks[target].label;
        for (auto p : cfg.predecessors[k]) {
            auto& term = f.blocks[p].instructions.back();
            if (term.opcode == "br") term.operands[0] = destination;
            else if (term.opcode == "br_if") { for (size_t n = 1; n < 3; ++n) if (term.operands[n] == old) term.operands[n] = destination; }
            else if (term.opcode == "switch") { for (size_t n = 1; n < term.operands.size(); n += 2) if (term.operands[n] == old) term.operands[n] = destination; }
        }
        for (auto& phi : f.blocks[target].instructions) if (phi.opcode == "phi") {
            std::string value; Names present;
            for (const auto& input : phi.operands) { auto [v, p] = irPhiInput(input); if (p == old) value = v; else present.insert(p); }
            phi.operands.erase(std::remove_if(phi.operands.begin(), phi.operands.end(), [&](const std::string& input) { return irPhiInput(input).second == old; }), phi.operands.end());
            for (auto p : cfg.predecessors[k]) if (!present.count(f.blocks[p].label)) phi.operands.push_back("[" + value + ", " + f.blocks[p].label + "]");
        }
        f.blocks.erase(f.blocks.begin() + k); return true;
    }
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
Names privateSlots(const IRFunction& f, bool floats = false) {
    Names slots;
    // Raw frame arithmetic can inspect unnamed slots. Named assembly operands
    // pin only their own storage; other nonescaping locals can still be SSA.
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) for (const auto& line : i.assembly)
        if (line.frameAccess) return {};
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "alloca" && (wordType(i.type) || (floats && i.type.kind == Type::Kind::Value && i.type.name == "float32"))) slots.insert(i.result);
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        for (const auto& line : i.assembly) {
            slots.erase(line.addressObject);
            for (const auto& part : line.parts) slots.erase(part.symbol);
        }
        auto values = irValueUses(i);
        for (const auto& v : values) if (slots.count(v)) {
            bool direct = (i.opcode == "load" && i.operands.size() == 1 && i.operands[0] == v) ||
                (i.opcode == "store" && i.operands.size() == 2 && i.operands[1] == v && i.operands[0] != v);
            if (!direct) slots.erase(v);
        }
    }
    return slots;
}
// Extract a straight-line suffix of register-to-local MOV outputs. The opaque
// prefix remains a full barrier. Captures execute together immediately after it;
// their source families A/B/C cannot overlap the backend's capture temporaries.
// All other output shapes, address escapes and assembly control flow stay opaque.
void extractAssemblyOutputs(IRFunction& f, size_t& next) {
    if (f.mode != FunctionMode::Normal) return;
    std::map<std::string, Type> locals;
    std::map<std::string, uint32_t> sizes;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "alloca" && wordType(i.type)) { locals[i.result] = i.type; sizes[i.result] = *number(i.operands[0]); }
    Names escapes;
    bool rawFrame = false;
    std::map<std::string, std::vector<std::pair<const IRInstruction*, size_t>>> references;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        for (const auto& v : irValueUses(i)) if (locals.count(v) &&
            !((i.opcode == "load" && i.operands[0] == v) ||
              (i.opcode == "store" && i.operands[1] == v && i.operands[0] != v))) escapes.insert(v);
        for (size_t n = 0; n < i.assembly.size(); ++n) {
            const auto& line = i.assembly[n]; rawFrame = rawFrame || line.frameAccess;
            escapes.insert(line.addressObject);
            for (const auto& part : line.parts) if (!part.symbol.empty()) references[part.symbol].push_back({&i, n});
        }
    }
    for (auto& b : f.blocks) {
        std::vector<IRInstruction> result;
        for (auto& i : b.instructions) {
            size_t start = i.assembly.size();
            if (i.opcode == "asm") while (start && !i.assembly[start - 1].outputObject.empty()) --start;
            bool safe = !rawFrame && start < i.assembly.size() && i.assembly.size() - start <= 3;
            for (const auto& line : i.assembly)
                if (line.label || line.frameAccess || !line.addressObject.empty() ||
                    (!line.opcode.empty() && (line.opcode[0] == 'j' || line.opcode == "loop"))) safe = false;
            for (size_t k = start; safe && k < i.assembly.size(); ++k) {
                const auto& output = i.assembly[k];
                static const Names sources {"al","ah","ax","eax","bl","bh","bx","ebx","cl","ch","cx","ecx","si","di"};
                bool source = sources.count(output.outputRegister);
                if (!source || !locals.count(output.outputObject) || output.outputStorageBytes != sizes.at(output.outputObject)) { safe = false; break; }
                // Captures define typed scalar values, not raw float/bool bits.
                const auto& type = locals.at(output.outputObject);
                if (type.name == "bool") { safe = false; break; }
                if (escapes.count(output.outputObject)) safe = false;
                for (const auto& reference : references[output.outputObject])
                    if (reference.first != &i || reference.second < start) safe = false;
            }
            if (!safe) { result.push_back(std::move(i)); continue; }
            std::vector<IRInstruction> captures, stores;
            for (size_t k = start; k < i.assembly.size(); ++k) {
                const auto& output = i.assembly[k]; auto name = "%opt" + std::to_string(next++);
                const auto& type = locals.at(output.outputObject);
                captures.push_back({name, "asm_read", type, {output.outputRegister, std::to_string(output.outputBytes)}, output.location});
                stores.push_back({{}, "store", type, {name, output.outputObject}, output.location});
            }
            i.assembly.resize(start); result.push_back(std::move(i));
            result.insert(result.end(), captures.begin(), captures.end());
            result.insert(result.end(), stores.begin(), stores.end());
        }
        b.instructions = std::move(result);
    }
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
    bool rawFrame = false;
    Names assemblyObjects;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) for (const auto& line : i.assembly) {
        rawFrame = rawFrame || line.frameAccess;
        assemblyObjects.insert(line.addressObject);
        for (const auto& part : line.parts) if (!part.symbol.empty()) assemblyObjects.insert(part.symbol);
    }
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        if (!i.result.empty()) definitions[i.result] = &i;
        if ((!irPure(i) && i.opcode != "alloca") || (i.opcode == "alloca" && (rawFrame || assemblyObjects.count(i.result) || parameters.count(i.result)))) work.push_back(&i);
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
bool deadStores(IRFunction& f) {
    auto slots = privateSlots(f, true);
    for (const auto& p : f.parameterLocals) slots.erase(p);
    if (slots.empty()) return false;
    Names readSlots;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "load" && slots.count(i.operands[0])) readSlots.insert(i.operands[0]);
    IRControlFlow cfg(f);
    // Backward may-read analysis. An observable effect is a barrier even when
    // its result is unused: retain preceding stores on potentially faulting paths.
    std::vector<Names> incoming(f.blocks.size()), outgoing(f.blocks.size());
    auto transfer = [&](const IRBlock& block, Names live) {
        for (auto it = block.instructions.rbegin(); it != block.instructions.rend(); ++it) {
            if (it->opcode == "store" && slots.count(it->operands[1])) live.erase(it->operands[1]);
            else if (it->opcode == "load" && slots.count(it->operands[0])) live.insert(it->operands[0]);
            else if (!irPure(*it) && !terminator(it->opcode) && it->opcode != "alloca") live.insert(readSlots.begin(), readSlots.end());
        }
        return live;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t b = f.blocks.size(); b-- > 0;) {
            Names out;
            for (auto s : cfg.successors[b]) out.insert(incoming[s].begin(), incoming[s].end());
            auto in = transfer(f.blocks[b], out);
            if (in != incoming[b] || out != outgoing[b]) { incoming[b] = std::move(in); outgoing[b] = std::move(out); changed = true; }
        }
    }
    bool removed = false;
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        auto live = outgoing[b]; std::set<size_t> dead;
        auto& instructions = f.blocks[b].instructions;
        for (size_t k = instructions.size(); k-- > 0;) {
            const auto& i = instructions[k];
            if (i.opcode == "store" && slots.count(i.operands[1])) {
                if (!live.count(i.operands[1])) dead.insert(k);
                live.erase(i.operands[1]);
            } else if (i.opcode == "load" && slots.count(i.operands[0])) live.insert(i.operands[0]);
            else if (!irPure(i) && !terminator(i.opcode) && i.opcode != "alloca") live.insert(readSlots.begin(), readSlots.end());
        }
        if (dead.empty()) continue;
        std::vector<IRInstruction> kept;
        for (size_t k = 0; k < instructions.size(); ++k) if (!dead.count(k)) kept.push_back(std::move(instructions[k]));
        instructions = std::move(kept); removed = true;
    }
    return removed;
}
bool combineInstructions(IRFunction& f) {
    std::map<std::string, IRInstruction> definitions;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) if (!i.result.empty()) definitions[i.result] = i;
    bool changed = false;
    for (auto& b : f.blocks) for (auto& i : b.instructions) {
        if (i.operands.size() != 2 || !number(i.operands[1])) continue;
        auto d = definitions.find(i.operands[0]); if (d == definitions.end()) continue;
        const auto& inner = d->second;
        if (inner.operands.size() != 2 || !number(inner.operands[1])) continue;
        auto a = *number(inner.operands[1]), z = *number(i.operands[1]);
        if (i.opcode == "field_addr" && inner.opcode == "field_addr") {
            i.operands = {inner.operands[0], std::to_string(a + z)}; changed = true;
        } else if ((i.type.name == "int32" || i.type.name == "uint32") && i.type.kind == Type::Kind::Value && inner.type == i.type) {
            auto add = [](const std::string& op) { return op == "add" || op == "binary.+"; };
            auto sub = [](const std::string& op) { return op == "sub" || op == "binary.-"; };
            if ((add(i.opcode) || sub(i.opcode)) && (add(inner.opcode) || sub(inner.opcode))) {
                auto offset = (sub(inner.opcode) ? 0u - a : a) + (sub(i.opcode) ? 0u - z : z);
                i.opcode = "binary.+"; i.operands = {inner.operands[0], std::to_string(offset)}; changed = true;
            } else if (i.opcode == inner.opcode && (i.opcode == "binary.&" || i.opcode == "binary.|" || i.opcode == "binary.^")) {
                i.operands = {inner.operands[0], std::to_string(i.opcode == "binary.&" ? a & z : i.opcode == "binary.|" ? a | z : a ^ z)}; changed = true;
            }
        }
    }
    return changed;
}
bool simplifyRanges(IRFunction& f) {
    IRIntegerRanges ranges(f); bool changed = false;
    for (auto& b : f.blocks) for (auto& i : b.instructions) {
        // Do this in IR, before CSE/LICM: repeated signed operations can then
        // share and hoist their shifts/masks. Negative rounding stays untouched.
        if (i.type.name == "int32" && i.operands.size() == 2 && ranges.nonnegative(i.operands[0]) &&
            (i.opcode == "binary./" || i.opcode == "binary.%")) {
            auto divisor = number(i.operands[1]);
            if (divisor && *divisor && *divisor <= INT32_MAX && !(*divisor & (*divisor - 1))) {
                if (i.opcode == "binary.%") { i.opcode = "binary.&"; i.operands[1] = std::to_string(*divisor - 1); }
                else {
                    unsigned shift = 0; for (auto n = *divisor; n > 1; n >>= 1) ++shift;
                    i.opcode = "binary.>>"; i.operands[1] = std::to_string(shift);
                }
                changed = true;
            }
        }
        if (i.opcode.find("compare.") != 0 || !typedInteger(i.opcode) || i.operands.size() != 2) continue;
        auto a = ranges.get(i.operands[0]), z = ranges.get(i.operands[1]);
        bool sign = typed(i.opcode) == "int32";
        if (sign && ((a.first <= INT32_MAX && a.second > INT32_MAX) || (z.first <= INT32_MAX && z.second > INT32_MAX))) continue;
        int64_t lo = sign ? signedWord(a.first) : int64_t(a.first), hi = sign ? signedWord(a.second) : int64_t(a.second);
        int64_t zl = sign ? signedWord(z.first) : int64_t(z.first), zh = sign ? signedWord(z.second) : int64_t(z.second);
        auto op = i.opcode.substr(8, i.opcode.rfind('<') - 8); std::optional<bool> result;
        if (op == "<" && (hi < zl || lo >= zh)) result = hi < zl;
        if (op == "<=" && (hi <= zl || lo > zh)) result = hi <= zl;
        if (op == ">" && (lo > zh || hi <= zl)) result = lo > zh;
        if (op == ">=" && (lo >= zh || hi < zl)) result = lo >= zh;
        if ((op == "==" || op == "!=") && (hi < zl || zh < lo || (lo == hi && zl == zh)))
            result = op == "==" ? lo == zl : lo != zl;
        if (result) { i.opcode = "cast<uint32>"; i.operands = {*result ? "1" : "0"}; changed = true; }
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
    struct Candidate { std::vector<IRInstruction> body; std::string result; std::vector<std::string> args; size_t bytes = 0; };
    std::map<std::string, Candidate> candidates;
    for (const auto& f : module.functions) {
        if (f.mode != FunctionMode::Normal || f.blocks.size() != 1 || (!wordType(f.returnType) && f.returnType.name != "void")) continue;
        if (std::any_of(f.parameters.begin(), f.parameters.end(), [](const auto& p) { return !wordType(p.second); })) continue;
        Candidate candidate; Replacements replacements;
        std::map<std::string, std::string> bindings;
        for (size_t k = 0; k < f.parameterLocals.size(); ++k)
            if (!f.parameterLocals[k].empty()) bindings[f.parameterLocals[k]] = f.parameters[k].first;
        for (const auto& p : f.parameters) candidate.args.push_back(p.first);
        bool valid = true, returned = false; size_t cost = 0;
        for (auto i : f.blocks.front().instructions) {
            rewrite(i, replacements);
            if (i.opcode == "alloca" && bindings.count(i.result)) continue;
            if (i.opcode == "store" && bindings.count(i.operands[1]) && bindings.at(i.operands[1]) == i.operands[0]) continue;
            if (i.opcode == "load" && bindings.count(i.operands[0])) { replacements[i.result] = bindings.at(i.operands[0]); continue; }
            // Parameter objects have callee-owned addresses. Substituting their
            // values is safe only when no other instruction observes that address.
            for (const auto& value : irValueUses(i)) if (bindings.count(value)) valid = false;
            if (!valid) break;
            if (i.opcode == "ret") { returned = true; if (!i.operands.empty()) candidate.result = i.operands[0]; continue; }
            bool memory = (i.opcode == "load" || i.opcode == "store") && wordType(i.type);
            bool division = (i.opcode == "binary./" || i.opcode == "binary.%") && integerType(i.type);
            if ((!irPure(i) && !memory && !division) || i.opcode == "phi") { valid = false; break; }
            cost += memory ? 2 : 1;
            // Conservative code-size allowance, independent of source length.
            // Address construction can require two machine instructions.
            candidate.bytes += i.opcode == "element_addr" ? 16 : memory || division ? 12 : 8;
            candidate.body.push_back(std::move(i));
        }
        if (valid && returned && cost <= 16 && candidate.body.size() <= 12) candidates.emplace(f.name, std::move(candidate));
    }
    for (auto& f : module.functions) {
        if (f.mode != FunctionMode::Normal) continue;
        size_t budget = 96, byteBudget = 384; Replacements replacements;
        for (auto& b : f.blocks) {
            std::vector<IRInstruction> kept;
            for (auto& i : b.instructions) {
                rewrite(i, replacements);
                auto found = i.opcode == "call" ? candidates.find(i.operands[0]) : candidates.end();
                if (found == candidates.end() || found->first == f.name || found->second.args.size() != i.callArguments.size() ||
                    budget < found->second.body.size() + 1 || byteBudget < found->second.bytes) { kept.push_back(std::move(i)); continue; }
                const auto& candidate = found->second; Replacements arguments;
                for (size_t k = 0; k < candidate.args.size(); ++k) arguments[candidate.args[k]] = i.callArguments[k].value;
                for (const auto& original : candidate.body) {
                    auto clone = original; rewrite(clone, arguments);
                    if (!clone.result.empty()) { clone.result = "%opt" + std::to_string(next++); arguments[original.result] = clone.result; }
                    kept.push_back(std::move(clone));
                }
                if (!i.result.empty()) replacements[i.result] = resolve(candidate.result, arguments);
                budget -= candidate.body.size() + 1;
                byteBudget -= candidate.bytes;
            }
            b.instructions = std::move(kept);
        }
        rewrite(f, replacements);
    }
}
// Delay a pure increment until after the last use of its old value. This lets
// two-address allocation coalesce a postfix update with its loop-carried phi.
void sinkUpdates(IRFunction& f) {
    for (auto& b : f.blocks) for (size_t k = 0; k + 1 < b.instructions.size(); ++k) {
        const auto update = b.instructions[k];
        if ((update.opcode != "add" && update.opcode != "sub" && update.opcode != "binary.+" && update.opcode != "binary.-") ||
            !wordType(update.type) || update.operands.size() != 2 || !number(update.operands[1])) continue;
        size_t last = k;
        Names oldValues {update.operands[0]};
        for (size_t j = k + 1; j + 1 < b.instructions.size(); ++j) {
            const auto& i = b.instructions[j];
            if (i.opcode == "asm" || i.opcode == "asm_read" || i.opcode == "call" || i.opcode == "call_raw") break;
            auto values = irValueUses(i);
            if (std::find(values.begin(), values.end(), update.result) != values.end()) break;
            bool old = false;
            for (const auto& v : values) old = old || oldValues.count(v);
            if (old) {
                last = j;
                if (irPure(i)) oldValues.insert(i.result);
            }
        }
        if (last > k) {
            b.instructions.erase(b.instructions.begin() + k);
            b.instructions.insert(b.instructions.begin() + last, update);
        }
    }
}
// Keep a zero-trip guard and move the test onto the single latch. A value
// leaving the loop is the initial value on the guard edge and the updated
// value on the latch edge, not the phi at the start of the final iteration.
void rotateLoops(IRFunction& f, size_t& next) {
    IRControlFlow cfg(f);
    size_t instructions = 0;
    for (const auto& b : f.blocks) instructions += b.instructions.size();
    const bool large = instructions > 256 || f.blocks.size() > 64;
    for (size_t h = 1; h < f.blocks.size(); ++h) {
        const auto original = f.blocks[h];
        const auto& term = original.instructions.back();
        if (term.opcode != "br_if" || cfg.predecessors[h].size() != 2) continue;
        auto body = cfg.indices.at(term.operands[1]), exit = cfg.indices.at(term.operands[2]);
        if (body == h || exit == h || body == exit || cfg.predecessors[body] != std::set<size_t>{h} ||
            f.blocks[body].instructions.front().opcode == "phi") continue;
        std::vector<size_t> back;
        for (auto p : cfg.predecessors[h]) if (cfg.dominators[p].count(h)) back.push_back(p);
        if (back.size() != 1 || back[0] == h || !cfg.dominators[back[0]].count(body) ||
            f.blocks[back[0]].instructions.back().opcode != "br") continue;
        auto tail = back[0];
        std::set<size_t> loop {h, tail};
        std::vector<size_t> work {tail};
        while (!work.empty()) {
            auto b = work.back(); work.pop_back();
            for (auto p : cfg.predecessors[b]) if (loop.insert(p).second) work.push_back(p);
        }
        if (loop.count(exit)) continue;
        Names defined, carried, liveOut;
        bool safe = true;
        for (auto b : loop) if (b != h)
            for (auto s : cfg.successors[b]) if (!loop.count(s)) safe = false;
        for (size_t k = 0; k + 1 < original.instructions.size(); ++k) {
            const auto& i = original.instructions[k];
            if (!irPure(i) || (i.opcode != "phi" && i.opcode.find("compare.") != 0 &&
                i.opcode.find("truth<") != 0 && i.opcode.find("logical_not<") != 0)) safe = false;
            defined.insert(i.result);
            if (i.opcode == "phi") carried.insert(i.result);
        }
        for (size_t b = 0; b < f.blocks.size(); ++b) if (b != h)
            for (const auto& i : f.blocks[b].instructions) for (const auto& v : irValueUses(i)) if (defined.count(v)) {
                if (!carried.count(v)) safe = false;
                else if (!loop.count(b) && !(b == exit && i.opcode == "phi")) liveOut.insert(v);
            }
        if (!liveOut.empty() && cfg.predecessors[exit] != std::set<size_t>{h}) continue;
        // Large functions use a single greedy allocation. Avoid introducing
        // new merge values there or expanding nontrivial control flow.
        if ((large && (!liveOut.empty() || loop.size() > 2)) || liveOut.size() > 2) continue;
        for (const auto& i : f.blocks[exit].instructions) if (i.opcode == "phi")
            for (const auto& input : i.operands) {
                auto [v, pred] = irPhiInput(input);
                if (pred != original.label && defined.count(v)) safe = false;
            }
        // Do not clone a comparison used to compute a loop-carried value.
        for (const auto& i : original.instructions) if (i.opcode == "phi")
            for (const auto& v : irValueUses(i)) if (defined.count(v) && !carried.count(v)) safe = false;
        if (!safe) continue;
        Replacements initial, following;
        std::vector<IRInstruction> phis, guard, latch;
        for (const auto& i : original.instructions) if (i.opcode == "phi") {
            auto phi = i;
            for (auto& input : phi.operands) {
                auto [v, pred] = irPhiInput(input);
                if (cfg.indices.at(pred) == tail) following[i.result] = v;
                else { initial[i.result] = v; input = "[" + v + ", " + original.label + "]"; }
            }
            phis.push_back(std::move(phi));
        }
        for (const auto& i : original.instructions) if (i.opcode != "phi") {
            auto first = i, again = i;
            // Phi assignments are simultaneous (e.g. swapping two values).
            auto translate = [](IRInstruction& test, const Replacements& values) {
                for (size_t n = 0; n < (test.opcode == "br_if" ? 1 : test.operands.size()); ++n) {
                    auto& v = test.operands[n];
                    if (values.count(v)) v = values.at(v);
                }
            };
            translate(first, initial); translate(again, following);
            if (!i.result.empty()) {
                first.result = "%opt" + std::to_string(next++); initial[i.result] = first.result;
                again.result = "%opt" + std::to_string(next++); following[i.result] = again.result;
            }
            guard.push_back(std::move(first)); latch.push_back(std::move(again));
        }
        const auto& tailLabel = f.blocks[tail].label;
        Replacements outside;
        std::vector<IRInstruction> results;
        for (const auto& phi : phis) if (liveOut.count(phi.result)) {
            auto name = "%opt" + std::to_string(next++);
            outside[phi.result] = name;
            results.push_back({name, "phi", phi.type, {"[" + initial.at(phi.result) + ", " + original.label + "]",
                "[" + following.at(phi.result) + ", " + tailLabel + "]"}, phi.location});
        }
        if (!outside.empty()) for (size_t b = 0; b < f.blocks.size(); ++b) if (!loop.count(b))
            for (auto& i : f.blocks[b].instructions) if (b != exit || i.opcode != "phi") rewrite(i, outside);
        for (auto& i : f.blocks[exit].instructions) if (i.opcode == "phi") {
            for (size_t k = 0; k < i.operands.size(); ++k) {
                auto [v, pred] = irPhiInput(i.operands[k]);
                if (pred != original.label) continue;
                i.operands[k] = "[" + (initial.count(v) ? initial.at(v) : v) + ", " + pred + "]";
                i.operands.push_back("[" + (following.count(v) ? following.at(v) : v) + ", " + tailLabel + "]");
                break;
            }
        }
        auto& out = f.blocks[exit].instructions;
        out.insert(out.begin(), results.begin(), results.end());
        auto& instructions = f.blocks[body].instructions;
        instructions.insert(instructions.begin(), phis.begin(), phis.end());
        auto& end = f.blocks[tail].instructions;
        end.pop_back(); end.insert(end.end(), latch.begin(), latch.end());
        f.blocks[h].instructions = std::move(guard);
        cfg = IRControlFlow(f);
    }
}
// A finite self-loop with a unit induction and an affine reduction needs
// only one multiply and one add. All arithmetic below is modulo 2^32.
void foldAffineSums(IRFunction& f, size_t& next) {
    if (f.mode != FunctionMode::Normal) return;
    for (auto& b : f.blocks) {
        const auto& code = b.instructions;
        const auto& branch = code.back();
        if (code.size() < 7 || code.size() > 20 || branch.opcode != "br_if" ||
            branch.operands[1] != b.label || branch.operands[2] == b.label ||
            code[0].opcode != "phi" || code[1].opcode != "phi") continue;
        const auto& truth = code[code.size()-2];
        const auto& cmp = code[code.size()-3];
        if (truth.opcode != "truth<int32>" || truth.result != branch.operands[0] ||
            truth.operands[0] != cmp.result || (cmp.opcode != "compare.<<int32>" && cmp.opcode != "compare.<<uint32>")) continue;
        auto bound = number(cmp.operands[1]);
        if (!bound || !*bound || (typed(cmp.opcode) == "int32" && *bound > INT32_MAX)) continue;
        auto incoming = [&](const IRInstruction& phi, bool back) -> std::string {
            for (const auto& input : phi.operands) {
                auto [v, p] = irPhiInput(input);
                if ((p == b.label) == back) return v;
            }
            return {};
        };
        const auto& iv = code[incoming(code[0], true) == cmp.operands[0] ? 0 : 1];
        const auto& sum = code[&iv == &code[0] ? 1 : 0];
        auto result = incoming(sum, true);
        auto start = number(incoming(sum, false));
        if (!start || iv.type != sum.type || iv.type.kind != Type::Kind::Value || iv.type.name != typed(cmp.opcode) ||
            iv.operands.size() != 2 || sum.operands.size() != 2 || incoming(iv, false) != "0" ||
            incoming(iv, true) != cmp.operands[0] || result.empty()) continue;
        Names local;
        for (const auto& i : code) if (!i.result.empty()) local.insert(i.result);
        bool safe = true;
        for (const auto& other : f.blocks) if (&other != &b) for (const auto& i : other.instructions)
            for (const auto& v : irValueUses(i)) if (local.count(v) && v != result) safe = false;
        // Recognize sum' = sum + a*i + b*x + c for one invariant x.
        struct Form { uint32_t sum, index, invariant, constant; };
        std::map<std::string, Form> forms {{iv.result, {0,1,0,0}}, {sum.result, {1,0,0,0}}};
        std::string invariant;
        auto get = [&](const std::string& v) -> Form {
            if (forms.count(v)) return forms.at(v);
            if (auto n = number(v)) return {0,0,0,*n};
            if (local.count(v) || v.empty() || v[0] != '%' || (!invariant.empty() && invariant != v)) safe = false;
            invariant = v;
            return {0,0,1,0};
        };
        bool scaled = false;
        for (size_t k = 2; safe && k + 3 < code.size(); ++k) {
            const auto& i = code[k];
            if (i.type != sum.type || i.operands.size() != 2 || i.result.empty()) { safe = false; break; }
            auto a = get(i.operands[0]), d = get(i.operands[1]);
            uint32_t sign = 1;
            if (i.opcode == "binary.*" && number(i.operands[1])) {
                scaled = true;
                sign = d.constant; d = a; a = {};
            } else if (i.opcode == "sub" || i.opcode == "binary.-") sign = UINT32_MAX;
            else if (i.opcode != "add" && i.opcode != "binary.+") { safe = false; break; }
            forms[i.result] = {a.sum + sign*d.sum, a.index + sign*d.index,
                               a.invariant + sign*d.invariant, a.constant + sign*d.constant};
        }
        if (!safe || !scaled || !forms.count(result) || !forms.count(cmp.operands[0])) continue;
        auto step = forms.at(cmp.operands[0]), total = forms.at(result);
        if (step.sum || step.invariant || step.index != 1 || step.constant != 1 || total.sum != 1 ||
            !local.count(result) || result == sum.result || result == iv.result) continue;
        uint32_t n = *bound;
        uint32_t triangle = uint32_t(uint64_t(n) * (n - 1) / 2);
        uint32_t bias = *start + total.constant*n + total.index*triangle;
        std::vector<IRInstruction> replacement;
        std::string product = "0";
        if (total.invariant) {
            product = "%opt" + std::to_string(next++);
            replacement.push_back({product, "binary.*", sum.type, {invariant, std::to_string(total.invariant*n)}, sum.location});
        }
        replacement.push_back({result, "binary.+", sum.type, {product, std::to_string(bias)}, sum.location});
        Type none; none.name = "void";
        replacement.push_back({"", "br", none, {branch.operands[2]}, branch.location});
        b.instructions = std::move(replacement);
    }
}

// Recreate inexpensive array address expressions next to their memory uses.
// This happens before liveness, so the actual index and base are kept alive
// across intervening definitions and calls. Never clone the load itself.
void rematerializeIndices(IRFunction& f, size_t& next) {
    if (f.mode != FunctionMode::Normal) return;
    std::map<std::string, IRInstruction> recipes, offsets;
    std::map<std::string, size_t> uses, accesses;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        if (i.opcode == "element_addr" && i.operands[0][0] == '@' &&
            (i.operands[2] == "1" || i.operands[2] == "2" || i.operands[2] == "4"))
            recipes[i.result] = i;
        if ((i.opcode == "binary.+" || i.opcode == "binary.-" || i.opcode == "add" || i.opcode == "sub") &&
            i.type.kind == Type::Kind::Value && (i.type.name == "int32" || i.type.name == "uint32") &&
            number(i.operands[1])) offsets[i.result] = i;
        for (const auto& v : irValueUses(i)) ++uses[v];
        if ((i.opcode == "load" || i.opcode == "store") && wordType(i.type)) ++accesses[i.operands.back()];
    }
    if (recipes.empty()) return;
    bool changed = false;
    for (auto& b : f.blocks) {
        std::vector<IRInstruction> out;
        for (auto& i : b.instructions) {
            if (i.opcode == "load" || i.opcode == "store") {
                auto& pointer = i.operands.back();
                if (recipes.count(pointer) && uses[pointer] == accesses[pointer] &&
                    (uses[pointer] > 1 || out.empty() || out.back().result != pointer)) {
                    auto addr = recipes.at(pointer);
                    auto& index = addr.operands[1];
                    if (offsets.count(index) && uses[index] == 1) {
                        auto adjusted = offsets.at(index);
                        index = adjusted.result = "%opt" + std::to_string(next++);
                        out.push_back(std::move(adjusted));
                    }
                    pointer = addr.result = "%opt" + std::to_string(next++);
                    out.push_back(std::move(addr));
                    changed = true;
                }
            }
            out.push_back(std::move(i));
        }
        b.instructions = std::move(out);
    }
    if (changed) eliminateDead(f);
}

// Inline small pure two-return diamonds at hot direct calls. Split the caller
// at the call and keep its SSA result as the join phi. No argument evaluation
// moves into a conditional arm. Keep the original callable definition.
void inlineDiamonds(IRModule& module, size_t& next) {
    std::map<std::string, IRFunction> candidates;
    for (const auto& g : module.functions) {
        if (g.mode != FunctionMode::Normal || g.blocks.size() != 3 || !integerType(g.returnType) ||
            g.parameters.size() != 1 || !integerType(g.parameters.front().second)) continue;
        const auto& test = g.blocks.front().instructions.back();
        if (test.opcode != "br_if" || test.operands[1] == test.operands[2] ||
            Names{test.operands[1], test.operands[2]} != Names{g.blocks[1].label, g.blocks[2].label}) continue;
        bool valid = true;
        size_t bytes = 6;
        for (const auto& b : g.blocks) {
            if (&b != &g.blocks.front() && b.instructions.back().opcode != "ret") valid = false;
            for (const auto& i : b.instructions) {
                if (i.opcode == "ret" || i.opcode == "br_if") continue;
                if (!irPure(i) || i.opcode == "phi" || !integerType(i.type)) valid = false;
                bytes += 7;
            }
        }
        if (valid && bytes <= 34) candidates.emplace(g.name, g);
    }
    if (candidates.empty()) return;
    for (auto& f : module.functions) {
        if (f.mode != FunctionMode::Normal || f.blocks.size() > 60) continue;
        IRControlFlow cfg(f);
        size_t budget = 4;
        for (size_t bi = f.blocks.size(); bi-- > 0 && budget;) {
            auto& block = f.blocks[bi];
            bool hot = false;
            for (auto s : cfg.successors[bi]) if (cfg.dominators[bi].count(s)) hot = true;
            if (!hot) continue;
            for (size_t k = 0; k < block.instructions.size(); ++k) {
                auto call = block.instructions[k];
                if (call.opcode != "call" || call.result.empty() || call.callArguments.size() != 1 ||
                    !candidates.count(call.operands[0]) || call.operands[0] == f.name) continue;
                const auto& g = candidates.at(call.operands[0]);
                if (g.returnType != call.type || g.parameters[0].second != call.callArguments[0].type) continue;
                auto fresh = [&]() { return "opt_inline_" + std::to_string(next++); };
                IRBlock yes{fresh(), {}, true}, no{fresh(), {}, true}, join{fresh(), {}, true};
                // Simultaneous substitution: callee and caller may both use %arg0 or %v1.
                Replacements names {{g.parameters[0].first, call.callArguments[0].value}};
                auto rename = [&](std::string v) { return names.count(v) ? names.at(v) : v; };
                auto clone = [&](const IRBlock& from, IRBlock& to) {
                    for (auto i : from.instructions) {
                        if (terminator(i.opcode)) break;
                        for (auto& arg : i.operands) arg = rename(arg);
                        auto result = "%opt" + std::to_string(next++);
                        names[i.result] = result; i.result = result;
                        to.instructions.push_back(std::move(i));
                    }
                };
                for (auto& b : f.blocks) for (auto& i : b.instructions) if (i.opcode == "phi")
                    for (auto& input : i.operands) {
                        auto [v, pred] = irPhiInput(input);
                        if (pred == block.label) input = "[" + v + ", " + join.label + "]";
                    }
                join.instructions.assign(block.instructions.begin() + k + 1, block.instructions.end());
                block.instructions.resize(k);
                clone(g.blocks[0], block);
                auto test = g.blocks[0].instructions.back();
                auto t = test.operands[1] == g.blocks[1].label ? 1u : 2u;
                test.operands = {rename(test.operands[0]), yes.label, no.label};
                block.instructions.push_back(test);
                IRInstruction phi{call.result, "phi", call.type, {}, call.location};
                // A zero return is an identity for these reductions. Move the
                // sole use into the nonzero arm, leaving a copy on the other.
                const auto use = join.instructions.front();
                bool reduce = (use.opcode == "binary.+" || use.opcode == "binary.-" ||
                    use.opcode == "binary.|" || use.opcode == "binary.^") &&
                    use.type == call.type && use.operands[1] == call.result &&
                    (g.blocks[1].instructions.back().operands[0] == "0" ||
                     g.blocks[2].instructions.back().operands[0] == "0");
                if (reduce) {
                    size_t count = 0;
                    auto countUses = [&](const IRBlock& b) {
                        for (const auto& i : b.instructions) for (const auto& v : irValueUses(i))
                            if (v == call.result) ++count;
                    };
                    for (const auto& b : f.blocks) countUses(b);
                    countUses(join);
                    reduce = count == 1;
                }
                if (reduce) {
                    phi.result = use.result;
                    join.instructions.erase(join.instructions.begin());
                }
                auto arm = [&](const IRBlock& from, IRBlock& to) {
                    clone(from, to);
                    auto value = rename(from.instructions.back().operands[0]);
                    if (reduce && value == "0") value = use.operands[0];
                    else if (reduce) {
                        auto op = use;
                        op.operands[1] = value;
                        value = op.result = "%opt" + std::to_string(next++);
                        to.instructions.push_back(std::move(op));
                    }
                    phi.operands.push_back("[" + value + ", " + to.label + "]");
                    Type none; none.name = "void";
                    to.instructions.push_back({"", "br", none, {join.label}, call.location});
                };
                arm(g.blocks[t], yes); arm(g.blocks[3-t], no);
                join.instructions.insert(join.instructions.begin(), std::move(phi));
                f.blocks.insert(f.blocks.begin() + bi + 1, {yes, no, join});
                --budget;
                break;
            }
        }
    }
}
void loopPreheaders(IRFunction& f, size_t& next) {
    // Split only a unique entering edge; multiple entering values need a new
    // phi merge and are deliberately left to a future loop canonicalizer.
    IRControlFlow cfg(f);
    for (size_t h = 1; h < f.blocks.size(); ++h) {
        std::vector<size_t> outside; bool loop = false;
        for (auto p : cfg.predecessors[h]) {
            if (cfg.dominators[p].count(h)) loop = true; else outside.push_back(p);
        }
        if (!loop || outside.size() != 1 || cfg.successors[outside[0]].size() == 1) continue;
        auto source = f.blocks[outside[0]].label, target = f.blocks[h].label;
        auto name = "opt.preheader." + std::to_string(next++);
        auto& term = f.blocks[outside[0]].instructions.back();
        if (term.opcode == "br_if") {
            for (size_t k = 1; k < term.operands.size(); ++k) if (term.operands[k] == target) term.operands[k] = name;
        } else if (term.opcode == "switch") {
            for (size_t k = 1; k < term.operands.size(); k += 2) if (term.operands[k] == target) term.operands[k] = name;
        } else continue;
        for (auto& i : f.blocks[h].instructions) if (i.opcode == "phi") for (auto& input : i.operands) {
            auto [value, pred] = irPhiInput(input); if (pred == source) input = "[" + value + ", " + name + "]";
        }
        IRBlock pre; pre.label = name; pre.terminated = true;
        pre.instructions.push_back({{}, "br", Type{}, {target}, term.location});
        f.blocks.insert(f.blocks.begin() + h, std::move(pre)); ++h;
        cfg = IRControlFlow(f);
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
// Memory LICM needs an object-and-bounds proof. A mutable pointer's initializer
// is not that proof: unknown pointer stores (including wrapping framebuffer
// addresses) keep every potentially aliased global load inside the loop.
void hoistLoads(IRFunction& f, const CompilerContext& c) {
    // Explicit placement can put a declaration in device memory; an ordinary
    // global name alone then does not prove a non-observable RAM read.
    for (const auto& l : c.ir.layout) if (l.kind == "address" || l.kind == "address_expr") return;
    for (const auto& function : c.ir.functions) if (function.mode == FunctionMode::Interrupt) return;
    std::map<std::string, const IRInstruction*> defs;
    std::map<std::string, uint64_t> sizes;
    std::map<std::string, std::optional<uint32_t>> locations;
    for (const auto& g : c.ir.globals) { sizes[g.name] = g.size; locations[g.name] = g.address; }
    auto disjoint = [&](const std::string& a, const std::string& b) {
        if (a == b) return false;
        if (locations.count(a) && locations.count(b) && locations.at(a) && locations.at(b)) {
            uint64_t first = *locations.at(a), second = *locations.at(b);
            if (first + sizes.at(a) > uint64_t(UINT32_MAX) + 1 || second + sizes.at(b) > uint64_t(UINT32_MAX) + 1) return false;
            return first + sizes.at(a) <= second || second + sizes.at(b) <= first;
        }
        return true;
    };
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
        if (!i.result.empty()) defs[i.result] = &i;
        if (i.opcode == "alloca") sizes[i.result] = *number(i.operands[0]);
    }
    IRIntegerRanges ranges(f);
    struct Range { std::string root; uint64_t end; };
    std::function<std::optional<Range>(const std::string&, size_t)> object = [&](const std::string& v, size_t depth) -> std::optional<Range> {
        if (depth > defs.size()) return {};
        if (sizes.count(v)) return Range{v, 0};
        auto found = defs.find(v); if (found == defs.end()) return {};
        const auto& i = *found->second;
        if (i.opcode != "field_addr" && i.opcode != "element_addr") return {};
        auto base = object(i.operands[0], depth + 1); if (!base) return {};
        uint64_t offset = ranges.get(i.operands[1]).second;
        if (i.opcode == "element_addr") {
            auto stride = number(i.operands[2]); if (!stride) return {};
            offset *= *stride;
        }
        if (offset > UINT32_MAX || base->end + offset > sizes.at(base->root)) return {};
        base->end += offset; return base;
    };
    IRControlFlow cfg(f);
    for (size_t h = 1; h < f.blocks.size(); ++h) {
        if (!cfg.successors[h].count(h) || cfg.predecessors[h].size() != 2) continue;
        size_t pre = h;
        for (auto p : cfg.predecessors[h]) if (p != h && cfg.successors[p].size() == 1) pre = p;
        if (pre == h) continue;
        Names modified;
        bool safe = true;
        for (const auto& i : f.blocks[h].instructions) {
            if (i.opcode == "store") {
                auto dest = object(i.operands[1], 0);
                auto bytes = i.type.kind == Type::Kind::Pointer ? 4u :
                    i.type.name == "uint8" || i.type.name == "int8" || i.type.name == "char" || i.type.name == "bool" ? 1u :
                    i.type.name == "uint16" || i.type.name == "int16" ? 2u : 4u;
                if (!wordType(i.type) || !dest || dest->end + bytes > sizes.at(dest->root)) safe = false;
                else modified.insert(dest->root);
            } else if (i.opcode != "load" && i.opcode != "br_if" && !irPure(i)) safe = false;
        }
        if (!safe) continue;
        bool beforeEffects = true;
        std::vector<IRInstruction> kept;
        for (auto& i : f.blocks[h].instructions) {
            bool move = beforeEffects && i.opcode == "load" && wordType(i.type) &&
                i.operands[0][0] == '@' && sizes.count(i.operands[0]) && !modified.count(i.operands[0]);
            if (move) for (const auto& root : modified) move = move && disjoint(i.operands[0], root);
            if (move) {
                auto& target = f.blocks[pre].instructions; target.insert(target.end() - 1, std::move(i));
            } else {
                beforeEffects = beforeEffects && irPure(i);
                kept.push_back(std::move(i));
            }
        }
        f.blocks[h].instructions = std::move(kept);
        // The definition pointers above are invalid after vector compaction.
        return;
    }
}
void reduceLoopAddresses(IRFunction& f, size_t& next, bool scalarRecurrences = true, bool reuseInductionsOnly = false) {
    IRControlFlow cfg(f);
    IRIntegerRanges recurrenceRanges(f);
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
            bool scaledInduction = false;
            for (auto b : loop) {
                if (scaledInduction) break;
                auto original = f.blocks[b].instructions;
                for (const auto& address : original) {
                    bool pointer = address.opcode == "element_addr";
                    bool multiply = address.opcode == "binary.*", shift = address.opcode == "binary.<<";
                    // Newly inlined single-use scalar chains already stay in
                    // EAX. Replacing a native multiply with another carried phi
                    // adds setup/edge work without reducing its instruction count.
                    if (!pointer && !scalarRecurrences) continue;
                    if ((!pointer && !multiply && !shift) || replacements.count(address.result) ||
                        (!pointer && (address.type.kind != Type::Kind::Value || (address.type.name != "int32" && address.type.name != "uint32")))) continue;
                    // A recurrence adds a live value. With several existing
                    // loop-carried values it commonly replaces a native multiply
                    // with spills/edge moves, increasing both size and work.
                    auto carried = std::count_if(f.blocks[header].instructions.begin(), f.blocks[header].instructions.end(), [](const IRInstruction& i) { return i.opcode == "phi"; });
                    if (!pointer && reuseInductionsOnly && carried <= 1) continue;
                    auto index = pointer ? 1u : 0u, scale = pointer ? 2u : 1u;
                    if (address.operands.size() <= scale || address.operands[index] != induction.result || !number(address.operands[scale])) continue;
                    auto stride = *number(address.operands[scale]);
                    if (shift) { if (stride >= 32) continue; stride = uint32_t(1) << stride; }
                    // Scales 1/2/4 already fit TKY's memory operand. A recurrence
                    // is useful for packed structures whose stride needs a multiply.
                    if (!stride || stride == 1 || (pointer && (stride == 2 || stride == 4))) continue;
                    if (!pointer && carried > 1) {
                        // Under pressure, replace rather than add an induction.
                        // Its only data use must be this scale; all other uses
                        // are a positive finite unit-step bound and backedge.
                        // Restrict to nonwrapping scaled domains so comparisons
                        // and the zero-trip edge keep exactly their old meaning.
                        auto start = number(initial); bool safe = start && step == 1;
                        uint64_t limit = induction.type.name == "int32" ? uint64_t(INT32_MAX) : uint64_t(UINT32_MAX);
                        std::set<std::string> comparisons;
                        uint32_t bound = 0;
                        for (const auto& block : f.blocks) for (const auto& use : block.instructions) {
                            for (const auto& value : irValueUses(use)) if (value == induction.result || value == update) {
                                if (use.result == address.result || use.result == update || use.result == induction.result) continue;
                                if (loop.count(cfg.indices.at(block.label)) && use.opcode == "compare.<<" + induction.type.name + ">" &&
                                    use.operands.size() == 2 && use.operands[0] == value && number(use.operands[1])) {
                                    auto n = *number(use.operands[1]);
                                    if (!n || (bound && n != bound)) safe = false;
                                    bound = n; comparisons.insert(use.result);
                                } else safe = false;
                            }
                        }
                        if (!safe || !bound || *start >= bound || uint64_t(bound) * stride > limit ||
                            recurrenceRanges.get(induction.result).second > bound || recurrenceRanges.get(update).second > bound) continue;
                        // This branch carries no new live range or entry/exit
                        // copies. Repeated scales with additional data uses stay
                        // on the existing path instead of guessing pressure.
                        for (auto& block : f.blocks) for (auto& use : block.instructions) {
                            if (use.result == induction.result) for (auto& input : use.operands) {
                                auto [v,p] = irPhiInput(input);
                                if (cfg.indices.at(p) == pre) input = "[" + std::to_string(*start * stride) + ", " + p + "]";
                            }
                            if (use.result == update) { use.opcode = "binary.+"; use.operands[1] = std::to_string(stride); }
                            if (comparisons.count(use.result)) use.operands[1] = std::to_string(bound * stride);
                        }
                        replacements[address.result] = induction.result;
                        scaledInduction = true; break;
                    }
                    if (pointer) {
                        auto base = address.operands[0]; auto d = definitions.find(base);
                        if (d != definitions.end() && !cfg.dominators[pre].count(d->second.first)) continue;
                        if (d == definitions.end() && base[0] == '%' && !arguments.count(base)) continue;
                    }
                    auto first = "%opt" + std::to_string(next++), phi = "%opt" + std::to_string(next++), following = "%opt" + std::to_string(next++);
                    auto start = address; start.result = first; start.operands[index] = initial;
                    IRInstruction recurrence {phi, "phi", address.type, {"[" + first + ", " + f.blocks[pre].label + "]", "[" + following + ", " + f.blocks[latch].label + "]"}, address.location};
                    IRInstruction advance {following, pointer ? "field_addr" : "binary.+", address.type, {phi, std::to_string(step * stride)}, address.location};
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
void shareAffineAddresses(IRFunction& f) {
    struct Definition { size_t block, instruction; IRInstruction value; };
    std::map<std::string, Definition> definitions;
    for (size_t b = 0; b < f.blocks.size(); ++b) for (size_t k = 0; k < f.blocks[b].instructions.size(); ++k) {
        const auto& i = f.blocks[b].instructions[k]; if (!i.result.empty()) definitions[i.result] = {b, k, i};
    }
    IRControlFlow cfg(f);
    struct Address { size_t block, instruction; std::string result; Type type; uint32_t offset; };
    std::map<std::string, std::vector<Address>> available;
    for (size_t b = 0; b < f.blocks.size(); ++b) for (size_t k = 0; k < f.blocks[b].instructions.size(); ++k) {
        auto& i = f.blocks[b].instructions[k];
        if (i.opcode != "element_addr" || i.operands.size() != 3) continue;
        auto stride = number(i.operands[2]);
        // Native scales already share their index through direct memory operands.
        // Materializing a common pointer would add work and register pressure.
        if (!stride || !*stride || *stride == 1 || *stride == 2 || *stride == 4) continue;
        auto index = i.operands[1]; uint32_t offset = 0;
        for (unsigned depth = 0; depth < 16; ++depth) {
            auto d = definitions.find(index); if (d == definitions.end()) break;
            const auto& inner = d->second.value;
            if (inner.type.kind != Type::Kind::Value || (inner.type.name != "int32" && inner.type.name != "uint32")) break;
            if (inner.opcode == "cast<int32>" || inner.opcode == "cast<uint32>") { index = inner.operands[0]; continue; }
            if (inner.operands.size() != 2 || !number(inner.operands[1])) break;
            auto n = *number(inner.operands[1]);
            if (inner.opcode == "binary.+" || inner.opcode == "add") offset += n;
            else if (inner.opcode == "binary.-" || inner.opcode == "sub") offset -= n;
            else break;
            index = inner.operands[0];
        }
        auto key = i.operands[0] + ":" + index + ":" + std::to_string(*stride);
        auto& entries = available[key];
        auto previous = std::find_if(entries.begin(), entries.end(), [&](const Address& a) {
            return a.type == i.type && (a.block == b ? a.instruction < k : cfg.dominators[b].count(a.block));
        });
        if (previous != entries.end()) {
            i.opcode = "field_addr"; i.operands = {previous->result, std::to_string((offset - previous->offset) * *stride)};
        } else entries.push_back({b, k, i.result, i.type, offset});
    }
}
#include "PrivateMemory.inc"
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
    if (op == "phi" || op == "neg" || op == "bit_not" || op == "pow" || op == "sqrt" || op == "add" || op == "sub" || op == "field_addr" || op == "element_addr" || op == "section_addr") return true;
    if (op.find("binary.") == 0) {
        auto s = op.substr(7); return s == "+" || s == "-" || s == "*" || s == "&" || s == "|" || s == "^" || s == "<<" || s == ">>";
    }
    return typedInteger(op) && (op.find("cast<") == 0 || op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0);
}
bool irReassociateWrappingReductions(IRFunction& f) {
    std::map<std::string, size_t> uses;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        for (const auto& v : irValueUses(i)) ++uses[v];
    bool changed = false;
    auto addition = [](const IRInstruction& i) {
        return (i.opcode == "add" || i.opcode == "binary.+") && i.operands.size() == 2 &&
            i.type.kind == Type::Kind::Value && (i.type.name == "int32" || i.type.name == "uint32");
    };
    for (auto& b : f.blocks) for (size_t k = 1; k < b.instructions.size(); ++k) {
        auto& outer = b.instructions[k]; auto& inner = b.instructions[k-1];
        if (!addition(outer) || !addition(inner) || inner.type != outer.type ||
            outer.operands[1] != inner.result || uses[inner.result] != 1) continue;
        auto phi = std::find_if(b.instructions.begin(), b.instructions.begin() + k-1, [&](const IRInstruction& i) {
            return i.result == outer.operands[0] && i.opcode == "phi" && i.type == outer.type;
        });
        if (phi == b.instructions.begin() + k-1) continue;
        bool backedge = false;
        for (const auto& input : phi->operands) {
            auto [v, label] = irPhiInput(input);
            backedge |= v == outer.result && label == b.label;
        }
        if (!backedge) continue;
        auto x = inner.operands[0], y = inner.operands[1], acc = outer.operands[0];
        inner.operands = {acc, x}; outer.operands = {inner.result, y};
        // Move only a nontrapping addition, never its loads. Expose two ordered
        // memory-source operations when x's existing load has exactly one use.
        auto load = std::find_if(phi + 1, b.instructions.begin() + k-1, [&](const IRInstruction& i) {
            return i.result == x && i.opcode == "load" && i.type == inner.type && uses[x] == 1;
        });
        if (load != b.instructions.begin() + k-1) {
            size_t position = size_t(load - b.instructions.begin()) + 1;
            bool safe = true;
            for (size_t n = position; n + 1 < k; ++n)
                safe &= irPure(b.instructions[n]) || b.instructions[n].opcode == "load";
            if (safe) {
                auto partial = inner;
                b.instructions.erase(b.instructions.begin() + k-1);
                b.instructions.insert(b.instructions.begin() + position, std::move(partial));
            }
        }
        changed = true;
    }
    // Reuse an already evaluated neighbor index as the latch update. This
    // preserves modular arithmetic and read order and exposes an in-place
    // advance between the two loads, instead of a displacement on the second.
    for (auto& b : f.blocks) for (size_t k = 1; k < b.instructions.size(); ++k) {
        const auto early = b.instructions[k];
        if (!addition(early) || !number(early.operands[1])) continue;
        auto late = std::find_if(b.instructions.begin() + k + 1, b.instructions.end(), [&](const IRInstruction& i) {
            return addition(i) && i.type == early.type && i.operands == early.operands;
        });
        if (late == b.instructions.end()) continue;
        auto first = std::find_if(b.instructions.begin(), b.instructions.begin() + k, [&](const IRInstruction& i) {
            return i.opcode == "element_addr" && i.operands.size() == 3 && i.operands[1] == early.operands[0] &&
                (i.operands[2] == "1" || i.operands[2] == "2" || i.operands[2] == "4");
        });
        if (first == b.instructions.begin() + k) continue;
        auto second = std::find_if(b.instructions.begin() + k + 1, late, [&](const IRInstruction& i) {
            return i.opcode == "element_addr" && i.operands.size() == 3 && i.operands[1] == early.result &&
                i.operands[0] == first->operands[0] && i.operands[2] == first->operands[2];
        });
        if (second == late) continue;
        bool deadOld = true;
        for (const auto& block : f.blocks) for (size_t n = 0; n < block.instructions.size(); ++n) {
            const auto& i = block.instructions[n];
            if (&block == &b && (n <= k || &i == &*late)) continue;
            for (const auto& v : irValueUses(i)) if (v == early.operands[0]) deadOld = false;
        }
        if (!deadOld) continue;
        auto old = late->result;
        b.instructions.erase(late);
        rewrite(f, Replacements{{old, early.result}});
        changed = true;
    }
    return changed;
}
bool irScheduleLoopRecurrences(IRFunction& f) {
    IRControlFlow cfg(f);
    std::map<std::string,std::pair<size_t,IRInstruction>> defs;
    for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions)
        if (!i.result.empty()) defs[i.result] = {b,i};
    size_t serial = 0;
    auto fresh = [&]() { std::string name; do { name = "%schedule" + std::to_string(serial++); } while (defs.count(name)); return name; };
    for (size_t h = 1; h < f.blocks.size(); ++h) {
        if (!cfg.successors[h].count(h) || cfg.predecessors[h].size() != 2) continue;
        size_t pre = h;
        for (auto p : cfg.predecessors[h]) if (p != h && cfg.successors[p] == std::set<size_t>{h}) pre = p;
        if (pre == h) continue;
        const auto original = f.blocks[h].instructions;
        for (const auto& iv : original) {
            if (iv.opcode != "phi" || iv.operands.size() != 2 || iv.type.kind != Type::Kind::Value ||
                (iv.type.name != "int32" && iv.type.name != "uint32")) continue;
            std::string initial, update;
            for (const auto& input : iv.operands) { auto [v,p] = irPhiInput(input); (p == f.blocks[h].label ? update : initial) = v; }
            if (!number(initial) || !defs.count(update) || defs.at(update).first != h) continue;
            const auto& inc = defs.at(update).second;
            if ((inc.opcode != "add" && inc.opcode != "binary.+") || inc.operands.size() != 2 ||
                inc.operands[0] != iv.result || !number(inc.operands[1]) || !*number(inc.operands[1])) continue;
            auto invariant = [&](const std::string& value) {
                auto d = defs.find(value);
                return d == defs.end() ? value.empty() || value[0] != '%' ||
                    std::any_of(f.parameters.begin(),f.parameters.end(),[&](const auto& p) { return p.first == value; }) :
                    cfg.dominators[pre].count(d->second.first) != 0;
            };
            for (const auto& expression : original) {
                bool pointer = expression.opcode == "element_addr" && expression.operands.size() == 3 && expression.type.kind == Type::Kind::Pointer;
                bool sum = (expression.opcode == "binary.+" || expression.opcode == "add") && expression.operands.size() == 2 && expression.type == iv.type;
                if (expression.result == update) continue;
                uint32_t offset = 0, stride = 0; std::string base;
                if (pointer) {
                    if (!number(expression.operands[2])) continue;
                    stride = *number(expression.operands[2]);
                    if (!stride || stride == 1 || stride == 2 || stride == 4) continue;
                    auto index = expression.operands[1];
                    for (unsigned depth = 0; index != iv.result && depth < 8 && defs.count(index); ++depth) {
                        const auto& i = defs.at(index).second;
                        if ((i.opcode != "add" && i.opcode != "binary.+") || i.type != iv.type || i.operands.size() != 2 || !number(i.operands[1])) break;
                        offset += *number(i.operands[1]); index = i.operands[0];
                    }
                    if (index != iv.result) continue;
                    base = expression.operands[0];
                } else if (sum) {
                    if (expression.operands[0] == iv.result) base = expression.operands[1];
                    else if (expression.operands[1] == iv.result) base = expression.operands[0];
                    else continue;
                    if (number(base)) continue;
                    // Sole data use of i; keep the old latch as an independent
                    // exact-trip counter, which counted selection can eliminate.
                    bool safe = true, bounded = false;
                    for (const auto& b : f.blocks) for (const auto& use : b.instructions) for (const auto& v : irValueUses(use))
                        if (v == iv.result || v == update) {
                            if (use.result == expression.result || use.result == iv.result || use.result == update) continue;
                            if (use.opcode == "compare.<<"+iv.type.name+">" && use.operands[0] == update && number(use.operands[1]) &&
                                *number(use.operands[1]) > *number(initial) &&
                                uint64_t(*number(use.operands[1])) + *number(inc.operands[1]) - 1 <=
                                    (iv.type.name == "int32" ? uint64_t(INT32_MAX) : uint64_t(UINT32_MAX))) bounded = true;
                            else safe = false;
                        }
                    if (!safe || !bounded || initial != "0") continue;
                    stride = 1;
                } else continue;
                if (!invariant(base)) continue;
                auto first = fresh(), phi = fresh(), following = fresh();
                auto start = expression; start.result = first;
                if (pointer) start.operands = {base,std::to_string(*number(initial)+offset),std::to_string(stride)};
                else start.operands = {base,initial};
                IRInstruction carry{phi,"phi",expression.type,{"["+first+", "+f.blocks[pre].label+"]","["+following+", "+f.blocks[h].label+"]"},expression.location};
                IRInstruction advance{following,pointer ? "field_addr" : "binary.+",expression.type,
                    {phi,std::to_string(*number(inc.operands[1])*stride)},expression.location};
                auto& preCode = f.blocks[pre].instructions; preCode.insert(preCode.end()-1,std::move(start));
                auto& code = f.blocks[h].instructions;
                code.erase(std::remove_if(code.begin(),code.end(),[&](const IRInstruction& i) { return i.result == expression.result; }),code.end());
                code.insert(code.begin(),std::move(carry));
                // Before the latch's CMP/truth/branch, after all ordered reads.
                auto position = code.size() >= 3 ? code.end()-3 : code.end()-1;
                code.insert(position,std::move(advance));
                rewrite(f,Replacements{{expression.result,phi}});
                for (unsigned n = 0; n < 4; ++n) { bool changed = simplify(f); changed = eliminateDead(f) || changed; if (!changed) break; }
                hoist(f); // Nontrapping invariant pointer setup may leave outer loops too.
                return true; // Rebuild proofs/liveness before any further trial.
            }
        }
    }
    return false;
}
bool irCountdownConditionalLoops(IRFunction& f) {
    IRControlFlow cfg(f); bool changed = false;
    for (size_t h = 1; h + 3 < f.blocks.size(); ++h) {
        auto& head = f.blocks[h]; auto& call = f.blocks[h+1]; auto& latch = f.blocks[h+2];
        const auto& pre = f.blocks[h-1];
        if (cfg.predecessors[h] != std::set<size_t>{h-1,h+2} || cfg.predecessors[h+1] != std::set<size_t>{h} ||
            cfg.predecessors[h+2] != std::set<size_t>{h,h+1} || cfg.successors[h-1] != std::set<size_t>{h} ||
            call.instructions.size() != 2 || call.instructions[0].opcode != "call" ||
            !call.instructions[0].callArguments.empty() || !call.instructions[0].result.empty() ||
            latch.instructions.size() != 4) continue;
        auto& inc = latch.instructions[0]; auto& cmp = latch.instructions[1];
        auto& truth = latch.instructions[2]; const auto& branch = latch.instructions[3];
        if ((inc.opcode != "add" && inc.opcode != "binary.+") || inc.operands.size() != 2 || inc.operands[1] != "1" ||
            inc.type.kind != Type::Kind::Value || (inc.type.name != "int32" && inc.type.name != "uint32") ||
            cmp.opcode != "compare.<<" + inc.type.name + ">" || cmp.operands.size() != 2 || cmp.operands[0] != inc.result ||
            !number(cmp.operands[1]) || truth.opcode != "truth<int32>" || truth.operands != std::vector<std::string>{cmp.result} ||
            branch.opcode != "br_if" || branch.operands != std::vector<std::string>{truth.result,head.label,f.blocks[h+3].label}) continue;
        auto n = *number(cmp.operands[1]);
        if (!n || (inc.type.name == "int32" && n > INT32_MAX)) continue;
        auto phi = std::find_if(head.instructions.begin(),head.instructions.end(),[&](const IRInstruction& i) { return i.result == inc.operands[0]; });
        if (phi == head.instructions.end() || phi->opcode != "phi" || phi->type != inc.type || phi->operands.size() != 2 ||
            std::count_if(head.instructions.begin(),head.instructions.end(),[](const IRInstruction& i) { return i.opcode == "phi"; }) != 1) continue;
        bool zero = false, back = false;
        for (const auto& input : phi->operands) {
            auto [v,p] = irPhiInput(input); zero |= v == "0" && p == pre.label; back |= v == inc.result && p == latch.label;
        }
        if (!zero || !back) continue;
        auto code = head.instructions; bool safe = true, dataUse = false;
        for (auto& i : code) {
            if (i.opcode == "phi" || i.opcode == "br_if") continue;
            if (!irPure(i)) safe = false;
            for (size_t operand = 0; operand < i.operands.size(); ++operand) if (i.operands[operand] == phi->result) {
                dataUse = true;
                bool equality = i.opcode == "compare.==<"+inc.type.name+">" || i.opcode == "compare.!=<"+inc.type.name+">";
                if (equality && i.operands.size() == 2 && number(i.operands[1-operand]) && *number(i.operands[1-operand]) < n) {
                    i.operands[1-operand] = std::to_string(n-*number(i.operands[1-operand]));
                } else if (i.opcode == "binary.&" && operand == 0 && i.operands.size() == 2 && number(i.operands[1])) {
                    auto mask = *number(i.operands[1]);
                    if (!mask || mask == UINT32_MAX || ((mask+1)&mask)) { safe = false; continue; }
                    size_t allConsumers = 0;
                    for (const auto& block : f.blocks) for (const auto& use : block.instructions)
                        for (const auto& value : irValueUses(use)) allConsumers += value == i.result;
                    size_t consumers = 0;
                    for (auto& use : code) for (size_t o = 0; o < use.operands.size(); ++o) if (use.operands[o] == i.result) {
                        ++consumers;
                        if ((use.opcode == "truth<"+inc.type.name+">" || use.opcode == "logical_not<"+inc.type.name+">") && use.operands.size() == 1) {
                            use.opcode = std::string(use.opcode.find("truth<") == 0 ? "compare.!=<" : "compare.==<") + inc.type.name + ">";
                            use.operands = {i.result,std::to_string(n&mask)};
                        } else if ((use.opcode == "compare.==<"+inc.type.name+">" || use.opcode == "compare.!=<"+inc.type.name+">") &&
                                   use.operands.size() == 2 && use.operands[1-o] == "0") use.operands[1-o] = std::to_string(n&mask);
                        else safe = false;
                    }
                    if (consumers != 1 || allConsumers != 1) safe = false;
                } else safe = false;
            }
        }
        // Every original index and exit-value use must be accounted for. No
        // data traversal, argument, nested induction or observed final i moves.
        for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions) {
            if ((b == h && i.opcode != "phi") || &i == &inc || &i == &*phi) continue;
            for (const auto& v : irValueUses(i)) if (v == phi->result || (v == inc.result && &i != &cmp)) safe = false;
        }
        if (!safe || !dataUse) continue;
        for (auto& i : code) if (i.result == phi->result) for (auto& input : i.operands) {
            auto [v,p] = irPhiInput(input); if (p == pre.label) input = "[" + std::to_string(n) + ", " + p + "]";
        }
        head.instructions = std::move(code);
        inc.opcode = "binary.-"; cmp.opcode = "compare.!=<" + inc.type.name + ">"; cmp.operands[1] = "0";
        changed = true;
    }
    return changed;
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
IRIntegerRanges::Range IRIntegerRanges::get(const std::string& value) const {
    if (auto n = number(value)) return {*n, *n};
    auto found = values.find(value);
    return found == values.end() ? Range{0, UINT32_MAX} : found->second;
}
IRIntegerRanges::IRIntegerRanges(const IRFunction& f) {
    auto typeRange = [](const Type& type) -> Range {
        if (type.kind != Type::Kind::Value) return {0, UINT32_MAX};
        if (type.name == "bool") return {0, 1};
        if (type.name == "char" || type.name == "uint8") return {0, 255};
        if (type.name == "uint16") return {0, 65535};
        return {0, UINT32_MAX};
    };
    std::map<std::string, std::pair<size_t, const IRInstruction*>> definitions;
    for (const auto& p : f.parameters) values[p.first] = typeRange(p.second);
    for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions) {
        if (i.result.empty()) continue;
        values[i.result] = i.opcode == "alloca" ? Range{0, UINT32_MAX} : typeRange(i.type);
        definitions[i.result] = {b, &i};
    }
    IRControlFlow cfg(f);
    // A positive induction step is safe only if every backedge execution passes
    // a signed upper-bound test that prevents wrapping. Do not infer ranges by
    // assuming an initially positive, unconstrained phi stays positive forever.
    for (size_t h = 0; h < f.blocks.size(); ++h) for (const auto& phi : f.blocks[h].instructions) {
        if (phi.opcode != "phi" || (phi.type.name != "uint32" && phi.type.name != "int32") ||
            phi.operands.size() != 2 || !cfg.successors[h].count(h)) continue;
        std::string initial, updated;
        for (const auto& input : phi.operands) {
            auto [v, pred] = irPhiInput(input); (pred == f.blocks[h].label ? updated : initial) = v;
        }
        auto start = number(initial); auto d = definitions.find(updated);
        if (!start || d == definitions.end() || d->second.first != h) continue;
        const auto& increment = *d->second.second;
        if ((increment.opcode != "add" && increment.opcode != "binary.+") || increment.operands.size() != 2 || increment.operands[0] != phi.result) continue;
        auto step = number(increment.operands[1]); if (!step || !*step) continue;
        const auto& branch = f.blocks[h].instructions.back();
        if (branch.opcode != "br_if" || branch.operands[1] != f.blocks[h].label) continue;
        auto condition = branch.operands[0];
        for (unsigned depth = 0; depth < 16; ++depth) {
            auto found = definitions.find(condition); if (found == definitions.end() || found->second.first != h) break;
            const auto& test = *found->second.second;
            if (test.opcode.find("truth<") == 0) { condition = test.operands[0]; continue; }
            if (test.opcode != "compare.<<" + phi.type.name + ">" || test.operands[0] != updated) break;
            auto bound = number(test.operands[1]);
            uint64_t limit = phi.type.name == "int32" ? uint64_t(INT32_MAX) : uint64_t(UINT32_MAX);
            if (bound && *bound && *start < *bound && uint64_t(*bound - 1) + *step <= limit)
                values[phi.result] = {*start, *bound - 1};
            break;
        }
    }
    for (size_t h = 0; h < f.blocks.size(); ++h) for (const auto& phi : f.blocks[h].instructions) {
        if (phi.opcode != "phi" || phi.type.name != "int32" || phi.operands.size() != 2) continue;
        std::string initial, updated; size_t latch = SIZE_MAX;
        for (const auto& op : phi.operands) {
            auto [v, p] = irPhiInput(op); auto pred = cfg.indices.at(p);
            if (cfg.dominators[pred].count(h)) { updated = v; latch = pred; } else initial = v;
        }
        auto start = number(initial); auto d = definitions.find(updated);
        if (!start || *start > INT32_MAX || latch == SIZE_MAX || d == definitions.end() || d->second.first != latch) continue;
        const auto& increment = *d->second.second;
        if ((increment.opcode != "binary.+" && increment.opcode != "add") || increment.operands.size() != 2 || increment.operands[0] != phi.result) continue;
        auto step = number(increment.operands[1]); if (!step || !*step || *step > INT32_MAX) continue;
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            const auto& branch = f.blocks[b].instructions.back();
            if (branch.opcode != "br_if" || !cfg.dominators[b].count(h)) continue;
            auto yes = cfg.indices.at(branch.operands[1]);
            if (cfg.predecessors[yes].size() != 1 || !cfg.dominators[latch].count(yes)) continue;
            auto condition = branch.operands[0];
            for (unsigned depth = 0; depth < 16; ++depth) {
                auto c = definitions.find(condition); if (c == definitions.end()) break;
                const auto& test = *c->second.second;
                if (test.opcode.find("truth<") == 0 && test.operands.size() == 1) { condition = test.operands[0]; continue; }
                if ((test.opcode != "compare.<<int32>" && test.opcode != "compare.<=<int32>") ||
                    test.operands.size() != 2 || test.operands[0] != phi.result) break;
                auto bound = number(test.operands[1]);
                if (!bound || *bound > INT32_MAX || (!*bound && test.opcode == "compare.<<int32>")) break;
                uint64_t upper = uint64_t(*bound) - (test.opcode == "compare.<<int32>" ? 1 : 0) + *step;
                if (upper <= INT32_MAX) values[phi.result] = {std::min(*start, uint32_t(upper)), std::max(*start, uint32_t(upper))};
                break;
            }
        }
    }
    for (unsigned iteration = 0; iteration < 16; ++iteration) {
        bool changed = false;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            if (i.result.empty() || i.opcode == "alloca" || !integerType(i.type)) continue;
            Range range = typeRange(i.type);
            auto a = i.operands.empty() ? Range{0, UINT32_MAX} : get(i.operands[0]);
            auto z = i.operands.size() < 2 ? Range{0, UINT32_MAX} : get(i.operands[1]);
            const auto& op = i.opcode;
            if (op == "phi") {
                range = {UINT32_MAX, 0};
                for (const auto& input : i.operands) { auto r = get(irPhiInput(input).first); range.first = std::min(range.first, r.first); range.second = std::max(range.second, r.second); }
            } else if (op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0) range = {0, 1};
            else if (op.find("cast<") == 0 && typedInteger(op)) {
                if (canonical(a.first, i.type) == a.first && canonical(a.second, i.type) == a.second &&
                    ((i.type.name != "int8" && i.type.name != "int16") || a.second <= (i.type.name == "int8" ? 127u : 32767u))) range = a;
            } else if (op == "binary.&") range = {0, std::min(a.second, z.second)};
            else if ((op == "binary.+" || op == "add") && uint64_t(a.second) + z.second <= UINT32_MAX)
                range = {a.first + z.first, a.second + z.second};
            else if ((op == "binary.-" || op == "sub") && a.first >= z.second)
                range = {a.first - z.second, a.second - z.first};
            else if (op == "binary.*" && uint64_t(a.second) * z.second <= UINT32_MAX)
                range = {uint32_t(uint64_t(a.first) * z.first), uint32_t(uint64_t(a.second) * z.second)};
            else if (op == "binary.>>" && z.first == z.second && (i.type.name != "int32" || a.second <= INT32_MAX))
                range = z.first >= 32 ? Range{0, 0} : Range{a.first >> z.first, a.second >> z.first};
            else if (op == "binary.<<" && z.first == z.second) {
                if (z.first >= 32) range = {0, 0};
                else if ((uint64_t(a.second) << z.first) <= UINT32_MAX) range = {a.first << z.first, a.second << z.first};
            } else if ((op == "binary./" || op == "binary.%") && z.first &&
                (i.type.name != "int32" || (a.second <= INT32_MAX && z.second <= INT32_MAX)))
                range = op == "binary./" ? Range{a.first / z.second, a.second / z.first} : Range{0, std::min(a.second, z.second - 1)};
            // Narrow arithmetic wraps at its declared width.
            auto limit = typeRange(i.type);
            if (range.second > limit.second || (i.type.name == "int8" && range.second > 127) ||
                (i.type.name == "int16" && range.second > 32767)) range = limit;
            auto old = values.at(i.result);
            range = {std::max(old.first, range.first), std::min(old.second, range.second)};
            if (range.first <= range.second && range != old) { values[i.result] = range; changed = true; }
        }
        if (!changed) break;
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
                if ((i.opcode == "pow" || i.opcode == "sqrt") &&
                    (i.result.empty() || i.type.kind != Type::Kind::Value || i.type.name != "uint32" ||
                     i.operands.size() != (i.opcode == "pow" ? 2u : 1u)))
                    throw std::runtime_error("invalid unsigned math instruction");
                if (i.opcode == "asm_read") {
                    static const Names sources {"al","ah","ax","eax","bl","bh","bx","ebx","cl","ch","cx","ecx","si","di"};
                    if (i.operands.size() != 2 || !sources.count(i.operands[0]) || !wordType(i.type) || i.type.name == "bool" ||
                        !j || (f.blocks[k].instructions[j - 1].opcode != "asm" && f.blocks[k].instructions[j - 1].opcode != "asm_read"))
                        throw std::runtime_error("invalid assembly capture placement or type");
                    const auto& reg = i.operands[0];
                    unsigned bytes = reg.size() == 2 && (reg[1] == 'l' || reg[1] == 'h') ? 1 : reg.size() == 2 && reg[1] == 'x' ? 2 : 4;
                    unsigned storage = i.type.name == "int8" || i.type.name == "uint8" || i.type.name == "char" ? 1 :
                        i.type.name == "int16" || i.type.name == "uint16" ? 2 : 4;
                    if (i.operands[1] != std::to_string(bytes) || bytes > storage) throw std::runtime_error("invalid assembly capture width");
                }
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
                if (i.opcode.find("binary.") == 0 || i.opcode == "add" || i.opcode == "sub" || i.opcode == "neg" || i.opcode == "bit_not" || i.opcode == "pow" || i.opcode == "sqrt" || i.opcode == "ret")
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
            cleanCFG(f); extractAssemblyOutputs(f, next); splitAggregates(f, c, next); promote(f, next);
            for (unsigned iteration = 0; iteration < 16; ++iteration) {
                bool changed = combineInstructions(f);
                changed = simplify(f) || changed;
                changed = simplifyRanges(f) || changed;
                changed = dominateCSE(f) || changed;
                changed = localMemory(f) || changed;
                changed = deadStores(f) || changed;
                changed = eliminateDead(f) || changed;
                if (!changed) break;
            }
            shareAffineAddresses(f); loopPreheaders(f, next); reduceLoopAddresses(f, next); hoist(f);
            for (unsigned iteration = 0; iteration < 4; ++iteration) if (!simplify(f) && !eliminateDead(f)) break;
        }
        inlineSmall(c.ir, next);
        for (auto& f : c.ir.functions) {
            splitAggregates(f, c, next); promote(f, next);
            for (unsigned iteration = 0; iteration < 8; ++iteration) {
                bool changed = combineInstructions(f);
                changed = simplify(f) || changed;
                changed = simplifyRanges(f) || changed;
                changed = dominateCSE(f) || changed;
                changed = localMemory(f) || changed;
                changed = deadStores(f) || changed;
                changed = eliminateDead(f) || changed;
                if (!changed) break;
            }
            shareAffineAddresses(f); loopPreheaders(f, next); reduceLoopAddresses(f, next, false); hoist(f);
            sinkUpdates(f); rotateLoops(f, next); loopPreheaders(f, next);
            foldAffineSums(f, next); // Closed forms precede optional strength reduction.
            reduceLoopAddresses(f, next, true, true); hoistLoads(f, c);
            for (unsigned iteration = 0; iteration < 8; ++iteration) {
                bool changed = simplify(f);
                changed = eliminateDead(f) || changed;
                if (!changed) break;
            }
        }
        inlineDiamonds(c.ir, next);
        auto effects = summarizeMemory(c);
        for (auto& f : c.ir.functions) {
            for (unsigned round = 0; round < 8 && elidePrivateCopies(f, c, effects); ++round) {}
            for (unsigned round = 0; round < 4; ++round) {
                bool changed = cleanPrivateInitializers(f, c, effects, next);
                changed = forwardPrivateZeros(f, c, effects) || changed;
                changed = simplify(f) || changed;
                changed = eliminateDead(f) || changed;
                changed = removeFiniteEmptyLoops(f) || changed;
                if (!changed) break;
            }
        }
        for (auto& f : c.ir.functions) {
            foldAffineSums(f, next);
            for (unsigned round = 0; round < 8; ++round)
                if (!simplify(f) && !eliminateDead(f)) break;
            rematerializeIndices(f, next);
        }
    } catch (const std::exception& e) { c.errors.add({}, "optimization", e.what()); return false; }
    return verify(c);
}
}
