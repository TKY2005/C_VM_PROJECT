#include<Backend/AssemblyLowering.hpp>
#include<Backend/AssemblyPlan.hpp>
#include<IR/Float32.hpp>
#include<IR/Optimizer.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>
#include<cctype>
#include<set>
#include<sstream>
#include<stdexcept>

namespace tky {
namespace {
bool voidType(const Type& type) { return type.kind == Type::Kind::Value && type.name == "void"; }
bool floatType(const Type& type) { return type.kind == Type::Kind::Value && type.name == "float32"; }
std::string safeName(std::string text) {
    for (char& ch : text) if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
    return text;
}
std::string frameAddress(int32_t offset) {
    return "bp" + std::string(offset < 0 ? " - " : " + ") +
        std::to_string(offset < 0 ? -int64_t(offset) : offset);
}
std::string memoryAt(int32_t offset) { return "dword[" + frameAddress(offset) + "]"; }
struct Lowering {
    CompilerContext& c;
    std::ostringstream out;
    std::map<std::string, std::string> names;
    std::map<std::string, size_t> files;
    std::set<std::string> emitted;
    const FrameLayout* frame = nullptr;
    std::map<std::string, std::string> blocks;
    std::string prefix, lastFile;
    int lastLine = 0;
    size_t auxiliary = 0;
    std::map<std::pair<size_t, size_t>, size_t> occurrences;
    Token location;
    ScratchRegisters scratch;
    bool activeCounter = false;
    void beginOperation() {
        scratch.beginOperation();
        if (activeCounter) scratch.write("ecx");
    }
    std::map<std::string, FunctionAssemblyPlan> plans;
    FunctionAssemblyPlan* planning = nullptr;
    std::set<std::pair<size_t, size_t>> parameterStores;
    std::map<std::string, const IRInstruction*> definitions;
    std::map<std::string, const IRInstruction*> forwardedArguments, callStores;
    std::map<std::string, const IRInstruction*> forwardedBases;
    std::map<std::string, std::string> aggregateSources;
    std::set<std::pair<size_t, size_t>> selectedInstructions;
    struct Operand {
        enum class Kind { Immediate, Memory, Address, Register } kind;
        AssemblyText text;
        std::optional<Type> loadedType = {};
    };
    std::map<std::string, size_t> uses;
    std::set<const IRInstruction*> deadValues;
    std::set<std::string> registerResults;
    std::string cachedValue, nextCachedValue;
    struct Condition { std::string jump; std::optional<bool> unordered = {}; };
    std::set<std::string> flagResults, booleanValues;
    std::map<std::string, Condition> conditions;
    // Only the immediately preceding emitted IR operation may supply Z. This
    // never carries flag facts through effects, CFG edges, or opaque assembly.
    std::string zeroFlagValue;
    std::map<std::string, const IRInstruction*> complementedBitwise;
    // Selected only for a single, immediately following memory use. SSA inputs
    // remain snapshots: never replace a spilled load with a later variable read.
    struct Address { std::string base, index; uint32_t scale = 1, offset = 0; };
    std::map<std::string, Address> addresses;
    std::map<std::string, Operand> selectedValues;
    std::map<std::string, Operand> immediateValues;
    std::map<std::string, std::string> allocatedRegisters;
    std::map<std::string, std::string> coalescedSlots;
    std::optional<IRIntegerRanges> integerRanges;
    size_t blockCount = 0;
    std::vector<size_t> allocationWeights;
    std::optional<IRLiveness> allocationLiveness;
    bool recolorPlan = false;
    std::set<std::string> compilerControlled;
    struct ConditionalCall { size_t callBlock, join; const IRInstruction* call; bool whenTrue; };
    std::map<size_t, ConditionalCall> conditionalCalls;
    std::set<size_t> foldedCallBlocks;
    struct PhiCopy { std::string destination, source; Type type; Token location; };
    struct PhiEdge { std::string label, target; std::vector<PhiCopy> copies; };
    std::map<std::pair<size_t, std::string>, PhiEdge> phiEdges;

    explicit Lowering(CompilerContext& context) : c(context) {}
    [[noreturn]] void fail(const std::string& message) const { throw std::runtime_error(message); }
    void line(const AssemblyText& text) {
        if (planning) planning->body.push_back({text, false});
        else out << "    " << text.literal() << '\n';
    }
    // Explicit register effects at selection sites. This helper never reads
    // assembly text: unknown/memory operands retain the ordinary barrier.
    void registerOperation(const std::string& machine, const AssemblyText& destination,
                           const AssemblyText& source = AssemblyText{}, bool readsDestination = true,
                           bool flags = true, const std::string& sourceStorage = {}) {
        auto d = destination.frameReferences().empty() ? ScratchRegisters::root(destination.literal()) : std::nullopt;
        auto s = source.frameReferences().empty() ? ScratchRegisters::root(source.literal()) : std::nullopt;
        auto literal = source.frameReferences().empty() ? source.literal() : std::string{};
        bool immediate = !literal.empty() && literal.find_first_not_of("0123456789-") == std::string::npos;
        line(machine + " " + destination + (literal.empty() && source.frameReferences().empty() ? AssemblyText{} : ", " + source));
        static const std::set<std::string> pure {"mov", "movsx", "add", "sub", "inc", "dec", "mul", "and", "or", "xor", "nand", "nor", "not", "shl", "shr"};
        bool spill = sourceStorage.find("$slot:") == 0;
        if (planning && pure.count(machine) && d && (s || immediate || literal.empty() || spill) &&
            (source.frameReferences().empty() || spill)) {
            AssemblyLine::Effects e; e.writes.insert(*d); e.writesFlags = flags;
            if (readsDestination) e.reads.insert(*d);
            if (s) e.reads.insert(*s);
            planning->body.back().effects = std::move(e);
            if (spill) planning->body.back().operation = AssemblyLine::RegisterOperation{machine, sourceStorage, destination, source};
        }
    }
    void label(const std::string& text, bool boundary = true) {
        if (planning) planning->body.push_back({text, true, {}, boundary});
        else out << '.' << text << '\n';
    }
    std::string copyStorage(const std::string& name) const {
        if (countdownValues.count(name)) return "$reg:ecx";
        if (auto reg = allocatedRegisters.find(name); reg != allocatedRegisters.end()) return "$reg:" + reg->second;
        if (name == cachedValue) return "$reg:eax";
        if (selectedValues.count(name) || immediateValues.count(name)) return {};
        auto found = definitions.find(name);
        if (found != definitions.end() && found->second->opcode != "alloca" && found->second->opcode != "materialize" &&
            found->second->opcode != "phi" && supported(found->second->type)) {
            auto slot = coalescedSlots.find(name);
            if (slot == coalescedSlots.end()) return "$slot:" + name;
        }
        return {};
    }
    void scalarCopy(const AssemblyText& destination, const AssemblyText& source,
                    const std::string& destinationStorage, const std::string& sourceStorage) {
        line("mov " + destination + ", " + source);
        if (planning && c.optimization == OptimizationLevel::O1 && !destinationStorage.empty() && !sourceStorage.empty())
            planning->body.back().copy = AssemblyLine::Copy{destinationStorage, sourceStorage, destination, source};
    }
    AssemblyText objectAddress(const std::string& name) const { return AssemblyText::address(name); }
    AssemblyText objectMemory(const std::string& name) const {
        auto reg = allocatedRegisters.find(name);
        if (reg != allocatedRegisters.end()) return reg->second;
        auto slot = coalescedSlots.find(name);
        if (slot != coalescedSlots.end()) return "dword[" + objectAddress(slot->second) + "]";
        return "dword[" + objectAddress(name) + "]";
    }
    bool parameterObject(const std::string& name) const {
        return std::any_of(frame->parameters.begin(), frame->parameters.end(),
            [&](const FrameArgument& p) { return p.localCopy == name; });
    }
    void accumulator() { scratch.write("eax"); }
    std::string named(const std::string& name) const {
        auto found = names.find(name);
        if (found == names.end()) fail("unknown IR symbol '" + name + "'");
        return found->second;
    }
    bool supported(const Type& type) const { return c.numeric(type) || type.kind == Type::Kind::Pointer || bool(c.signature(type)); }
    bool preservesWorkingRegisters(const IRInstruction& call) const {
        return call.opcode == "call" && std::any_of(c.ir.functions.begin(), c.ir.functions.end(), [&](const IRFunction& callee) {
            return callee.name == call.operands[0] && callee.mode == FunctionMode::Normal;
        });
    }
    void findCompilerControlledFunctions() {
        for (const auto& f : c.ir.functions) {
            bool safe = f.mode == FunctionMode::Normal;
            for (const auto& b : f.blocks) for (const auto& i : b.instructions)
                if (i.opcode == "asm" || i.opcode == "asm_exit" || i.opcode == "call_raw") safe = false;
            if (safe) compilerControlled.insert(f.name);
        }
        // A greatest fixed point admits ordinary recursion but rejects any
        // transitive route to opaque code, including unresolved/indirect calls.
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& f : c.ir.functions) if (compilerControlled.count(f.name)) {
                bool safe = true;
                for (const auto& b : f.blocks) for (const auto& i : b.instructions)
                    if (i.opcode == "call" && (i.operands.empty() || !compilerControlled.count(i.operands[0]))) safe = false;
                if (!safe) { compilerControlled.erase(f.name); changed = true; }
            }
        }
    }
    bool aggregate(const Type& type) const { return !voidType(type) && !supported(type); }
    bool supportedText(const std::string& text) const {
        Type type; type.name = text;
        if (c.numeric(type) || (!text.empty() && text.back() == '*')) return true;
        auto found = c.types.find(text);
        return found != c.types.end() && bool(found->second.signature);
    }
    void requireWord(const Type& type) const {
        if (!supported(type)) fail("assembly lowering does not yet support type '" + type.str() + "'");
    }
    unsigned width(const Type& type) const {
        if (type.kind != Type::Kind::Value) return 4;
        if (type.name == "int8" || type.name == "uint8" || type.name == "char" || type.name == "bool") return 1;
        if (type.name == "int16" || type.name == "uint16") return 2;
        return 4;
    }
    AssemblyText sizedMemory(const Type& type, const AssemblyText& address) const {
        return std::string(width(type) == 1 ? "byte" : width(type) == 2 ? "word" : "dword") + "[" + address + "]";
    }
    void normalize(const Type& type, const std::string& reg = "eax") {
        if (type.kind != Type::Kind::Value) return;
        if (type.name == "bool") { line("cmp " + reg + ", 0"); boolean("jne", reg); return; }
        const auto bytes = width(type);
        if (bytes == 4) return;
        if (c.optimization == OptimizationLevel::O1 && reg.size() == 3 && reg[0] == 'e' &&
            reg[2] == 'x' && reg[1] >= 'a' && reg[1] <= 'f') {
            auto lane = std::string(1, reg[1]) + (bytes == 1 ? "l" : "x");
            bool sign = type.name == "int8" || type.name == "int16";
            // MOV/MOVSX read the narrow alias before replacing the full register.
            // Partial register writes alone would leave stale upper bits.
            registerOperation(sign ? "movsx" : "mov", reg, lane, false, false);
            return;
        }
        line("and " + reg + ", " + std::to_string(bytes == 1 ? 255 : 65535));
        if (type.name == "int8" || type.name == "int16") {
            const auto sign = std::to_string(bytes == 1 ? 128 : 32768);
            line("xor " + reg + ", " + sign); line("sub " + reg + ", " + sign);
        }
    }
    std::string block(const std::string& name) const {
        auto found = blocks.find(name);
        if (found == blocks.end()) fail("unknown IR block '" + name + "'");
        return found->second;
    }
    std::string temporaryLabel() { return prefix + "_A" + std::to_string(auxiliary++); }
    void marker(const Token& token) {
        if (token.row <= 0 || token.sourceFile.empty()) return;
        if (lastFile == token.sourceFile && lastLine == token.row) return;
        auto file = files.emplace(token.sourceFile, files.size()).first->second;
        auto key = std::make_pair(file, size_t(token.row));
        label(prefix + "_S" + std::to_string(file) + "_L" + std::to_string(token.row) + "_" +
              std::to_string(occurrences[key]++), false);
        lastFile = token.sourceFile; lastLine = token.row;
    }
    // Local alloca names denote addresses; other local SSA names denote spilled values.
    Operand select(const std::string& name) const {
        if (name.empty()) fail("empty IR operand");
        if (countdownValues.count(name)) return {Operand::Kind::Register,"ecx"};
        if (auto reg = allocatedRegisters.find(name); reg != allocatedRegisters.end()) return {Operand::Kind::Register, reg->second};
        if (name == cachedValue) return {Operand::Kind::Register, "eax"};
        if (auto found = selectedValues.find(name); found != selectedValues.end()) return found->second;
        if (auto found = immediateValues.find(name); found != immediateValues.end()) return found->second;
        if (name[0] == '@') return {Operand::Kind::Address, named(name)};
        if (name[0] == '%') {
            if (const auto* s = frame->findSlot(name)) {
                if (s->kind == FrameSlotKind::Local || s->kind == FrameSlotKind::ParameterCopy || s->kind == FrameSlotKind::Parameter)
                    return {Operand::Kind::Address, name};
                if (aggregate(s->type)) return {Operand::Kind::Address, name};
                requireWord(s->type); return {Operand::Kind::Memory, objectMemory(name)};
            }
            // Finalized frames omit unmaterialized SSA results. Their types and
            // identities still come from IR when the pass is run again.
            if (auto found = definitions.find(name); found != definitions.end()) {
                const auto& ins = *found->second;
                if (ins.opcode == "alloca" || aggregate(ins.type)) return {Operand::Kind::Address, name};
                requireWord(ins.type); return {Operand::Kind::Memory, objectMemory(name)};
            }
            for (const auto& argument : frame->parameters) if (argument.name == name) {
                requireWord(argument.type); return {Operand::Kind::Memory, memoryAt(argument.offset)};
            }
            fail("unknown IR value '" + name + "'");
        }
        // Decimal floating literals remain readable in IR. Assembly receives only
        // their binary32 bits, never host decimal syntax or assembler expressions.
        if (name.find('.') != std::string::npos)
            return {Operand::Kind::Immediate, std::to_string(float32Bits(name))};
        // Accept only integer literals, never assembler expressions from arbitrary IR text.
        size_t used = 0;
        try {
            const auto number = std::stoll(name, &used, 10);
            if (used != name.size() || number < INT32_MIN || number > int64_t(UINT32_MAX))
                fail("unsupported integer literal '" + name + "'");
            return {Operand::Kind::Immediate, std::to_string(uint32_t(number))};
        } catch (const std::invalid_argument&) { fail("unsupported IR operand '" + name + "'"); }
        catch (const std::out_of_range&) { fail("integer literal exceeds 32 bits"); }
    }
    void objectPointer(const std::string& name, const std::string& reg) {
        scratch.write(reg); line("mov " + reg + ", bp");
        line(std::string(parameterObject(name) ? "add " : "sub ") + reg + ", " + AssemblyText::distance(name));
    }
    void value(const std::string& name, const std::string& reg) {
        scratch.write(reg);
        auto source = select(name);
        if (source.kind == Operand::Kind::Register && source.text.literal() == reg) return;
        if (source.loadedType) {
            const auto& type = *source.loadedType;
            bool sign = type.kind == Type::Kind::Value && (type.name == "int8" || type.name == "int16");
            line(std::string(sign ? "movsx " : "mov ") + reg + ", " + source.text);
            if (type.kind == Type::Kind::Value && type.name == "bool") normalize(type, reg);
            return;
        }
        if (source.kind != Operand::Kind::Address) {
            if (c.optimization == OptimizationLevel::O1 && source.kind == Operand::Kind::Immediate && source.text.literal() == "0")
                registerOperation("xor", reg, reg);
            else if (source.kind == Operand::Kind::Immediate) registerOperation("mov", reg, source.text, false, false);
            else scalarCopy(reg, source.text, "$reg:" + reg, copyStorage(name));
            return;
        }
        if (name[0] == '@') { line("la " + reg + ", " + source.text); return; }
        objectPointer(name, reg);
    }
    struct ObjectRange { std::string root; uint64_t offset, remaining; };
    std::optional<ObjectRange> objectRange(const std::string& name, size_t depth = 0) const {
        if (depth > definitions.size()) return {}; // Defensive against malformed pointer cycles.
        auto found = definitions.find(name);
        if (found == definitions.end()) return {};
        const auto& i = *found->second;
        if (i.opcode == "alloca" || aggregate(i.type)) return ObjectRange{name, 0, c.sizeOf(i.type, i.location)};
        if (i.opcode == "materialize" && i.type.element)
            return ObjectRange{name + "$object", 0, c.sizeOf(*i.type.element, i.location)};
        if ((i.opcode != "field_addr" && i.opcode != "element_addr") || i.operands.size() < 2) return {};
        auto base = objectRange(i.operands[0], depth + 1);
        auto literal = [](const std::string& text) -> std::optional<uint32_t> {
            if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) return {};
            try { auto value = std::stoull(text); if (value <= UINT32_MAX) return uint32_t(value); }
            catch (const std::exception&) {}
            return {};
        };
        auto index = literal(i.operands[1]);
        if (!base || !index) return {};
        uint64_t offset = *index;
        if (i.opcode == "element_addr") {
            if (i.operands.size() != 3) return {};
            auto scale = literal(i.operands[2]); if (!scale) return {};
            offset *= *scale;
        }
        if (offset > base->remaining) return {};
        base->offset += offset; base->remaining -= offset; return base;
    }
    bool privateRange(const std::string& name, uint32_t size) const {
        auto range = objectRange(name); return range && size <= range->remaining;
    }
    std::string generatedCounter(bool needsPayload = false) {
        bool payloadAvailable = !needsPayload;
        for (size_t i = 0; needsPayload && i < 6; ++i)
            if (ScratchRegisters::order[i] != "ecx" && scratch.available(ScratchRegisters::order[i])) payloadAvailable = true;
        if (c.optimization == OptimizationLevel::O1 && frame->mode == FunctionMode::Normal && scratch.available("ecx") && payloadAvailable) {
            scratch.write("ecx"); return "ecx";
        }
        return {};
    }
    void generatedLoopEnd(const std::string& count, const std::string& target) {
        if (c.optimization == OptimizationLevel::O1 && count == "ecx") line("loop " + target);
        else { line("dec " + count); line("jne " + target); }
    }
    // Only widen accesses to compiler-owned objects, never unknown/device memory.
    // Unaligned word accesses are supported by the VM; copying equal-width words
    // preserves its big-endian representation, with exact-width tails.
    void copyMemory(const std::string& destination, const std::string& source, uint32_t size, bool wide = false) {
        if (!size) return;
        if (wide && c.optimization == OptimizationLevel::O1) {
            auto count = size > 8 ? generatedCounter(true) : std::string{};
            auto payload = scratch.acquire(ScratchClass::Index);
            auto transfer = [&](uint32_t bytes, uint32_t offset) {
                auto kind = bytes == 4 ? "dword" : bytes == 2 ? "word" : "byte";
                auto lane = bytes == 4 ? payload : bytes == 2 ? payload.substr(1) : std::string(1, payload[1]) + "l";
                auto displacement = offset ? " + " + std::to_string(offset) : "";
                line("mov " + payload + ", " + kind + "[" + source + displacement + "]");
                line(std::string("mov ") + kind + "[" + destination + displacement + "], " + lane);
            };
            uint32_t tailOffset = 0;
            if (size <= 8) {
                for (; size - tailOffset >= 4; tailOffset += 4) transfer(4, tailOffset);
            } else {
                if (count.empty()) count = scratch.acquire();
                line("mov " + count + ", " + std::to_string(size / 4));
                auto loop = temporaryLabel(); label(loop); transfer(4, 0);
                line("add " + source + ", 4"); line("add " + destination + ", 4");
                generatedLoopEnd(count, loop); scratch.release(count);
            }
            auto remainder = size % 4;
            if (remainder >= 2) { transfer(2, tailOffset); tailOffset += 2; }
            if (remainder % 2) transfer(1, tailOffset);
            scratch.release(payload); return;
        }
        // Acquire the byte-capable register before the unrestricted counter so
        // that three persistent registers still leave enough scratch capacity.
        if (c.optimization == OptimizationLevel::O1) {
            auto count = generatedCounter(true);
            auto byte = scratch.acquire(ScratchClass::Index);
            if (count.empty()) count = scratch.acquire();
            line("mov " + count + ", " + std::to_string(size));
            auto loop = temporaryLabel(); label(loop);
            line("mov " + byte + ", byte[" + source + "]");
            line("mov byte[" + destination + "], " + std::string(1, byte[1]) + "l");
            line("inc " + source); line("inc " + destination); generatedLoopEnd(count, loop);
            scratch.release(count); scratch.release(byte); return;
        }
        auto count = scratch.acquire(), byte = scratch.acquire(ScratchClass::Index);
        line("mov " + count + ", " + std::to_string(size));
        auto loop = temporaryLabel(); label(loop);
        line("mov " + byte + ", byte[" + source + "]");
        line("mov byte[" + destination + "], " + std::string(1, byte[1]) + "l");
        line("inc " + source); line("inc " + destination); line("dec " + count); line("jne " + loop);
        scratch.release(count); scratch.release(byte);
    }
    void copyValue(const std::string& destination, const std::string& source, uint32_t size,
                   bool destinationObject = false, bool sourceObject = false) {
        auto dest = scratch.acquire(), src = scratch.acquire();
        if (destinationObject) objectPointer(destination, dest); else value(destination, dest);
        if (sourceObject) objectPointer(source, src); else value(source, src);
        copyMemory(dest, src, size, privateRange(destination, size) && privateRange(source, size));
        scratch.release(dest); scratch.release(src);
    }
    std::pair<std::string, std::string> phiInput(const std::string& input) const {
        auto trim = [](std::string text) {
            auto first = text.find_first_not_of(" \t"), last = text.find_last_not_of(" \t");
            return first == std::string::npos ? std::string{} : text.substr(first, last - first + 1);
        };
        if (input.size() < 5 || input.front() != '[' || input.back() != ']') fail("malformed phi incoming edge");
        auto comma = input.find(',');
        if (comma == std::string::npos || input.find(',', comma + 1) != std::string::npos) fail("malformed phi incoming edge");
        auto value = trim(input.substr(1, comma - 1)), predecessor = trim(input.substr(comma + 1, input.size() - comma - 2));
        if (value.empty() || predecessor.empty()) fail("empty phi value or predecessor");
        return {value, predecessor};
    }
    void preparePhi(const IRFunction& f) {
        phiEdges.clear();
        std::map<std::string, size_t> indices;
        std::map<std::string, std::set<size_t>> predecessors;
        for (size_t i = 0; i < f.blocks.size(); ++i)
            if (!indices.emplace(f.blocks[i].label, i).second) fail("duplicate IR block label");
        for (size_t i = 0; i < f.blocks.size(); ++i) {
            const auto& b = f.blocks[i];
            if (b.instructions.empty() || !b.terminated) fail("IR block has no terminator");
            const auto& term = b.instructions.back(); std::vector<std::string> targets;
            if (term.opcode == "br" && term.operands.size() == 1) targets = term.operands;
            else if (term.opcode == "br_if" && term.operands.size() == 3) targets = {term.operands[1], term.operands[2]};
            else if (term.opcode == "switch" && term.operands.size() >= 2 && term.operands.size() % 2 == 0) {
                targets.push_back(term.operands[1]);
                for (size_t t = 3; t < term.operands.size(); t += 2) targets.push_back(term.operands[t]);
            } else if (term.opcode != "ret" && term.opcode != "unreachable" && term.opcode != "asm_exit") fail("malformed IR terminator");
            for (const auto& target : targets) {
                if (!indices.count(target)) fail("unknown IR branch target '" + target + "'");
                predecessors[target].insert(i);
            }
        }
        for (const auto& b : f.blocks) {
            bool pastPhi = false;
            for (const auto& ins : b.instructions) {
                if (ins.opcode != "phi") { pastPhi = true; continue; }
                if (pastPhi || ins.result.empty()) fail("phi must have a result and appear at block entry");
                std::set<size_t> incoming;
                for (const auto& text : ins.operands) {
                    auto input = phiInput(text); auto pred = indices.find(input.second);
                    if (pred == indices.end() || !predecessors[b.label].count(pred->second) || !incoming.insert(pred->second).second)
                        fail("phi has an invalid or duplicate predecessor");
                    auto& edge = phiEdges[{pred->second, b.label}];
                    if (edge.label.empty()) { edge.label = temporaryLabel(); edge.target = b.label; }
                    edge.copies.push_back({ins.result, input.first, ins.type, ins.location});
                }
                if (incoming != predecessors[b.label]) fail("phi is missing a predecessor");
            }
        }
    }
    std::string branchTarget(size_t from, const std::string& to) const {
        auto edge = phiEdges.find({from, to}); return edge == phiEdges.end() ? block(to) : edge->second.label;
    }
    std::string storageIdentity(const std::string& value) const {
        auto found = allocatedRegisters.find(value);
        if (found != allocatedRegisters.end()) return "$reg:" + found->second;
        auto slot = coalescedSlots.find(value);
        return slot == coalescedSlots.end() ? value : slot->second;
    }
    void emitPhiCopies(const PhiEdge& edge) {
            auto pending = edge.copies;
            pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const PhiCopy& p) { return storageIdentity(p.source) == storageIdentity(p.destination); }), pending.end());
            auto move = [&](const PhiCopy& p) {
                beginOperation(); marker(p.location);
                if (aggregate(p.type)) copyValue(p.destination, p.source, c.sizeOf(p.type, p.location), true, true);
                else {
                    auto destination = allocatedRegisters.find(p.destination);
                    bool fromScratch = frame->phiScratch && p.source == *frame->phiScratch;
                    auto source = fromScratch ? Operand{Operand::Kind::Memory, objectMemory(p.source)} : select(p.source);
                    if (destination != allocatedRegisters.end()) {
                        if (fromScratch) line("mov " + destination->second + ", " + source.text);
                        else value(p.source, destination->second);
                    }
                    else if (c.optimization == OptimizationLevel::O1 && (source.kind == Operand::Kind::Register || source.kind == Operand::Kind::Immediate))
                        line("mov " + objectMemory(p.destination) + ", " + source.text);
                    else {
                        if (fromScratch) { accumulator(); line("mov eax, " + source.text); }
                        else value(p.source, "eax");
                        line("mov " + objectMemory(p.destination) + ", eax");
                    }
                }
            };
            while (!pending.empty()) {
                auto ready = std::find_if(pending.begin(), pending.end(), [&](const PhiCopy& p) {
                    return std::none_of(pending.begin(), pending.end(), [&](const PhiCopy& other) { return storageIdentity(other.source) == storageIdentity(p.destination); });
                });
                if (ready != pending.end()) { move(*ready); pending.erase(ready); continue; }
                if (!frame->phiScratch) fail("parallel phi copies require scratch storage");
                auto cycle = pending.front(); move({*frame->phiScratch, cycle.destination, cycle.type, cycle.location});
                for (auto& p : pending) if (storageIdentity(p.source) == storageIdentity(cycle.destination)) p.source = *frame->phiScratch;
            }
    }
    void emitPhiEdges() {
        for (const auto& [key, edge] : phiEdges) {
            (void)key; label(edge.label); emitPhiCopies(edge);
            line("jmp " + block(edge.target));
        }
    }
    void signedDivision(const std::string& left, const std::string& right, bool remainder) {
        bool positiveLeft = integerRanges && integerRanges->nonnegative(left);
        bool positiveRight = integerRanges && integerRanges->nonnegative(right);
        if (positiveLeft && positiveRight) {
            value(left, "eax"); auto divisor = select(right);
            if (divisor.kind == Operand::Kind::Immediate) {
                auto n = uint32_t(std::stoull(divisor.text.literal()));
                if (n && !(n & (n - 1))) {
                    if (remainder) line("and eax, " + std::to_string(n - 1));
                    else { unsigned shift = 0; for (; n > 1; n >>= 1) ++shift; if (shift) line("shr eax, " + std::to_string(shift)); }
                    return;
                }
            }
            auto source = read(right); line(std::string(remainder ? "rem" : "div") + " eax, " + source); return;
        }
        value(left, "eax"); auto divisor = scratch.acquire(), sign = scratch.acquire(); value(right, divisor);
        line("mov " + sign + ", eax");
        if (!remainder && !positiveRight) line("xor " + sign + ", " + divisor);
        auto leftReady = temporaryLabel(), rightReady = temporaryLabel(), done = temporaryLabel();
        if (!positiveLeft) { line("cmp eax, 0"); line("jge " + leftReady); line("not eax"); line("inc eax"); label(leftReady); }
        if (!positiveRight) {
            line("cmp " + divisor + ", 0"); line("jge " + rightReady);
            line("not " + divisor); line("inc " + divisor); label(rightReady);
        }
        line(std::string(remainder ? "rem" : "div") + " eax, " + divisor);
        if (!remainder || !positiveLeft) { line("cmp " + sign + ", 0"); line("jge " + done); line("not eax"); line("inc eax"); label(done); }
    }
    void arithmeticShift(const std::string& left, const std::string& right) {
        if (integerRanges && integerRanges->nonnegative(left)) {
            value(left, "eax"); auto count = read(right); line("shr eax, " + count); return;
        }
        value(left, "eax"); auto count = scratch.acquire(); value(right, count);
        auto positive = temporaryLabel(), done = temporaryLabel();
        line("cmp eax, 0"); line("jge " + positive);
        // ~((~x) >> n) fills vacated bits with ones, including the VM's n>=32 case.
        line("not eax"); line("shr eax, " + count); line("not eax"); line("jmp " + done);
        label(positive); line("shr eax, " + count); label(done);
    }
    void unsignedToFloat() {
        auto direct = temporaryLabel(), done = temporaryLabel();
        line("cmp eax, 0"); line("jge " + direct);
        // Round the high half with a sticky low bit, then double by incrementing
        // the binary32 exponent. Integer operations preserve sticky FP status.
        auto low = scratch.acquire(); line("mov " + low + ", eax"); line("and " + low + ", 1");
        line("shr eax, 1"); line("or eax, " + low); line("ctf eax"); line("add eax, 8388608"); line("jmp " + done);
        label(direct); line("ctf eax"); label(done);
    }
    void floatToUnsigned() {
        auto invalid = temporaryLabel(), high = temporaryLabel(), negative = temporaryLabel(), done = temporaryLabel();
        line("fcmp eax, 0"); line("jp " + invalid);
        line("fcmp eax, 1333788672"); line("jae " + invalid); // 2^32
        line("fcmp eax, 3212836864"); line("jbe " + invalid); // -1.0; (-1,0) truncates to zero.
        line("fcmp eax, 0"); line("jb " + negative);
        line("fcmp eax, 1325400064"); line("jae " + high); // 2^31
        line("cti eax"); line("jmp " + done);
        label(high); line("and eax, 8388607"); line("or eax, 8388608"); line("shl eax, 8"); line("jmp " + done);
        label(negative); line("mov eax, 0"); line("jmp " + done);
        label(invalid);
        auto trap = scratch.acquire(); line("mov " + trap + ", 2139095040"); line("cti " + trap);
        label(done);
    }
    // A read operand can stay in memory or be immediate. Only addresses need a register.
    AssemblyText read(const std::string& name) {
        auto source = select(name);
        if (source.kind != Operand::Kind::Address) return source.text;
        auto reg = scratch.acquire(); value(name, reg); return reg;
    }
    AssemblyText memory(const std::string& pointer, const Type& type) {
        if (auto found = addresses.find(pointer); found != addresses.end()) {
            const auto& plan = found->second;
            auto base = select(plan.base);
            AssemblyText text;
            if (!arrayBase.empty() && plan.base == arrayBase && !plan.index.empty() && !plan.offset)
                text = baseRegister;
            else if (base.kind == Operand::Kind::Address)
                text = plan.base[0] == '@' ? base.text : objectAddress(plan.base);
            else if (base.kind == Operand::Kind::Immediate) text = base.text;
            else if (base.kind == Operand::Kind::Register && (plan.index.empty() || base.text.literal() == "si" || base.text.literal() == "di")) text = base.text;
            else {
                auto reg = scratch.acquire(plan.index.empty() ? ScratchClass::Any : ScratchClass::Base);
                auto forwarded = forwardedBases.find(plan.base);
                if (forwarded == forwardedBases.end()) value(plan.base, reg);
                else line("mov " + reg + ", " + memory(forwarded->second->operands[0], forwarded->second->type));
                text = reg;
            }
            if (!plan.index.empty()) {
                auto source = select(plan.index);
                auto reg = c.optimization == OptimizationLevel::O1 && source.kind == Operand::Kind::Register && source.text.literal() != "si" && source.text.literal() != "di" ?
                    source.text.literal() : scratch.acquire(ScratchClass::Index);
                value(plan.index, reg);
                text += " + " + reg + " * " + std::to_string(plan.scale);
            }
            if (plan.offset) {
                int64_t offset = plan.offset <= INT32_MAX ? int64_t(plan.offset) : int64_t(plan.offset) - (int64_t(1) << 32);
                text += std::string(offset < 0 ? " - " : " + ") + std::to_string(offset < 0 ? -offset : offset);
            }
            return sizedMemory(type, text);
        }
        auto address = select(pointer);
        if (address.kind == Operand::Kind::Address) {
            if (pointer[0] == '@') return sizedMemory(type, address.text);
            return sizedMemory(type, objectAddress(pointer));
        }
        if (address.kind == Operand::Kind::Immediate) return sizedMemory(type, address.text);
        if (c.optimization == OptimizationLevel::O1 && address.kind == Operand::Kind::Register) return sizedMemory(type, address.text);
        auto reg = scratch.acquire(); value(pointer, reg); return sizedMemory(type, reg);
    }
    uint32_t canonical(uint32_t bits, const Type& type) const {
        if (type.kind != Type::Kind::Value) return bits;
        if (type.name == "bool") return bits != 0;
        if (width(type) == 4) return bits;
        const uint32_t mask = width(type) == 1 ? 255u : 65535u;
        bits &= mask;
        if ((type.name == "int8" || type.name == "int16") && (bits & ((mask + 1u) >> 1))) bits |= ~mask;
        return bits;
    }
    void compare(const std::string& left, const std::string& right, const std::string& machine = "cmp") {
        auto a = select(left), b = select(right);
        AssemblyText destination;
        if (a.kind == Operand::Kind::Memory || a.kind == Operand::Kind::Register) destination = a.text;
        else { value(left, "eax"); destination = "eax"; }
        AssemblyText source;
        if (b.kind == Operand::Kind::Address ||
            (a.kind == Operand::Kind::Memory && b.kind == Operand::Kind::Memory)) {
            auto reg = scratch.acquire(); value(right, reg); source = reg;
        } else source = b.text;
        line(machine + " " + destination + ", " + source);
    }
    void save(const IRInstruction& ins, bool normalized = false) {
        if (ins.result.empty()) fail("value-producing IR instruction has no result");
        requireWord(ins.type); if (!uses[ins.result]) return;
        if (!normalized) normalize(ins.type);
        if (registerResults.count(ins.result)) { nextCachedValue = ins.result; return; }
        scalarCopy(objectMemory(ins.result), "eax", copyStorage(ins.result), "$reg:eax");
    }
    void boolean(const std::string& jump, const std::string& reg = "eax", std::optional<bool> unordered = {}) {
        scratch.write(reg);
        auto yes = temporaryLabel(), end = temporaryLabel();
        if (unordered) {
            auto no = temporaryLabel();
            line("jp " + (*unordered ? yes : no)); line(jump + " " + yes); label(no);
        } else line(jump + " " + yes);
        // Both flag-consuming branches above have already executed.
        line(c.optimization == OptimizationLevel::O1 ? "xor " + reg + ", " + reg : "mov " + reg + ", 0"); line("jmp " + end);
        label(yes); line("mov " + reg + ", 1"); label(end);
    }
    bool canonicalBoolean(const std::string& name) const {
        return name == "0" || name == "1" || booleanValues.count(name);
    }
    Condition inverted(Condition condition) const {
        const std::map<std::string, std::string> inverse {
            {"je", "jne"}, {"jne", "je"}, {"jl", "jge"}, {"jge", "jl"}, {"jle", "jg"}, {"jg", "jle"},
            {"jb", "jae"}, {"jae", "jb"}, {"jbe", "ja"}, {"ja", "jbe"}};
        condition.jump = inverse.at(condition.jump);
        if (condition.unordered) condition.unordered = !*condition.unordered;
        return condition;
    }
    void conditionValue(const IRInstruction& ins, const Condition& condition) {
        if (flagResults.count(ins.result)) { conditions[ins.result] = condition; return; }
        boolean(condition.jump, "eax", condition.unordered); save(ins, true);
    }
    void truthValue(const IRInstruction& ins, const std::string& type, bool truth, const std::string& previousZero = {}) {
        if (!supportedText(type)) fail("unsupported truth operand type '" + type + "'");
        if (ins.operands.size() != 1) fail("truth conversion requires one operand");
        const auto& source = ins.operands[0];
        auto found = conditions.find(source);
        if (type != "float32" && found != conditions.end()) {
            conditionValue(ins, truth ? found->second : inverted(found->second)); return;
        }
        if (type != "float32" && canonicalBoolean(source) && !flagResults.count(ins.result)) {
            value(source, "eax"); if (!truth) line("xor eax, 1"); save(ins, true); return;
        }
        if (type == "float32" || source != previousZero)
            compare(source, "0", type == "float32" ? "fcmp" : "cmp");
        conditionValue(ins, {truth ? "jne" : "je", type == "float32" ? std::optional<bool>(truth) : std::nullopt});
    }
    void comparisonValue(const IRInstruction& ins, const std::string& previousZero) {
        const auto& op = ins.opcode;
        std::string comparison, type;
        for (const auto* candidate : {"==", "!=", "<=", ">=", "<", ">"}) {
            const std::string start = "compare." + std::string(candidate) + "<";
            if (op.find(start) == 0 && op.back() == '>') {
                comparison = candidate; type = op.substr(start.size(), op.size() - start.size() - 1); break;
            }
        }
        if (!supportedText(type)) fail("unsupported comparison type '" + type + "'");
        if (comparison.empty() || ins.operands.size() != 2) fail("unsupported comparison '" + op + "'");
        bool sign = type == "int32";
        const std::map<std::string, std::string> jumps {
            {"==", "je"}, {"!=", "jne"}, {"<", sign ? "jl" : "jb"}, {"<=", sign ? "jle" : "jbe"},
            {">", sign ? "jg" : "ja"}, {">=", sign ? "jge" : "jae"}};
        bool reuseZero = type != "float32" && (comparison == "==" || comparison == "!=") &&
            ((ins.operands[0] == previousZero && ins.operands[1] == "0") ||
             (ins.operands[1] == previousZero && ins.operands[0] == "0"));
        if (&ins == zeroGuard) {
            line("xor " + guardReg + ", " + guardReg);
            line("cmp " + guardReg + ", ecx");
        } else if (!reuseZero) compare(ins.operands[0], ins.operands[1], type == "float32" ? "fcmp" : "cmp");
        conditionValue(ins, {jumps.at(comparison), type == "float32" ? std::optional<bool>(comparison == "!=") : std::nullopt});
    }
    void recordZeroFlag(const IRInstruction& ins) {
        if (c.optimization == OptimizationLevel::O1 && !floatType(ins.type) && width(ins.type) == 4)
            zeroFlagValue = ins.result;
    }
    void integerOperation(const std::string& machine, const std::string& operation,
                          const AssemblyText& destination, const AssemblyText& source, const std::string& right) {
        if (c.optimization == OptimizationLevel::O1 && (operation == "+" || operation == "-") && right == "1")
            registerOperation(operation == "+" ? "inc" : "dec", destination);
        else registerOperation(machine, destination, source, true, true, copyStorage(right));
    }
    void integerALU(const IRInstruction& ins, const std::string& machine, const std::string& operation,
                    std::string left, std::string right) {
        bool commutative = operation == "+" || operation == "*" || operation == "&" || operation == "|" ||
            operation == "^" || operation == "nand" || operation == "nor";
        if (c.optimization == OptimizationLevel::O1 && commutative) {
            auto score = [&](const std::string& v) {
                // Only a legal in-place consumer can outrank cached EAX. A
                // narrow result uses the accumulator path; loading its other
                // operand first would destroy a cached RHS before reading it.
                if (width(ins.type) == 4 && storageIdentity(ins.result) == storageIdentity(v)) return 3;
                if (v == cachedValue) return 2;
                return 0;
            };
            // SSA operands have already been evaluated: this changes value
            // roles only, never execution order or floating-point arithmetic.
            if (score(right) > score(left)) std::swap(left, right);
        }
        bool inPlace = (allocatedRegisters.count(ins.result) || coalescedSlots.count(ins.result)) &&
            storageIdentity(ins.result) == storageIdentity(left);
        if (inPlace && width(ins.type) == 4 && operation != "/" && operation != "%") {
            auto source = select(right); auto destination = objectMemory(ins.result);
            if (source.kind == Operand::Kind::Address || (source.kind == Operand::Kind::Memory && !allocatedRegisters.count(ins.result))) {
                auto reg = scratch.acquire(); value(right, reg); source.text = reg;
            }
            integerOperation(machine, operation, destination, source.text, right);
        } else if (auto destination = allocatedRegisters.find(ins.result);
                   c.optimization == OptimizationLevel::O1 && destination != allocatedRegisters.end() && width(ins.type) == 4 &&
                   operation != "/" && operation != "%" &&
                   (storageIdentity(ins.result) != storageIdentity(right) || left == right)) {
            value(left, destination->second); auto source = read(right);
            integerOperation(machine, operation, destination->second, source, right);
        } else {
            value(left, "eax"); auto source = read(right);
            integerOperation(machine, operation, "eax", source, right); save(ins);
        }
        recordZeroFlag(ins);
    }
    bool fixedLoad(const IRInstruction& ins) const {
        if (ins.opcode != "load" || ins.result.empty() || ins.operands.size() != 1 || !supported(ins.type)) return false;
        auto object = definitions.find(ins.operands[0]);
        return object != definitions.end() && object->second->opcode == "alloca";
    }
    bool readOnly(const IRInstruction& ins) const {
        const auto& op = ins.opcode;
        if (op == "alloca") return true;
        if (op == "load") return fixedLoad(ins);
        if (!supported(ins.type)) return false;
        // Keep FP status changes and potentially trapping conversions in source
        // order. They are not part of the integer call-forwarding window.
        if (floatType(ins.type) || op.find("<float32>") != std::string::npos) return false;
        if (op == "neg" || op == "bit_not" || op == "pow" || op == "sqrt" || op == "add" || op == "sub" || op == "field_addr" ||
            op == "element_addr" || op == "section_addr") return true;
        if (op.find("binary.") == 0) {
            const auto operation = op.substr(7);
            return operation == "+" || operation == "-" || operation == "*" || operation == "&" ||
                operation == "|" || operation == "^" || operation == "<<" || operation == ">>";
        }
        return op.find("cast<") == 0 || op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0;
    }
    void prepareCalls(const IRFunction& f) {
        forwardedArguments.clear(); callStores.clear();
        for (size_t bi = 0; bi < f.blocks.size(); ++bi) {
            const auto& instructions = f.blocks[bi].instructions;
            std::map<std::string, size_t> pending;
            for (size_t i = 0; i < instructions.size(); ++i) {
                const auto& ins = instructions[i];
                if (deadValues.count(&ins)) continue;
                if (ins.opcode == "call" || ins.opcode == "call_raw") {
                    for (const auto& arg : ins.callArguments) {
                        auto load = pending.find(arg.value);
                        if (load == pending.end()) continue;
                        const auto& original = instructions[load->second];
                        if (original.type != arg.type) continue;
                        forwardedArguments[arg.value] = &original;
                        selectedInstructions.insert({bi, load->second});
                    }
                    if (!ins.result.empty() && uses[ins.result] == 1 && supported(ins.type) && i + 1 < instructions.size()) {
                        const auto& store = instructions[i + 1];
                        if (store.opcode == "store" && store.operands.size() == 2 && store.operands[0] == ins.result && store.type == ins.type) {
                            callStores[ins.result] = &store;
                            selectedInstructions.insert({bi, i + 1});
                        }
                    }
                }
                // Call arguments are read before the call's effects. All other
                // effects stop a pending snapshot from moving to a later call.
                if (!readOnly(ins)) pending.clear();
                if (fixedLoad(ins) && uses[ins.result] == 1) pending[ins.result] = i;
            }
        }
    }
    // Only discard known, nontrapping value computations. Memory reads, calls,
    // stores, opaque assembly, FP status changes and checked conversions are roots.
    bool removable(const IRInstruction& ins) const {
        if (ins.result.empty() || !supported(ins.type)) return false;
        const auto& op = ins.opcode;
        if (op == "phi") return true; // Edge structure is validated by preparePhi.
        if (op == "field_addr") return ins.operands.size() == 2;
        if (op == "element_addr") return ins.operands.size() == 3;
        if (op == "section_addr") return ins.operands.size() == 1;
        if (floatType(ins.type)) return op == "neg" && ins.operands.size() == 1;
        if (op == "neg" || op == "bit_not" || op == "sqrt") return ins.operands.size() == 1;
        if (op == "pow") return ins.operands.size() == 2;
        if (op == "add" || op == "sub") return ins.operands.size() == 2;
        if (op.find("binary.") == 0 && ins.operands.size() == 2) {
            const auto operation = op.substr(7);
            return operation == "+" || operation == "-" || operation == "*" || operation == "&" ||
                operation == "|" || operation == "^" || operation == "<<" || operation == ">>";
        }
        if (op.find("cast<") == 0 && op.back() == '>' && ins.operands.size() == 1) {
            const auto type = op.substr(5, op.size() - 6);
            return type != "float32" && supportedText(type);
        }
        auto typedSuffix = [&](const std::string& prefix) {
            return op.find(prefix) == 0 && op.back() == '>' && op.size() > prefix.size() + 1 &&
                supportedText(op.substr(prefix.size(), op.size() - prefix.size() - 1));
        };
        if (op.find("compare.") == 0) {
            if (ins.operands.size() != 2) return false;
            for (const auto* comparison : {"==", "!=", "<=", ">=", "<", ">"})
                if (typedSuffix("compare." + std::string(comparison) + "<")) return true;
            return false;
        }
        return ins.operands.size() == 1 && (typedSuffix("truth<") || typedSuffix("logical_not<"));
    }
    void prepareLiveness(const IRFunction& f) {
        deadValues.clear();
        std::set<const IRInstruction*> live;
        std::vector<const IRInstruction*> pending;
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions)
            if (!removable(ins)) pending.push_back(&ins);
        while (!pending.empty()) {
            const auto* ins = pending.back(); pending.pop_back();
            if (!live.insert(ins).second) continue;
            auto use = [&](const std::string& value) {
                auto found = definitions.find(value);
                if (found != definitions.end()) pending.push_back(found->second);
            };
            for (const auto& operand : ins->operands) use(ins->opcode == "phi" ? phiInput(operand).first : operand);
            for (const auto& argument : ins->callArguments) use(argument.value);
        }
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions)
            if (!live.count(&ins)) deadValues.insert(&ins);
        // Phi structure was validated before liveness. Only live destinations
        // need edge copies; dead phi cycles do not keep one another alive.
        for (auto edge = phiEdges.begin(); edge != phiEdges.end();) {
            auto& copies = edge->second.copies;
            copies.erase(std::remove_if(copies.begin(), copies.end(), [&](const PhiCopy& copy) {
                return deadValues.count(definitions.at(copy.destination));
            }), copies.end());
            if (copies.empty()) edge = phiEdges.erase(edge); else ++edge;
        }
    }
    void prepareRegisters(const IRFunction& f) {
        registerResults.clear(); cachedValue.clear(); nextCachedValue.clear();
        for (size_t bi = 0; bi < f.blocks.size(); ++bi) {
            const IRInstruction* previous = nullptr;
            for (size_t ii = 0; ii < f.blocks[bi].instructions.size(); ++ii) {
                const auto& ins = f.blocks[bi].instructions[ii];
                if (deadValues.count(&ins) || immediateValues.count(ins.result)) continue;
                // A fused consumer executes here, not at its selected-away
                // binary producer. Keep the preceding value through that pure
                // producer only; never extend EAX across actual emitted work.
                if (c.optimization == OptimizationLevel::O1 && selectedInstructions.count({bi, ii})) continue;
                const auto& op = ins.opcode;
                // Each consumer reads its first value into EAX before selecting
                // other operands. Pointer/address and call consumers use separate
                // selection paths and remain barriers to this local cache.
                bool consumer = op == "store" || op == "ret" || op == "br_if" || op == "bit_not" || op == "neg" || op == "pow" || op == "sqrt" ||
                    op == "add" || op == "sub" || op.find("binary.") == 0 || op.find("cast<") == 0 ||
                    op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0;
                if (previous && consumer && !ins.operands.empty() && ins.operands[0] == previous->result &&
                    !previous->result.empty() && uses[previous->result] == 1 && supported(previous->type) &&
                    previous->opcode != "phi" && previous->opcode != "alloca" &&
                    !addresses.count(previous->result) && !selectedInstructions.count({bi, ii}) &&
                    (c.optimization == OptimizationLevel::O1 || (previous->location.sourceFile == ins.location.sourceFile && previous->location.row == ins.location.row)))
                    registerResults.insert(previous->result);
                if (previous && c.optimization == OptimizationLevel::O1 && !previous->result.empty() &&
                    uses[previous->result] == 1 && width(previous->type) == 4 && supported(previous->type) &&
                    previous->opcode != "phi" && previous->opcode != "alloca" && !addresses.count(previous->result)) {
                    const auto* binary = &ins;
                    if (auto fused = complementedBitwise.find(ins.result); fused != complementedBitwise.end()) binary = fused->second;
                    bool commutative = binary->opcode == "add" || binary->opcode == "binary.+" || binary->opcode == "binary.*" ||
                        binary->opcode == "binary.&" || binary->opcode == "binary.|" || binary->opcode == "binary.^";
                    if (commutative && !floatType(binary->type) && binary->operands.size() == 2 &&
                        (binary->operands[0] == previous->result || binary->operands[1] == previous->result))
                        registerResults.insert(previous->result);
                }
                if (previous && c.optimization == OptimizationLevel::O1 &&
                    (op == "call" || op == "call_raw") && ins.callArguments.size() == 1 &&
                    ins.callArguments[0].value == previous->result && uses[previous->result] == 1 &&
                    width(previous->type) == 4 && supported(previous->type) &&
                    previous->opcode != "phi" && previous->opcode != "alloca" && previous->opcode != "asm_read" &&
                    !addresses.count(previous->result) && !selectedInstructions.count({bi, ii - 1})) registerResults.insert(previous->result);
                previous = selectedInstructions.count({bi, ii}) || addresses.count(ins.result) ? nullptr : &ins;
            }
        }
    }
    std::vector<size_t> loopWeights(const IRFunction& f) const {
        IRControlFlow cfg(f); std::vector<size_t> weights(f.blocks.size(), 1);
        for (size_t tail = 0; tail < f.blocks.size(); ++tail) for (auto header : cfg.successors[tail]) {
            if (!cfg.dominators[tail].count(header)) continue;
            std::set<size_t> loop {header, tail}; std::vector<size_t> pending;
            if (tail != header) pending.push_back(tail);
            while (!pending.empty()) {
                auto b = pending.back(); pending.pop_back();
                for (auto p : cfg.predecessors[b]) if (loop.insert(p).second && p != header) pending.push_back(p);
            }
            for (auto b : loop) weights[b] = std::min(size_t(64), weights[b] * 8);
        }
        return weights;
    }
    void allocateRegisters(const IRFunction& f, size_t registerCount) {
        allocatedRegisters.clear();
        if (c.optimization != OptimizationLevel::O1 || f.mode != FunctionMode::Normal) return;
        if (!registerCount) return;
        // Operand selection can omit a definition and read its original memory
        // operand at its sole use. Such values have no register definition.
        std::set<std::string> elided;
        for (const auto& [b, i] : selectedInstructions)
            if (!f.blocks[b].instructions[i].result.empty()) elided.insert(f.blocks[b].instructions[i].result);
        if (loopPlan) for (size_t b = 1; b < f.blocks.size(); ++b) {
            const auto& code = f.blocks[b].instructions;
            if (code.size() < 4) continue;
            const auto& branch = code.back(); const auto& cmp = code[code.size()-3];
            if (branch.opcode != "br_if" || branch.operands[1] != f.blocks[b].label ||
                (cmp.opcode != "compare.<<int32>" && cmp.opcode != "compare.<<uint32>") ||
                cmp.operands.size() != 2 || !definitions.count(cmp.operands[0])) continue;
            const auto& inc = *definitions.at(cmp.operands[0]);
            if ((inc.opcode != "add" && inc.opcode != "binary.+") || inc.operands.size() != 2 ||
                !definitions.count(inc.operands[0]) || uses[inc.result] != 2) continue;
            const auto& iv = *definitions.at(inc.operands[0]);
            if (iv.opcode == "phi" && uses[iv.result] == 1 && iv.type == inc.type) {
                // Trial the counter without a persistent color. Coalesced
                // frame slots remain a valid fallback if counted selection
                // cannot prove the exact-trip plan below.
                elided.insert(iv.result); elided.insert(inc.result);
            }
        }
        if (loopPlan) for (const auto& b : f.blocks) for (size_t k = 1; k < b.instructions.size(); ++k) {
            const auto& load = b.instructions[k-1]; const auto& op = b.instructions[k];
            if (load.opcode != "load" || uses[load.result] != 1 || width(load.type) != 4 ||
                op.operands.size() != 2 || op.operands[1] != load.result || !definitions.count(op.operands[0]) ||
                definitions.at(op.operands[0])->opcode != "phi" || !integerALU(op)) continue;
            // Try leaving the RHS uncolored. It can fold into the ALU if
            // coalescing succeeds, otherwise normal materialization is legal.
            elided.insert(load.result);
        }
        auto& liveness = *allocationLiveness;
        const auto& weights = allocationWeights;
        std::map<std::string, size_t> scores;
        std::set<std::string> unsafeAcrossCall;
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            auto live = liveness.outgoing[b];
            for (auto it = f.blocks[b].instructions.rbegin(); it != f.blocks[b].instructions.rend(); ++it) {
                if (it->opcode == "call" || it->opcode == "call_raw" || it->opcode == "asm" || it->opcode == "asm_exit") {
                    // Normal direct callees preserve every working register but
                    // EAX. Raw, indirect and special-mode callees are opaque.
                    if (!preservesWorkingRegisters(*it))
                        for (const auto& v : live) if (v != it->result) unsafeAcrossCall.insert(v);
                }
                live.erase(it->result);
                if (!deadValues.count(&*it)) for (const auto& v : irValueUses(*it)) scores[v] += weights[b];
                if (it->opcode != "phi") for (const auto& v : irValueUses(*it)) live.insert(v);
            }
        }
        std::vector<std::pair<size_t, std::string>> candidates;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            if (i.result.empty() || i.opcode == "alloca" || !supported(i.type) || aggregate(i.type) ||
                floatType(i.type) || deadValues.count(&i) || flagResults.count(i.result) ||
                addresses.count(i.result) || immediateValues.count(i.result) ||
                registerResults.count(i.result) || unsafeAcrossCall.count(i.result) || elided.count(i.result)) continue;
            auto score = scores[i.result];
            if (score < (i.opcode == "asm_read" ? 1u : i.opcode == "phi" ? 2u : 3u)) continue;
            candidates.push_back({score + (i.opcode == "phi" ? 8 : 0), i.result});
        }
        for (const auto& p : f.parameters)
            if (supported(p.second) && !floatType(p.second) && scores[p.first] >= 3 && !unsafeAcrossCall.count(p.first))
                candidates.push_back({scores[p.first], p.first});
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<std::string> registers {"eex", "efx", "edx", "ebx"}; registers.resize(registerCount);
        // Integer SSA scalars already hold canonical 32-bit values. Widening to
        // int32/uint32 changes the IR type but not those bits. Color the whole
        // copy group together, checking every member's live range.
        std::map<std::string, std::string> roots;
        auto root = [&](std::string name) {
            while (roots.count(name)) name = roots.at(name);
            return name;
        };
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode.find("cast<") == 0 && i.opcode != "cast<float32>" && supported(i.type) &&
                !floatType(i.type) && width(i.type) == 4 && i.operands.size() == 1 &&
                definitions.count(i.operands[0]) && definitions.at(i.operands[0])->opcode != "alloca" &&
                !floatType(definitions.at(i.operands[0])->type) && !elided.count(i.operands[0]) &&
                !addresses.count(i.operands[0]) && !immediateValues.count(i.operands[0]) &&
                !unsafeAcrossCall.count(i.result) && !unsafeAcrossCall.count(i.operands[0])) roots[i.result] = root(i.operands[0]);
        std::map<std::string, std::set<std::string>> groups;
        for (const auto& [name, definition] : definitions) { (void)definition; groups[root(name)].insert(name); }
        auto available = [&](const std::string& value, const std::string& reg) {
            auto members = groups[root(value)]; members.insert(value);
            for (const auto& member : members) for (const auto& neighbor : liveness.interference[member]) {
                if (root(neighbor) == root(value)) continue;
                auto found = allocatedRegisters.find(neighbor);
                if (found != allocatedRegisters.end() && found->second == reg) return false;
            }
            return true;
        };
        auto color = [&](const std::string& value, const std::string& reg) {
            allocatedRegisters[value] = reg;
            for (const auto& member : groups[root(value)]) { allocatedRegisters[member] = reg; registerResults.erase(member); }
        };
        for (const auto& [score, name] : candidates) {
            (void)score;
            if (allocatedRegisters.count(name)) continue;
            auto choices = registers;
            bool capture = definitions.count(root(name)) && definitions.at(root(name))->opcode == "asm_read";
            if (!capture) for (const auto& [pointer, address] : addresses) {
                (void)pointer;
                if (address.base == name && !address.index.empty()) { choices.insert(choices.begin(), "si"); break; }
            }
            for (const auto& reg : choices) if (available(name, reg)) {
                color(name, reg); break;
            }
        }
        // A loop result may have just one (cold) use after its exit. Let
        // that phi inherit a live incoming color instead of creating a spill
        // and two out-of-line copies just to return the value.
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            if (i.opcode != "phi" || allocatedRegisters.count(i.result) || unsafeAcrossCall.count(i.result) ||
                deadValues.count(&i) || !supported(i.type) || floatType(i.type)) continue;
            for (const auto& input : i.operands) {
                auto source = phiInput(input).first;
                auto reg = allocatedRegisters.find(source);
                if (reg != allocatedRegisters.end() && definitions.count(source) &&
                    definitions.at(source)->type == i.type && available(i.result, reg->second)) {
                    color(i.result, reg->second); break;
                }
            }
        }
        // Revisit backedges once in the loop alternative: moving an induction
        // update can free the color that an earlier reduction needed.
        for (int round = 0; round < (loopPlan ? 2 : 1); ++round)
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            auto color = allocatedRegisters.find(i.result);
            if (i.opcode != "phi" || color == allocatedRegisters.end()) continue;
            for (const auto& input : i.operands) {
                if (round && phiInput(input).second != b.label) continue;
                auto name = phiInput(input).first; auto found = definitions.find(name);
                if (found == definitions.end() || found->second->opcode == "alloca" ||
                    found->second->type.str(false) != i.type.str(false) || flagResults.count(name) || addresses.count(name) ||
                    immediateValues.count(name) || unsafeAcrossCall.count(name) || elided.count(name) || !available(name, color->second)) continue;
                // Copy groups must remain one color when joining a phi.
                auto reg = color->second;
                // Prefer an existing inner-loop recurrence over a conflicting
                // outer copy. Recoloring its phi alone splits the hot backedge.
                if (found->second->opcode == "phi" && allocatedRegisters.count(name) &&
                    allocatedRegisters.at(name) != reg && scores[name] > scores[i.result]) continue;
                allocatedRegisters[name] = reg;
                for (const auto& member : groups[root(name)]) { allocatedRegisters[member] = reg; registerResults.erase(member); }
            }
        }
        if (recolorPlan) for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            if (i.operands.size() != 2 || width(i.type) != 4 || floatType(i.type) || deadValues.count(&i) ||
                unsafeAcrossCall.count(i.result) || flagResults.count(i.result) || addresses.count(i.result) ||
                immediateValues.count(i.result) || elided.count(i.result)) continue;
            bool commutative = i.opcode == "add" || i.opcode == "binary.+" || i.opcode == "binary.*" ||
                i.opcode == "binary.&" || i.opcode == "binary.|" || i.opcode == "binary.^";
            bool destructive = commutative || i.opcode == "sub" || i.opcode == "binary.-" ||
                i.opcode == "binary.<<" || i.opcode == "binary.>>";
            if (!destructive) continue;
            for (size_t operand = 0; operand < (commutative ? 2u : 1u); ++operand) {
                auto input = allocatedRegisters.find(i.operands[operand]);
                if (input == allocatedRegisters.end() || !available(i.result, input->second)) continue;
                // Interference proves the input dies here. This is a bounded
                // whole-group recolor, not an unpriced destructive overwrite.
                auto reg = input->second; color(i.result, reg); break;
            }
        }
    }
    void coalescePhiSlots(const IRFunction& f) {
        coalescedSlots.clear();
        if (c.optimization != OptimizationLevel::O1 || f.mode != FunctionMode::Normal) return;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "asm" || i.opcode == "asm_exit") return;
        auto& liveness = *allocationLiveness;
        for (const auto& b : f.blocks) for (const auto& phi : b.instructions) {
            if (phi.opcode != "phi" || !supported(phi.type) || aggregate(phi.type) || allocatedRegisters.count(phi.result)) continue;
            std::set<std::string> group {phi.result};
            for (const auto& input : phi.operands) {
                auto source = phiInput(input).first; auto found = definitions.find(source);
                if (found == definitions.end() || found->second->opcode == "alloca" || found->second->opcode == "phi" ||
                    found->second->type.str(false) != phi.type.str(false) || allocatedRegisters.count(source) ||
                    coalescedSlots.count(source) || addresses.count(source) || immediateValues.count(source) || flagResults.count(source)) continue;
                bool interferes = false;
                for (const auto& member : group) interferes = interferes || liveness.interference[member].count(source);
                if (!interferes) group.insert(source);
            }
            for (const auto& member : group) { coalescedSlots[member] = phi.result; registerResults.erase(member); }
        }
        for (auto edge = phiEdges.begin(); edge != phiEdges.end();) {
            auto& copies = edge->second.copies;
            copies.erase(std::remove_if(copies.begin(), copies.end(), [&](const PhiCopy& copy) {
                return storageIdentity(copy.source) == storageIdentity(copy.destination);
            }), copies.end());
            if (copies.empty()) edge = phiEdges.erase(edge); else ++edge;
        }
    }
    void prepareConditions(const IRFunction& f) {
        flagResults.clear(); booleanValues.clear(); conditions.clear();
        // Only a single-use value followed by a condition consumer in this block
        // may stay in flags. Every intervening executable operation is a barrier.
        // The condition table describes these selected chains, not global flags.
        auto producer = [](const IRInstruction& ins) {
            const auto& op = ins.opcode;
            return op.find("compare.") == 0 || op.find("truth<") == 0 || op.find("logical_not<") == 0 ||
                ((op == "load" || op.find("cast<") == 0) && ins.type.kind == Type::Kind::Value && ins.type.name == "bool");
        };
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions)
            if (!ins.result.empty() && ins.opcode != "alloca" && (producer(ins) ||
                (ins.type.kind == Type::Kind::Value && ins.type.name == "bool"))) booleanValues.insert(ins.result);
        for (const auto& b : f.blocks) {
            const IRInstruction* previous = nullptr;
            for (const auto& ins : b.instructions) {
                if (deadValues.count(&ins) || immediateValues.count(ins.result) || ins.opcode == "alloca") continue;
                const auto& op = ins.opcode;
                bool truth = (op.find("truth<") == 0 || op.find("logical_not<") == 0 ||
                    (op.find("cast<") == 0 && ins.type.kind == Type::Kind::Value && ins.type.name == "bool")) &&
                    op.find("<float32>") == std::string::npos;
                if (previous && producer(*previous) && uses[previous->result] == 1 && !ins.operands.empty() &&
                    ins.operands[0] == previous->result && (op == "br_if" || truth)) flagResults.insert(previous->result);
                previous = &ins;
            }
        }
    }
    void prepareOperands(const IRFunction& f) {
        // Address, call and bitwise selection all contribute to the same set.
        // Clearing it inside prepareCalls resurrected already folded indices.
        selectedInstructions.clear();
        forwardedBases.clear();
        uses.clear(); definitions.clear(); addresses.clear(); selectedValues.clear(); immediateValues.clear(); parameterStores.clear();
        aggregateSources.clear();
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions) {
            if (!ins.result.empty()) definitions[ins.result] = &ins;
        }
        prepareLiveness(f);
        // Literal integer casts already have a canonical immediate encoding. They
        // need no instruction or temporary and must not interrupt a value chain.
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions) {
            if (deadValues.count(&ins) || ins.opcode.find("cast<") != 0 || ins.operands.size() != 1 ||
                !supported(ins.type) || floatType(ins.type) || ins.opcode.back() != '>' || ins.opcode == "cast<float32>" ||
                !supportedText(ins.opcode.substr(5, ins.opcode.size() - 6))) continue;
            auto source = select(ins.operands[0]);
            if (source.kind == Operand::Kind::Immediate)
                immediateValues.emplace(ins.result, Operand{Operand::Kind::Immediate,
                    std::to_string(canonical(uint32_t(std::stoull(source.text.literal())), ins.type))});
        }
        for (const auto& b : f.blocks) for (const auto& ins : b.instructions) {
            if (deadValues.count(&ins)) continue;
            for (const auto& operand : ins.operands) ++uses[ins.opcode == "phi" ? phiInput(operand).first : operand];
            for (const auto& argument : ins.callArguments) ++uses[argument.value];
        }
        // The frontend expresses parameter bindings as entry alloca/store pairs.
        // Bind those objects to incoming payloads and consume only that entry prefix.
        size_t entry = 0;
        if (!f.blocks.empty()) while (entry < f.blocks[0].instructions.size() && f.blocks[0].instructions[entry].opcode == "alloca") ++entry;
        for (const auto& parameter : frame->parameters) if (!parameter.localCopy.empty()) {
            if (f.blocks.empty() || entry >= f.blocks[0].instructions.size()) fail("missing parameter initialization");
            const auto& ins = f.blocks[0].instructions[entry];
            if (ins.opcode != "store" || ins.type != parameter.type ||
                ins.operands != std::vector<std::string>{parameter.name, parameter.localCopy} || uses[parameter.name] != 1)
                fail("parameter binding requires a unique entry initialization");
            parameterStores.insert({0, entry++});
        }
        for (const auto& b : f.blocks) for (size_t i = 0; i + 1 < b.instructions.size(); ++i) {
            const auto& ins = b.instructions[i]; const auto& next = b.instructions[i + 1];
            if (deadValues.count(&ins) || deadValues.count(&next)) continue;
            if ((ins.opcode != "field_addr" && ins.opcode != "element_addr") || ins.operands.size() < 2 ||
                ins.result.empty() || uses[ins.result] != 1 || ins.type.kind != Type::Kind::Pointer) continue;
            if (!((next.opcode == "load" && next.operands.size() == 1 && next.operands[0] == ins.result) ||
                  (next.opcode == "store" && next.operands.size() == 2 && next.operands[1] == ins.result))) continue;
            if (c.optimization != OptimizationLevel::O1 && (ins.location.sourceFile != next.location.sourceFile || ins.location.row != next.location.row)) continue;
            Address plan; plan.base = ins.operands[0];
            if (ins.opcode == "element_addr") {
                if (ins.operands.size() != 3) continue;
                auto scale = select(ins.operands[2]);
                if (scale.kind != Operand::Kind::Immediate) continue;
                plan.scale = uint32_t(std::stoull(scale.text.literal()));
                if (plan.scale != 1 && plan.scale != 2 && plan.scale != 4) continue;
            }
            auto offset = select(ins.operands[1]);
            if (offset.kind == Operand::Kind::Immediate) plan.offset = uint32_t(std::stoull(offset.text.literal())) * plan.scale;
            else if (ins.opcode == "element_addr" && offset.kind == Operand::Kind::Memory) plan.index = ins.operands[1];
            else continue;
            addresses.emplace(ins.result, std::move(plan));
        }
        if (c.optimization == OptimizationLevel::O1) {
            std::map<std::string, std::pair<size_t, size_t>> positions;
            for (size_t b = 0; b < f.blocks.size(); ++b) for (size_t k = 0; k < f.blocks[b].instructions.size(); ++k)
                positions[f.blocks[b].instructions[k].result] = {b, k};
            // Fold SSA address trees into one native base/index/displacement.
            // Only remove single-use nodes; every memory read/write remains at
            // its original execution point, including device accesses.
            for (size_t bi = 0; bi < f.blocks.size(); ++bi) for (size_t ui = 0; ui < f.blocks[bi].instructions.size(); ++ui) {
                const auto& use = f.blocks[bi].instructions[ui];
                if (use.opcode != "load" && use.opcode != "store") continue;
                auto pointer = use.operands[use.opcode == "load" ? 0 : 1];
                Address plan; plan.base = pointer; std::vector<std::string> folded, indices; size_t cursor = ui;
                for (unsigned depth = 0; depth < 16; ++depth) {
                    auto found = definitions.find(plan.base);
                    if (found == definitions.end() || uses[plan.base] != 1) break;
                    auto position = positions.at(plan.base);
                    // Folding moves SSA operand uses to the memory instruction.
                    // Require a contiguous selection window so register/spill
                    // liveness cannot end an input's lifetime before that use.
                    if (position.first != bi || position.second + 1 != cursor) break;
                    const auto& ins = *found->second;
                    if (ins.opcode != "field_addr" && ins.opcode != "element_addr") break;
                    auto offset = select(ins.operands[1]); uint32_t scale = 1;
                    if (ins.opcode == "element_addr") {
                        auto s = select(ins.operands[2]); if (s.kind != Operand::Kind::Immediate) break;
                        scale = uint32_t(std::stoull(s.text.literal()));
                        if (scale != 1 && scale != 2 && scale != 4) break;
                    }
                    if (offset.kind == Operand::Kind::Immediate) plan.offset += uint32_t(std::stoull(offset.text.literal())) * scale;
                    else if (ins.opcode == "element_addr" && plan.index.empty()) { plan.index = ins.operands[1]; plan.scale = scale; }
                    else break;
                    folded.push_back(plan.base); plan.base = ins.operands[0]; cursor = position.second;
                }
                if (folded.empty()) continue;
                if (!plan.index.empty()) {
                    auto d = definitions.find(plan.index);
                    if (d != definitions.end() && uses[plan.index] == 1 && positions.at(plan.index).first == bi && positions.at(plan.index).second + 1 == cursor) {
                        const auto& ins = *d->second;
                        if (ins.type.kind == Type::Kind::Value && (ins.type.name == "int32" || ins.type.name == "uint32") && ins.operands.size() == 2 &&
                            (ins.opcode == "binary.+" || ins.opcode == "add" || ins.opcode == "binary.-" || ins.opcode == "sub")) {
                            auto constant = select(ins.operands[1]);
                            if (constant.kind == Operand::Kind::Immediate) {
                                auto n = uint32_t(std::stoull(constant.text.literal()));
                                if (ins.opcode == "binary.-" || ins.opcode == "sub") n = 0u - n;
                                plan.offset += n * plan.scale; indices.push_back(plan.index); plan.index = ins.operands[0];
                            }
                        }
                    }
                }
                addresses[pointer] = plan;
                for (const auto& name : folded) if (name != pointer) selectedInstructions.insert(positions.at(name));
                for (const auto& name : indices) selectedInstructions.insert(positions.at(name));
            }
        }
        prepareCalls(f);
        if (c.optimization == OptimizationLevel::O1) for (size_t bi = 0; bi < f.blocks.size(); ++bi) {
            const auto& instructions = f.blocks[bi].instructions;
            for (size_t ui = 0; ui < instructions.size(); ++ui) {
                const auto& use = instructions[ui];
                if (use.opcode != "load" && use.opcode != "store") continue;
                auto address = addresses.find(use.operands[use.opcode == "load" ? 0 : 1]);
                if (address == addresses.end()) continue;
                auto base = definitions.find(address->second.base);
                if (base == definitions.end() || base->second->opcode != "load" ||
                    base->second->type.kind != Type::Kind::Pointer || uses[base->first] != 1) continue;
                const auto& load = *base->second;
                if (load.operands[0][0] != '@' && !fixedLoad(load)) continue;
                for (size_t k = 0; k < ui; ++k) if (&instructions[k] == &load) {
                    bool safe = true;
                    for (size_t n = k + 1; n < ui; ++n) if (!irPure(instructions[n])) safe = false;
                    if (safe) { forwardedBases[base->first] = &load; selectedInstructions.insert({bi, k}); }
                }
            }
        }
        if (c.optimization == OptimizationLevel::O1) for (size_t b = 0; b < f.blocks.size(); ++b) {
            const auto& instructions = f.blocks[b].instructions;
            for (size_t k = 0; k + 1 < instructions.size(); ++k) {
                const auto& load = instructions[k]; const auto& store = instructions[k + 1];
                if (load.opcode != "load" || !aggregate(load.type) || uses[load.result] != 1 ||
                    store.opcode != "store" || store.type != load.type || store.operands[0] != load.result) continue;
                auto size = c.sizeOf(load.type, load.location);
                auto source = objectRange(load.operands[0]), destination = objectRange(store.operands[1]);
                if (!source || !destination || source->remaining < size || destination->remaining < size) continue;
                bool disjoint = source->root != destination->root || source->offset + size <= destination->offset ||
                    destination->offset + size <= source->offset;
                if (!disjoint && source->offset != destination->offset) continue;
                aggregateSources[load.result] = load.operands[0]; selectedInstructions.insert({b, k});
            }
        }
        prepareConditions(f);
        complementedBitwise.clear();
        if (c.optimization == OptimizationLevel::O1) for (size_t b = 0; b < f.blocks.size(); ++b) {
            const auto& instructions = f.blocks[b].instructions;
            for (size_t k = 0; k + 1 < instructions.size(); ++k) {
                const auto& binary = instructions[k]; const auto& complement = instructions[k + 1];
                if ((binary.opcode != "binary.&" && binary.opcode != "binary.|") || binary.operands.size() != 2 ||
                    binary.result.empty() || uses[binary.result] != 1 || deadValues.count(&binary) ||
                    complement.opcode != "bit_not" || complement.operands != std::vector<std::string>{binary.result} ||
                    complement.type != binary.type || binary.type.kind != Type::Kind::Value ||
                    (binary.type.name != "int32" && binary.type.name != "uint32") || deadValues.count(&complement) ||
                    selectedInstructions.count({b, k}) || selectedInstructions.count({b, k + 1})) continue;
                // Inputs move by exactly one pure operation, with no executable
                // instruction between their original use and the fused use.
                complementedBitwise[complement.result] = &binary;
                selectedInstructions.insert({b, k});
            }
        }
        prepareRegisters(f);
    }
    bool updateMemory(const IRBlock& b, size_t i) {
        if (i + 2 >= b.instructions.size()) return false;
        const auto& load = b.instructions[i]; const auto& update = b.instructions[i + 1];
        const auto& store = b.instructions[i + 2];
        if (load.opcode != "load" || load.operands.size() != 1 || load.result.empty() ||
            update.operands.size() != 2 || update.result.empty() || update.operands[0] != load.result || store.opcode != "store" ||
            store.operands.size() != 2 || store.operands[0] != update.result || store.operands[1] != load.operands[0] ||
            !c.integer(load.type) || load.type.name == "bool" || load.type != update.type || load.type != store.type) return false;
        std::string operation = update.opcode == "add" ? "+" : update.opcode == "sub" ? "-" :
            update.opcode.find("binary.") == 0 ? update.opcode.substr(7) : "";
        const std::map<std::string, std::string> machines {{"+", "add"}, {"-", "sub"}, {"*", "mul"},
            {"&", "and"}, {"|", "or"}, {"^", "xor"}, {"<<", "shl"}, {">>", "shr"}, {"/", "div"}, {"%", "rem"}};
        auto machine = machines.find(operation);
        if (machine == machines.end() || ((operation == "/" || operation == "%" || operation == ">>") && load.type.name == "int32"))
            return false;
        for (const auto* ins : {&update, &store})
            if (ins->location.row != load.location.row || ins->location.sourceFile != load.location.sourceFile) return false;
        zeroFlagValue.clear();
        marker(load.location);
        if (uses[load.result] > 1 || uses[update.result] > 1) accumulator();
        auto target = memory(load.operands[0], load.type);
        auto capture = [&](const IRInstruction& ins) {
            bool sign = ins.type.name == "int8" || ins.type.name == "int16";
            line(std::string(sign ? "movsx" : "mov") + " eax, " + target); save(ins, true);
        };
        if (uses[load.result] > 1) capture(load); // Postfix result is the value before the write.
        if ((operation == "+" || operation == "-") && update.operands[1] == "1")
            line(std::string(operation == "+" ? "inc " : "dec ") + target);
        else {
            auto source = select(update.operands[1]);
            if (source.kind != Operand::Kind::Immediate) {
                auto reg = scratch.acquire(); value(update.operands[1], reg); source.text = reg;
            }
            line(machine->second + " " + target + ", " + source.text);
        }
        if (uses[update.result] > 1) capture(update); // Prefix result survives later mutations/calls.
        return true;
    }
    static bool integerALU(const IRInstruction& op) {
        if (op.type.kind != Type::Kind::Value || (op.type.name != "int32" && op.type.name != "uint32")) return false;
        static const std::set<std::string> ops {"add","sub","binary.+","binary.-","binary.*","binary.&","binary.|","binary.^","binary.<<"};
        return ops.count(op.opcode);
    }
    bool directRight(const IRInstruction& op, const std::string& rhs) const {
        return op.operands.size() == 2 && op.operands[1] == rhs && op.operands[0] != rhs &&
            allocatedRegisters.count(op.result) && storageIdentity(op.result) == storageIdentity(op.operands[0]) &&
            integerALU(op);
    }
    // The in-place destination is distinct from EAX. A single-use RHS may
    // therefore stay in the accumulator without clobbering the left operand.
    void forwardRight(const IRFunction& f) {
        if (c.optimization != OptimizationLevel::O1) return;
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            const auto& code = f.blocks[b].instructions;
            for (size_t k = 1; k < code.size(); ++k) {
                const auto& prev = code[k-1]; const auto& v = prev.result;
                if (v.empty() || uses[v] != 1 || allocatedRegisters.count(v) || coalescedSlots.count(v) ||
                    selectedInstructions.count({b,k-1}) || selectedInstructions.count({b,k}) ||
                    immediateValues.count(v) || addresses.count(v) || !directRight(code[k], v)) continue;
                if (prev.opcode == "load" || prev.opcode == "call" || prev.opcode == "call_raw" ||
                    prev.opcode == "add" || prev.opcode == "sub" || prev.opcode.find("binary.") == 0 ||
                    prev.opcode == "neg" || prev.opcode == "bit_not" || prev.opcode.find("cast<") == 0)
                    registerResults.insert(v);
            }
        }
    }
    bool consumeLoad(const IRBlock& b, size_t bi, size_t i) {
        if (i + 1 >= b.instructions.size()) return false;
        const auto& load = b.instructions[i]; const auto& next = b.instructions[i + 1];
        if (deadValues.count(&next)) return false;
        if (load.opcode != "load" || load.operands.size() != 1 || load.result.empty() ||
            uses[load.result] != 1 || !supported(load.type) || width(load.type) != 4 || addresses.count(next.result) ||
            selectedInstructions.count({bi, i + 1})) return false;
        if (c.optimization == OptimizationLevel::O1 && directRight(next, load.result) &&
            !floatType(load.type) && !complementedBitwise.count(next.result)) {
            // No other operand needs scratch between address generation and
            // the read. The destination register is reserved for the plan.
            marker(load.location);
            auto source = memory(load.operands[0], load.type);
            auto reg = allocatedRegisters.extract(load.result);
            selectedValues.emplace(load.result, Operand{Operand::Kind::Memory, source});
            location = next.location; instruction(next, bi, i + 1);
            selectedValues.clear();
            if (reg) allocatedRegisters.insert(std::move(reg));
            return true;
        }
        if (load.location.row != next.location.row || load.location.sourceFile != next.location.sourceFile) return false;
        // select() reads a colored value from its register. Forwarding must not
        // swallow the instruction that initializes that register.
        if (allocatedRegisters.count(load.result)) return false;
        bool consumed = std::find(next.operands.begin(), next.operands.end(), load.result) != next.operands.end();
        for (const auto& arg : next.callArguments) consumed = consumed || arg.value == load.result;
        if (!consumed || addresses.count(load.operands[0])) return false;
        // Limit forwarding to register-free addresses. A dynamic address might be
        // clobbered while selecting the consumer's other operands.
        auto pointer = select(load.operands[0]);
        if (pointer.kind != Operand::Kind::Address && pointer.kind != Operand::Kind::Immediate) return false;
        marker(load.location);
        selectedValues.emplace(load.result, Operand{Operand::Kind::Memory, memory(load.operands[0], load.type)});
        location = next.location; instruction(next, bi, i + 1);
        selectedValues.clear(); return true;
    }
    void inlineAssembly(const std::vector<InlineAssemblyLine>& assembly, const std::string& region, bool markers) {
        for (const auto& entry : assembly) {
            location = entry.location;
            if (markers) marker(location);
            if (!entry.addressObject.empty()) {
                if (!planning) fail("file-scope assembly cannot reference automatic storage");
                objectPointer(entry.addressObject, entry.addressRegister); continue;
            }
            AssemblyText text;
            for (const auto& part : entry.parts) {
                if (!part.symbol.empty()) text += part.symbol[0] == '@' ? AssemblyText(named(part.symbol)) : objectAddress(part.symbol);
                else if (part.text.find("$label:") == 0) text += region + part.text.substr(7);
                else if (part.text == "$frame_bytes") text += AssemblyText::frameBytes();
                else text += part.text;
            }
            if (entry.label) label(text.literal()); else line(text);
        }
    }
    void instruction(const IRInstruction& ins, size_t bi, size_t ii) {
        const auto& op = ins.opcode;
        if (op == "alloca" || op == "phi") return; // Phi copies execute on incoming edges.
        auto previousZero = zeroFlagValue;
        zeroFlagValue.clear();
        marker(ins.location);
        auto operand = [&](size_t i) -> const std::string& {
            if (i >= ins.operands.size()) fail("missing operand for IR opcode '" + op + "'");
            return ins.operands[i];
        };
        if (op == "asm" || op == "asm_exit") {
            // Treat the region as a full register/memory barrier, including
            // implicit VM instruction and hand-written call clobbers.
            for (const auto& reg : ScratchRegisters::order) scratch.write(reg);
            const auto region = prefix + "_I" + std::to_string(auxiliary++) + "_";
            inlineAssembly(ins.assembly, region, true);
        } else if (op == "asm_read") {
            // Capture sources A/B/C/SI/DI cannot overlap persistent EEX/EFX/EDX.
            // A spill writes its dword slot directly, without a scratch clobber.
            if (!uses[ins.result]) return;
            bool sign = (ins.type.name == "int8" || ins.type.name == "int16") &&
                operand(1) == std::to_string(width(ins.type));
            line(std::string(sign ? "movsx " : "mov ") + objectMemory(ins.result) + ", " + operand(0));
        } else if (op == "load") {
            if (aggregate(ins.type)) { copyValue(ins.result, operand(0), c.sizeOf(ins.type, ins.location), true); return; }
            requireWord(ins.type);
            auto source = memory(operand(0), ins.type);
            bool signedNarrow = ins.type.kind == Type::Kind::Value && (ins.type.name == "int8" || ins.type.name == "int16");
            auto destination = allocatedRegisters.find(ins.result);
            if (c.optimization == OptimizationLevel::O1 && destination != allocatedRegisters.end() && ins.type.name != "bool") {
                scratch.write(destination->second);
                line(std::string(signedNarrow ? "movsx " : "mov ") + destination->second + ", " + source);
                return;
            }
            accumulator();
            line(std::string(signedNarrow ? "movsx" : "mov") + " eax, " + source);
            if (ins.type.name == "bool" && uses[ins.result]) {
                line("cmp eax, 0"); conditionValue(ins, {"jne"});
            } else save(ins, true);
        } else if (op == "store") {
            if (aggregate(ins.type)) {
                auto source = aggregateSources.find(operand(0));
                copyValue(operand(1), source == aggregateSources.end() ? operand(0) : source->second, c.sizeOf(ins.type, ins.location)); return;
            }
            requireWord(ins.type);
            auto source = select(operand(0));
            auto counted = countedLoops.find(bi);
            if (counted != countedLoops.end() && counted->second.constantStore == &ins) {
                accumulator();
                auto destination = memory(operand(1), ins.type);
                line("mov " + destination + ", eax");
            } else if (source.kind == Operand::Kind::Immediate) {
                auto bits = canonical(uint32_t(std::stoull(source.text.literal())), ins.type);
                if (width(ins.type) == 1) bits &= 255u;
                if (width(ins.type) == 2) bits &= 65535u;
                auto destination = memory(operand(1), ins.type);
                line("mov " + destination + ", " + std::to_string(bits));
            } else if (source.kind == Operand::Kind::Address && operand(0)[0] == '@' && width(ins.type) == 4) {
                auto destination = memory(operand(1), ins.type);
                line("la " + destination + ", " + source.text);
            } else if (c.optimization == OptimizationLevel::O1 && width(ins.type) == 4 && source.kind == Operand::Kind::Register) {
                // Keep a register-resident value in its register instead of
                // routing every store through EAX. Reserve cached EAX before
                // selecting a dynamic destination address.
                scratch.write(source.text.literal());
                auto destination = memory(operand(1), ins.type);
                line("mov " + destination + ", " + source.text);
            } else {
                value(operand(0), "eax");
                // Truncation is performed by the byte/word store; bool needs a full-width truth test.
                if (ins.type.name == "bool" && !canonicalBoolean(operand(0))) normalize(ins.type);
                auto destination = memory(operand(1), ins.type);
                line("mov " + destination + ", " + (width(ins.type) == 1 ? "al" : width(ins.type) == 2 ? "ax" : "eax"));
            }
        } else if (op == "ret") {
            if (aggregate(ins.type)) {
                if (!frame->result.bufferPointerOffset) fail("aggregate return lacks its hidden pointer");
                selectedValues["$return.pointer"] = {Operand::Kind::Memory, memoryAt(*frame->result.bufferPointerOffset)};
                copyValue("$return.pointer", operand(0), frame->result.size);
                accumulator(); line("mov eax, " + memoryAt(*frame->result.bufferPointerOffset));
                selectedValues.erase("$return.pointer"); line("jmp " + prefix + "_return"); return;
            }
            if (!ins.operands.empty()) {
                requireWord(ins.type); value(operand(0), "eax");
                if (ins.type.name != "bool" || !canonicalBoolean(operand(0))) normalize(ins.type);
            }
            if (c.optimization != OptimizationLevel::O1 || bi + 1 != blockCount || !phiEdges.empty()) line("jmp " + prefix + "_return");
        } else if (op == "br") {
            if (c.optimization == OptimizationLevel::O1) {
                auto edge = phiEdges.find({bi, operand(0)});
                if (edge != phiEdges.end()) {
                    emitPhiCopies(edge->second); phiEdges.erase(edge);
                }
            }
            auto target = branchTarget(bi, operand(0));
            auto next = prefix + "_B" + std::to_string(bi + 1);
            if (c.optimization != OptimizationLevel::O1 || target != next) line("jmp " + target);
        }
        else if (op == "br_if") {
            if (countedLoops.count(bi)) {
                line("loop " + block(operand(1)));
                return;
            }
            auto found = conditions.find(operand(0));
            Condition condition {"jne"};
            if (found == conditions.end()) { if (operand(0) != previousZero) compare(operand(0), "0"); }
            else condition = found->second;
            auto conditional = conditionalCalls.find(bi);
            if (conditional != conditionalCalls.end() && !condition.unordered) {
                const auto& selected = conditional->second;
                auto jump = selected.whenTrue ? condition.jump : inverted(condition).jump;
                const std::map<std::string, std::string> calls {
                    {"je", "cale"}, {"jne", "calne"}, {"jl", "cal"}, {"jle", "calle"}, {"jg", "calg"},
                    {"jge", "calge"}, {"jb", "calb"}, {"jae", "calae"}, {"ja", "cala"}, {"jbe", "calbe"}};
                marker(selected.call->location);
                line(calls.at(jump) + " " + named(selected.call->operands[0]));
                accumulator(); foldedCallBlocks.insert(selected.callBlock);
                return; // The join is the next emitted block, on either path.
            }
            const auto yes = branchTarget(bi, operand(1)), no = branchTarget(bi, operand(2));
            const auto next = prefix + "_B" + std::to_string(bi + 1);
            auto entering = phiEdges.find({bi, operand(1)});
            if (c.optimization == OptimizationLevel::O1 && !condition.unordered && entering != phiEdges.end() &&
                block(entering->second.target) == next) {
                line(inverted(condition).jump + " " + no);
                emitPhiCopies(entering->second); phiEdges.erase(entering);
                return;
            }
            if (c.optimization == OptimizationLevel::O1 && yes == next) {
                auto inverse = inverted(condition);
                if (inverse.unordered) line("jp " + (*inverse.unordered ? no : yes));
                line(inverse.jump + " " + no);
            } else {
                if (condition.unordered) line("jp " + (*condition.unordered ? yes : no));
                line(condition.jump + " " + yes);
                if (c.optimization != OptimizationLevel::O1 || no != next) line("jmp " + no);
            }
        } else if (op == "switch") {
            requireWord(ins.type); value(operand(0), "eax");
            if (ins.operands.size() % 2) fail("malformed switch IR");
            for (size_t i = 2; i < ins.operands.size(); i += 2) {
                auto source = read(operand(i)); line("cmp eax, " + source); line("je " + branchTarget(bi, operand(i + 1)));
                beginOperation(); accumulator(); // Only the selector remains live between cases.
            }
            line("jmp " + branchTarget(bi, operand(1)));
        } else if (op == "call" || op == "call_raw") {
            auto found = std::find_if(frame->calls.begin(), frame->calls.end(), [&](const FrameCall& call) {
                return call.blockIndex == bi && call.instructionIndex == ii;
            });
            if (found == frame->calls.end()) fail("call is missing frame metadata");
            if (found->result.kind == ReturnKind::Indirect) {
                value(ins.result, "eax"); line("push eax"); beginOperation();
            }
            for (const auto& argument : found->arguments) {
                if (aggregate(argument.type)) {
                    auto dest = scratch.acquire(), src = scratch.acquire(); value(argument.name, src);
                    line("sub sp, " + std::to_string(argument.slotSize)); line("mov " + dest + ", sp");
                    copyMemory(dest, src, argument.valueSize, privateRange(argument.name, argument.valueSize));
                    for (uint32_t pad = argument.valueSize; pad < argument.slotSize; ++pad)
                        line("mov byte[sp + " + std::to_string(pad) + "], 0");
                    beginOperation(); continue;
                }
                requireWord(argument.type);
                auto forwarded = forwardedArguments.find(argument.name);
                if (forwarded != forwardedArguments.end()) {
                    const auto& load = *forwarded->second;
                    marker(load.location);
                    selectedValues[argument.name] = {Operand::Kind::Memory, memory(load.operands[0], load.type), load.type};
                }
                auto source = select(argument.name);
                if (source.kind == Operand::Kind::Immediate)
                    line("push " + std::to_string(canonical(uint32_t(std::stoull(source.text.literal())), argument.type)));
                else if (width(argument.type) == 4 && source.kind == Operand::Kind::Memory &&
                         (!source.loadedType || width(*source.loadedType) == 4)) line("push " + source.text);
                else {
                    value(argument.name, "eax");
                    if (!source.loadedType || *source.loadedType != argument.type) normalize(argument.type);
                    line("push eax");
                }
                if (forwarded != forwardedArguments.end()) selectedValues.erase(argument.name);
                beginOperation(); // Pushed arguments no longer occupy scratch registers.
            }
            marker(ins.location);
            // Opaque callees may clobber any working register. Record those
            // writes so a normal wrapper still honors its own preservation ABI.
            if (c.optimization == OptimizationLevel::O1 && !preservesWorkingRegisters(ins))
                for (const auto& reg : ScratchRegisters::order) scratch.write(reg);
            if (!operand(0).empty() && operand(0)[0] == '@') line("call " + named(operand(0)));
            else { auto target = read(operand(0)); line("call " + target); }
            if (found->cleanupBytes) line("add sp, " + std::to_string(found->cleanupBytes));
            if (c.optimization == OptimizationLevel::O1) {
                beginOperation(); accumulator(); // Only the returned EAX value survives the call.
            }
            if (!ins.result.empty() && found->result.kind != ReturnKind::Indirect) {
                auto store = callStores.find(ins.result);
                if (store == callStores.end()) save(ins);
                else {
                    requireWord(ins.type); accumulator(); normalize(ins.type);
                    marker(store->second->location);
                    auto destination = memory(store->second->operands[1], ins.type);
                    line("mov " + destination + ", " + (width(ins.type) == 1 ? "al" : width(ins.type) == 2 ? "ax" : "eax"));
                }
            }
        } else if (op == "pow" || op == "sqrt") {
            requireWord(ins.type);
            value(operand(0), "eax");
            if (op == "pow") { auto source = read(operand(1)); line("pow eax, " + source); }
            else line("sqrt eax");
            save(ins);
        } else if (op == "neg" || op == "bit_not") {
            requireWord(ins.type);
            if (floatType(ins.type)) {
                if (op != "neg") fail("bitwise not requires an integer");
                value(operand(0), "eax"); line("xor eax, 2147483648");
            } else if (op == "neg") {
                value(operand(0), "eax"); line("not eax"); line("inc eax");
            } else if (auto fused = complementedBitwise.find(ins.result); fused != complementedBitwise.end()) {
                auto machine = std::string(fused->second->opcode == "binary.&" ? "nand" : "nor");
                integerALU(ins, machine, machine, fused->second->operands[0], fused->second->operands[1]); return;
            } else { value(operand(0), "eax"); line("not eax"); }
            save(ins);
            if (!floatType(ins.type)) recordZeroFlag(ins);
        } else if (op.find("binary.") == 0 || op == "add" || op == "sub") {
            requireWord(ins.type);
            std::string operation = op == "add" ? "+" : op == "sub" ? "-" : op.substr(7);
            if (floatType(ins.type)) {
                const std::map<std::string, std::string> machines {
                    {"+", "fadd"}, {"-", "fsub"}, {"*", "fmul"}, {"/", "fdiv"}, {"%", "fmod"}};
                auto machine = machines.find(operation);
                if (machine == machines.end()) fail("unsupported floating operator '" + operation + "'");
                value(operand(0), "eax"); auto source = read(operand(1));
                line(machine->second + " eax, " + source); save(ins); return;
            }
            const std::map<std::string, std::string> instructions {
                {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"&", "and"}, {"|", "or"}, {"^", "xor"},
                {"<<", "shl"}, {">>", "shr"}, {"/", "div"}, {"%", "rem"}};
            auto machine = instructions.find(operation);
            if (machine == instructions.end()) fail("unsupported integer operator '" + operation + "'");
            if ((operation == "/" || operation == "%") && ins.type.name == "int32") {
                signedDivision(operand(0), operand(1), operation == "%"); save(ins); return;
            }
            if (operation == ">>" && ins.type.name == "int32") {
                arithmeticShift(operand(0), operand(1)); save(ins); return;
            }
            integerALU(ins, machine->second, operation, operand(0), operand(1));
        } else if (op.find("compare.") == 0) {
            comparisonValue(ins, previousZero);
        } else if (op.find("truth<") == 0 || op.find("logical_not<") == 0) {
            auto type = op.substr(op.find('<') + 1); type.pop_back();
            truthValue(ins, type, op.find("truth<") == 0, previousZero);
        } else if (op == "bitcast") {
            // Reinterpret a primitive's bits without numeric conversion or FP effects.
            requireWord(ins.type); value(operand(0), "eax"); save(ins);
        } else if (op.find("cast<") == 0) {
            requireWord(ins.type);
            auto type = op.substr(5, op.size() - 6);
            if (!supportedText(type))
                fail("conversion from '" + type + "' is not yet supported by assembly lowering");
            bool sourceFloat = type == "float32", targetFloat = floatType(ins.type);
            if (ins.type.kind == Type::Kind::Value && ins.type.name == "bool") {
                truthValue(ins, type, true, previousZero); return;
            }
            if (sourceFloat != targetFloat) {
                Type integerType; integerType.name = type;
                if (!(sourceFloat ? c.integer(ins.type) : c.integer(integerType)))
                    fail("floating-point casts require numeric types; cast through an integer to convert an address");
            }
            if (c.optimization == OptimizationLevel::O1 && !sourceFloat && !targetFloat && width(ins.type) == 4) {
                if (storageIdentity(ins.result) == storageIdentity(operand(0))) return;
                auto destination = allocatedRegisters.find(ins.result);
                if (destination != allocatedRegisters.end()) { value(operand(0), destination->second); return; }
            }
            auto source = select(operand(0));
            if (c.optimization == OptimizationLevel::O1 && !sourceFloat && !targetFloat && width(ins.type) < 4 &&
                source.kind == Operand::Kind::Register && !source.loadedType) {
                auto alias = ScratchRegisters::lowAlias(source.text.literal(), width(ins.type));
                if (alias) {
                    auto destination = allocatedRegisters.find(ins.result);
                    auto reg = destination == allocatedRegisters.end() ? std::string("eax") : destination->second;
                    scratch.write(reg); // The extension replaces the full register, including upper bits.
                    bool sign = ins.type.name == "int8" || ins.type.name == "int16";
                    registerOperation(sign ? "movsx" : "mov", reg, *alias, false, false);
                    if (destination == allocatedRegisters.end()) save(ins, true);
                    return;
                }
            }
            if (!sourceFloat && !targetFloat && width(ins.type) == 4 && source.kind == Operand::Kind::Address &&
                operand(0)[0] == '@' && !registerResults.count(ins.result) && uses[ins.result]) {
                line("la " + objectMemory(ins.result) + ", " + source.text); return;
            }
            value(operand(0), "eax");
            if (sourceFloat && ins.type.name == "uint32") floatToUnsigned();
            else if (targetFloat && type == "uint32") unsignedToFloat();
            else if (sourceFloat != targetFloat) line(sourceFloat ? "cti eax" : "ctf eax");
            save(ins);
        } else if (op == "copy_string") {
            auto size = select(operand(2));
            if (size.kind != Operand::Kind::Immediate) fail("string copy requires a constant byte count");
            copyValue(operand(0), operand(1), uint32_t(std::stoull(size.text.literal())));
        } else if (op == "extract") {
            auto source = scratch.acquire(); value(operand(0), source);
            auto offset = read(operand(1)); line("add " + source + ", " + offset);
            if (aggregate(ins.type)) {
                auto dest = scratch.acquire(); objectPointer(ins.result, dest);
                copyMemory(dest, source, c.sizeOf(ins.type, ins.location));
            } else {
                bool sign = ins.type.name == "int8" || ins.type.name == "int16";
                accumulator(); line(std::string(sign ? "movsx" : "mov") + " eax, " + sizedMemory(ins.type, source)); save(ins);
            }
        } else if (op == "materialize") {
            auto found = frame->materializedObjects.find(ins.result);
            if (found == frame->materializedObjects.end() || !ins.type.element) fail("materialize lacks backing storage");
            copyValue(found->second, operand(0), c.sizeOf(*ins.type.element, ins.location), true);
            objectPointer(found->second, "eax"); save(ins);
        } else if (op == "section_addr") { value(operand(0), "eax"); save(ins); }
        else if (op == "field_addr" || op == "element_addr") {
            if (c.optimization == OptimizationLevel::O1 && operand(1) == "0") {
                value(operand(0), "eax"); save(ins); return;
            }
            if (op == "field_addr" && (allocatedRegisters.count(ins.result) || coalescedSlots.count(ins.result)) &&
                storageIdentity(ins.result) == storageIdentity(operand(0)) && select(operand(1)).kind == Operand::Kind::Immediate) {
                auto offset = read(operand(1)); line("add " + objectMemory(ins.result) + ", " + offset); return;
            }
            value(operand(0), "eax");
            if (op == "element_addr") {
                auto constantIndex = select(operand(1)), constantScale = select(operand(2));
                if (c.optimization == OptimizationLevel::O1 && constantIndex.kind == Operand::Kind::Immediate &&
                    constantScale.kind == Operand::Kind::Immediate) {
                    auto offset = uint32_t(std::stoull(constantIndex.text.literal())) * uint32_t(std::stoull(constantScale.text.literal()));
                    if (offset) registerOperation("add","eax",std::to_string(offset));
                    save(ins); return;
                }
                auto index = scratch.acquire(); value(operand(1), index); auto scale = read(operand(2));
                line("mul " + index + ", " + scale); line("add eax, " + index);
            } else { auto offset = read(operand(1)); line("add eax, " + offset); }
            save(ins);
        } else if (op == "pointer_diff") {
            value(operand(0), "eax"); auto right = read(operand(1)); line("sub eax, " + right);
            auto divisor = scratch.acquire(); value(operand(2), divisor);
            auto nonnegative = temporaryLabel(), done = temporaryLabel();
            line("cmp eax, 0"); line("jge " + nonnegative);
            line("not eax"); line("inc eax"); line("div eax, " + divisor);
            line("not eax"); line("inc eax"); line("jmp " + done);
            label(nonnegative); line("div eax, " + divisor); label(done); save(ins);
        } else if (op == "zero") {
            if (c.optimization == OptimizationLevel::O1 && ins.operands.size() == 2 &&
                ins.operands[1].find_first_not_of("0123456789") == std::string::npos) {
                auto bytes = uint32_t(std::stoul(ins.operands[1]));
                if (privateRange(operand(0), bytes)) {
                    if (!bytes) return;
                    auto pointer = scratch.acquire(); value(operand(0), pointer);
                    uint32_t offset = 0;
                    if (bytes <= 8) {
                        for (; bytes - offset >= 4; offset += 4)
                            line("mov dword[" + pointer + (offset ? " + " + std::to_string(offset) : "") + "], 0");
                    } else {
                        auto count = generatedCounter(); if (count.empty()) count = scratch.acquire();
                        line("mov " + count + ", " + std::to_string(bytes / 4));
                        // A register store saves four decoder steps per dword.
                        // Prefer an already paid-for scratch register.
                        std::string zero = "0";
                        if (loopPlan && bytes >= 16) {
                            zero = scratch.acquire();
                            line("xor " + zero + ", " + zero);
                        }
                        auto loop = temporaryLabel(); label(loop); line("mov dword[" + pointer + "], " + zero);
                        line("add " + pointer + ", 4"); generatedLoopEnd(count, loop);
                    }
                    if (bytes % 4 >= 2) { line("mov word[" + pointer + (offset ? " + " + std::to_string(offset) : "") + "], 0"); offset += 2; }
                    if (bytes % 2) line("mov byte[" + pointer + (offset ? " + " + std::to_string(offset) : "") + "], 0");
                    return;
                }
            }
            // Byte-wise initialization keeps code size bounded for fixed-size arrays.
            auto pointer = scratch.acquire(); value(operand(0), pointer);
            auto count = c.optimization == OptimizationLevel::O1 ? generatedCounter() : std::string{};
            if (count.empty()) count = scratch.acquire();
            value(operand(1), count);
            auto loop = temporaryLabel(), done = temporaryLabel();
            if (c.optimization == OptimizationLevel::O1 && frame->mode == FunctionMode::Normal) {
                // LOOP wraps a zero count, so unknown counts need an explicit
                // zero-trip guard before entering the generated loop.
                line("cmp " + count + ", 0"); line("je " + done); label(loop);
                line("mov byte[" + pointer + "], 0"); line("inc " + pointer);
                generatedLoopEnd(count, loop); label(done); return;
            }
            label(loop); line("cmp " + count + ", 0"); line("je " + done);
            line("mov byte[" + pointer + "], 0"); line("inc " + pointer); line("dec " + count); line("jmp " + loop); label(done);
        } else if (op == "unreachable") {
            // A defensive trap if an unreachable block is entered through corrupted control flow.
            line("defb 254"); // Reserved opcode: the CPU raises invalid-operation exception 0x01.
        } else fail("assembly lowering does not yet support IR opcode '" + op + "'");
    }
    void prepareConditionalCalls(const IRFunction& f) {
        conditionalCalls.clear(); foldedCallBlocks.clear();
        if (c.optimization != OptimizationLevel::O1 || !compilerControlled.count(f.name)) return;
        IRControlFlow cfg(f);
        for (size_t b = 0; b + 2 < f.blocks.size(); ++b) {
            if (f.blocks[b].instructions.empty()) continue;
            const auto& branch = f.blocks[b].instructions.back();
            if (branch.opcode != "br_if" || branch.operands.size() != 3) continue;
            const auto& callBlock = f.blocks[b + 1]; const auto& join = f.blocks[b + 2];
            bool whenTrue = branch.operands[1] == callBlock.label && branch.operands[2] == join.label;
            bool whenFalse = branch.operands[2] == callBlock.label && branch.operands[1] == join.label;
            if ((!whenTrue && !whenFalse) || cfg.predecessors[b + 1] != std::set<size_t>{b} ||
                callBlock.instructions.size() != 2) continue;
            const auto& call = callBlock.instructions[0]; const auto& exit = callBlock.instructions[1];
            if (call.opcode != "call" || !voidType(call.type) || !call.result.empty() ||
                !call.callArguments.empty() || call.operands.size() != 1 || !compilerControlled.count(call.operands[0]) ||
                exit.opcode != "br" || exit.operands.size() != 1 || exit.operands[0] != join.label ||
                phiEdges.count({b, callBlock.label}) || phiEdges.count({b, join.label}) ||
                phiEdges.count({b + 1, join.label})) continue;
            conditionalCalls.emplace(b, ConditionalCall{b + 1, b + 2, &call, whenTrue});
        }
    }
    struct CountedLoop {
        std::string count; // Empty for a guarded parameter already in ECX.
        const IRInstruction* constantStore = nullptr;
    };
    std::map<size_t, CountedLoop> countedLoops;
    std::map<size_t, std::string> counterEntries;
    std::set<size_t> counterBlocks;
    std::set<std::string> countdownValues;
    const IRInstruction* zeroGuard = nullptr;
    std::string guardReg;
    std::string arrayBase, baseRegister;
    bool loopPlan = false;
    void prepareLoopPlan(const IRFunction& f) {
        countedLoops.clear(); counterEntries.clear(); counterBlocks.clear(); countdownValues.clear();
        arrayBase.clear(); baseRegister.clear(); zeroGuard = nullptr;
        if (!loopPlan) return;
        IRControlFlow cfg(f);
        std::map<std::string, size_t> benefit;
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            for (const auto& i : f.blocks[b].instructions) {
                auto a = addresses.find(i.result);
                if (a != addresses.end() && a->second.base[0] == '@' && !a->second.index.empty() &&
                    a->second.offset == 0 && allocationWeights[b] > 1)
                    benefit[a->second.base] += allocationWeights[b];
            }
            const auto& block = f.blocks[b];
            const auto& code = block.instructions;
            if (!b || code.size() < 5 || cfg.predecessors[b] != std::set<size_t>{b-1, b} ||
                phiEdges.count({b, block.label})) continue;
            const auto& branch = code.back();
            const auto& truth = code[code.size()-2];
            const auto& cmp = code[code.size()-3];
            if (branch.opcode != "br_if" || branch.operands[1] != block.label ||
                b+1 >= f.blocks.size() || branch.operands[2] != f.blocks[b+1].label ||
                phiEdges.count({b, branch.operands[2]}) ||
                truth.opcode != "truth<int32>" || truth.result != branch.operands[0] ||
                truth.operands[0] != cmp.result || uses[truth.result] != 1 || uses[cmp.result] != 1 ||
                (cmp.opcode != "compare.<<int32>" && cmp.opcode != "compare.<<uint32>")) continue;
            auto d = definitions.find(cmp.operands[0]);
            if (d == definitions.end()) continue;
            const auto& inc = *d->second;
            if ((inc.opcode != "add" && inc.opcode != "binary.+") || inc.operands.size() != 2 || inc.operands[1].empty() ||
                inc.operands[1].find_first_not_of("0123456789") != std::string::npos ||
                !definitions.count(inc.operands[0])) continue;
            auto step = std::stoull(inc.operands[1]);
            if (!step || step > UINT32_MAX) continue;
            const auto& iv = *definitions.at(inc.operands[0]);
            if (iv.opcode != "phi" || iv.type != inc.type || cmp.opcode != "compare.<<" + iv.type.name + ">" ||
                iv.operands.size() != 2 || (!allocatedRegisters.count(iv.result) && !(uses[iv.result] == 1 && uses[inc.result] == 2)) ||
                storageIdentity(iv.result) != storageIdentity(inc.result)) continue;
            const auto& pre = f.blocks[b-1];
            bool zero = false, unit = false, simple = true, fill = true;
            for (const auto& input : iv.operands) {
                auto [v, label] = phiInput(input);
                zero |= v == "0" && label == pre.label;
                unit |= v == inc.result && label == block.label;
            }
            const IRInstruction* store = nullptr;
            for (size_t k = 0; k + 3 < code.size(); ++k) {
                const auto& i = code[k];
                if (i.opcode == "phi" || &i == &inc || addresses.count(i.result) || selectedInstructions.count({b,k})) continue;
                // Only scalar instructions which use the scratch allocator and
                // never reset it mid-operation. In particular no calls or asm.
                if (i.opcode == "load" || i.opcode == "store") {
                    if (!supported(i.type)) simple = false;
                } else if (i.opcode.find("cast<") == 0) {
                    if (floatType(i.type) || i.opcode == "cast<float32>") simple = false;
                    if (width(i.type) == 4 && allocatedRegisters.count(i.result) &&
                        storageIdentity(i.result) == storageIdentity(i.operands[0])) continue;
                } else if (i.opcode == "call") {
                    // The normal ABI preserves ECX; the transitive summary
                    // excludes raw/indirect/assembly paths. Reserve the counter
                    // during argument setup and generated transfer helpers too.
                    if (i.operands.empty() || !compilerControlled.count(i.operands[0]) || aggregate(i.type)) simple = false;
                    fill = false;
                } else if (!irPure(i)) simple = false;
                if (!store && i.opcode == "store" && width(i.type) == 4 && select(i.operands[0]).kind == Operand::Kind::Immediate)
                    store = &i;
                else fill = false;
            }
            if (!simple || !zero || !unit) continue;
            CountedLoop plan;
            const auto& bound = cmp.operands[1];
            const auto& enter = pre.instructions.back();
            if (enter.opcode == "br" && enter.operands[0] == block.label &&
                !bound.empty() && bound.find_first_not_of("0123456789") == std::string::npos) {
                auto n = std::stoull(bound);
                auto limit = iv.type.name == "int32" ? uint64_t(INT32_MAX) : uint64_t(UINT32_MAX);
                auto count = (n + step - 1) / step;
                if (!n || n > limit || count * step > limit) continue;
                plan.count = std::to_string(count);
            } else {
                // A canonical guard is required for a runtime trip count.
                // Its only two uses are the guard and this latch comparison.
                if (step != 1 || b != 1 || pre.instructions.size() != 3 || enter.opcode != "br_if" ||
                    enter.operands[1] != block.label || enter.operands[2] != branch.operands[2] ||
                    uses[bound] != 2 || !allocatedRegisters.count(bound) ||
                    !std::any_of(f.parameters.begin(), f.parameters.end(), [&](const auto& p) {
                        return p.first == bound && p.second == iv.type;
                    })) continue;
                const auto& guard = pre.instructions[0]; const auto& test = pre.instructions[1];
                if (guard.opcode != cmp.opcode || guard.operands != std::vector<std::string>{"0",bound} ||
                    test.opcode != truth.opcode || test.operands[0] != guard.result || enter.operands[0] != test.result ||
                    !flagResults.count(guard.result) || !flagResults.count(test.result)) continue;
                allocatedRegisters[bound] = "ecx";
                // The guard has zeroed EAX. Only the induction initializer
                // may execute on the entry edge, and it writes its own reg.
                auto edge = phiEdges.find({0,block.label});
                if (fill && store && edge != phiEdges.end() && edge->second.copies.size() == 1 &&
                    edge->second.copies[0].destination == iv.result && edge->second.copies[0].source == "0")
                    plan.constantStore = store;
                // When both outcomes initialize the same accumulator, zero
                // it once and use it as the left operand of the guard.
                auto exit = phiEdges.find({0,branch.operands[2]});
                if (!plan.constantStore && edge != phiEdges.end() && exit != phiEdges.end() &&
                    exit->second.copies.size() == 1) {
                    const auto& init = exit->second.copies.front();
                    auto& copies = edge->second.copies;
                    auto same = [&](const PhiCopy& p) { return storageIdentity(p.destination) == storageIdentity(init.destination); };
                    auto copy = std::find_if(copies.begin(), copies.end(), same);
                    if (init.source == "0" && allocatedRegisters.count(init.destination) &&
                        copy != copies.end() && copy->source == "0" &&
                        std::none_of(copies.begin(), copies.end(), [&](const PhiCopy& p) {
                            return storageIdentity(p.source) == storageIdentity(init.destination);
                        })) {
                        guardReg = allocatedRegisters.at(init.destination); zeroGuard = &guard;
                        copies.erase(copy);
                        if (copies.empty()) phiEdges.erase(edge);
                        phiEdges.erase(exit);
                    }
                }
            }
            countedLoops[b] = plan;
            selectedInstructions.insert({b,code.size()-3});
            selectedInstructions.insert({b,code.size()-2});
            // Once the exact count owns the latch, an induction used solely
            // by that latch/backedge has no address, exit-value or flag use.
            if (uses[iv.result] == 1 && uses[inc.result] == 2) {
                for (size_t k = 0; k < code.size(); ++k) if (&code[k] == &inc) selectedInstructions.insert({b,k});
                auto edge = phiEdges.find({b-1, block.label});
                if (edge != phiEdges.end()) {
                    auto& copies = edge->second.copies;
                    copies.erase(std::remove_if(copies.begin(), copies.end(), [&](const PhiCopy& copy) {
                        return copy.destination == iv.result;
                    }), copies.end());
                    if (copies.empty()) phiEdges.erase(edge);
                }
                // The eliminated latch-only values no longer occupy a working
                // register or contribute an unnecessary callee save.
                allocatedRegisters.erase(iv.result); allocatedRegisters.erase(inc.result);
            }
        }
        // Conditional-call selection makes these three blocks one effective
        // body. Countdown scheduling has already remapped every index test.
        // Protect ECX in this body only, not throughout enclosing/nested code.
        for (const auto& [h, conditional] : conditionalCalls) {
            auto latch = conditional.join;
            if (!h || latch != h+2 || latch+1 >= f.blocks.size() ||
                cfg.predecessors[h] != std::set<size_t>{h-1,latch} || cfg.successors[h-1] != std::set<size_t>{h}) continue;
            const auto& head = f.blocks[h]; const auto& code = f.blocks[latch].instructions;
            if (code.size() != 4 || std::count_if(head.instructions.begin(),head.instructions.end(),[](const IRInstruction& i) { return i.opcode == "phi"; }) != 1) continue;
            const auto& dec = code[0]; const auto& cmp = code[1]; const auto& truth = code[2]; const auto& branch = code[3];
            if (dec.opcode != "binary.-" || dec.operands.size() != 2 || dec.operands[1] != "1" ||
                (dec.type.name != "int32" && dec.type.name != "uint32") || !definitions.count(dec.operands[0]) ||
                cmp.opcode != "compare.!=<"+dec.type.name+">" || cmp.operands != std::vector<std::string>{dec.result,"0"} ||
                truth.opcode != "truth<int32>" || truth.operands != std::vector<std::string>{cmp.result} ||
                uses[cmp.result] != 1 || uses[truth.result] != 1 ||
                branch.opcode != "br_if" || branch.operands != std::vector<std::string>{truth.result,head.label,f.blocks[latch+1].label} ||
                phiEdges.count({latch,branch.operands[2]})) continue;
            const auto& iv = *definitions.at(dec.operands[0]);
            if (iv.opcode != "phi" || iv.type != dec.type || iv.operands.size() != 2 ||
                std::none_of(head.instructions.begin(),head.instructions.end(),[&](const IRInstruction& i) { return &i == &iv; })) continue;
            std::string count; bool back = false, safe = true;
            for (const auto& input : iv.operands) {
                auto [v,p] = phiInput(input);
                if (p == f.blocks[h-1].label && !v.empty() && v.find_first_not_of("0123456789") == std::string::npos) count = v;
                if (p == f.blocks[latch].label && v == dec.result) back = true;
            }
            if (count.empty() || count == "0" || !back || std::stoull(count) > (iv.type.name == "int32" ? uint64_t(INT32_MAX) : uint64_t(UINT32_MAX))) continue;
            for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions) {
                if (b == h && i.opcode != "phi") continue;
                if (&i == &iv || &i == &dec || &i == &cmp) continue;
                for (const auto& v : irValueUses(i)) if (v == iv.result || v == dec.result) safe = false;
            }
            if (!safe) continue;
            countdownValues.insert(iv.result); countdownValues.insert(dec.result);
            allocatedRegisters.erase(iv.result); allocatedRegisters.erase(dec.result);
            registerResults.erase(iv.result); registerResults.erase(dec.result);
            counterEntries[h] = count; counterBlocks.insert(h); counterBlocks.insert(latch);
            countedLoops[latch] = CountedLoop{};
            selectedInstructions.insert({latch,0}); selectedInstructions.insert({latch,1}); selectedInstructions.insert({latch,2});
            for (auto edge = phiEdges.begin(); edge != phiEdges.end();) {
                if (edge->first.second != head.label) { ++edge; continue; }
                auto& copies = edge->second.copies;
                copies.erase(std::remove_if(copies.begin(),copies.end(),[&](const PhiCopy& p) { return p.destination == iv.result; }),copies.end());
                if (copies.empty()) edge = phiEdges.erase(edge); else ++edge;
            }
        }
        // A symbol's address is invariant; its contents are not. Never turn
        // a load of a mutable pointer into an invariant value.
        size_t best = 0;
        for (const auto& [name, score] : benefit) if (score > best) { best = score; arrayBase = name; }
        if (!arrayBase.empty()) {
            baseRegister = "si";
            // Leave DI available for genuinely dynamic addresses.
            for (const auto& item : allocatedRegisters) if (item.second == "si") arrayBase.clear();
        }
    }
    void buildFunctionPlan(const IRFunction& f, size_t registerCount, bool optimizeLoops = false, bool recolor = false,
                           bool colorCached = false) {
        loopPlan = optimizeLoops;
        recolorPlan = recolor;
        countdownValues.clear();
        allocatedRegisters.clear();
        coalescedSlots.clear();
        location = f.location;
        auto found = c.frames.find(f.name);
        if (found == c.frames.end()) fail("function is missing frame layout");
        frame = &found->second;
        // Prefix is based solely on the function's module index, independent of source spelling.
        auto moduleFunction = std::find_if(c.ir.functions.begin(), c.ir.functions.end(), [&](const IRFunction& item) { return item.name == f.name; });
        prefix = "TKY_F" + std::to_string(size_t(moduleFunction - c.ir.functions.begin()));
        lastFile.clear(); lastLine = 0; occurrences.clear(); auxiliary = 0; blocks.clear();
        preparePhi(f); prepareOperands(f);
        // A small split/recolor alternative lets one-use accumulator chains
        // join a persistent two-address group rather than force a later move.
        // The ordinary cache candidate is retained and whole-plan priced.
        if (colorCached) registerResults.clear();
        allocateRegisters(f, registerCount);
        coalescePhiSlots(f);
        forwardRight(f);
        prepareConditionalCalls(f);
        prepareLoopPlan(f);
        scratch.beginFunction();
        for (const auto& [value, reg] : allocatedRegisters) { (void)value; scratch.reserve(reg); }
        activeCounter = false;
        planning = &(plans[f.name] = FunctionAssemblyPlan{});
        if (!arrayBase.empty()) {
            scratch.reserve(baseRegister);
            line("la " + baseRegister + ", " + named(arrayBase));
        }
        for (const auto& p : frame->parameters) {
            auto reg = allocatedRegisters.find(p.name);
            if (reg == allocatedRegisters.end()) continue;
            beginOperation(); line("mov " + reg->second + ", " + memoryAt(p.offset));
            normalize(p.type, reg->second);
        }
        for (size_t i = 0; i < f.blocks.size(); ++i) {
            if (!blocks.emplace(f.blocks[i].label, prefix + "_B" + std::to_string(i)).second) fail("duplicate IR block label");
        }
        for (size_t bi = 0; bi < f.blocks.size(); ++bi) {
            if (foldedCallBlocks.count(bi)) continue;
            cachedValue.clear();
            zeroFlagValue.clear();
            auto counted = countedLoops.find(bi);
            activeCounter = counted != countedLoops.end() || counterBlocks.count(bi);
            if (auto entry = counterEntries.find(bi); entry != counterEntries.end()) line("mov ecx, " + entry->second);
            if (counted != countedLoops.end()) {
                // This is the unique fallthrough from the preheader. The
                // backedge targets the label below, bypassing initialization.
                const auto& plan = counted->second;
                if (!plan.count.empty()) line("mov ecx, " + plan.count);
                if (plan.constantStore) {
                    auto bits = select(plan.constantStore->operands[0]).text.literal();
                    if (bits == "4294967295") line("not eax");
                    else if (bits != "0") line("mov eax, " + bits);
                }
            }
            label(block(f.blocks[bi].label));
            for (size_t ii = 0; ii < f.blocks[bi].instructions.size(); ++ii) {
                const auto& ins = f.blocks[bi].instructions[ii]; location = ins.location;
                if (deadValues.count(&ins) || immediateValues.count(ins.result) || parameterStores.count({bi, ii}) || selectedInstructions.count({bi, ii}) || addresses.count(ins.result)) continue;
                beginOperation();
                if (counted != countedLoops.end()) scratch.write("ecx");
                if (!cachedValue.empty()) accumulator();
                nextCachedValue.clear();
                try {
                    if (updateMemory(f.blocks[bi], ii)) ii += 2;
                    else if (consumeLoad(f.blocks[bi], bi, ii)) ++ii;
                    else instruction(ins, bi, ii);
                }
                catch (const ScratchExhausted&) { throw; }
                catch (const std::runtime_error& error) { selectedValues.clear(); c.errors.add(location, "assembly", error.what()); }
                cachedValue = nextCachedValue;
            }
        }
        cachedValue.clear(); activeCounter = false;
        emitPhiEdges();
        if (c.optimization == OptimizationLevel::O1) planning->simplifyCopies();
        for (const auto& reg : ScratchRegisters::order)
            if (scratch.modified().count(reg)) planning->modifiedRegisters.push_back(reg);
        for (const auto& entry : planning->body) {
            auto references = entry.text.frameReferences();
            planning->frameObjects.insert(references.begin(), references.end());
        }
        planning = nullptr;
    }
    std::pair<uint64_t, uint64_t> allocationCost(const IRFunction& f) const {
        const auto& plan = plans.at(f.name);
        std::map<std::string, size_t> labelWeights;
        for (size_t b = 0; b < f.blocks.size(); ++b) labelWeights[block(f.blocks[b].label)] = allocationWeights[b];
        for (const auto& [edge, copies] : phiEdges) labelWeights[copies.label] = allocationWeights[edge.first];
        uint64_t work = 0, bytes = 0, decodeWork = 0; size_t weight = 1;
        for (const auto& entry : plan.body) {
            if (entry.label) { auto found = labelWeights.find(entry.text.literal()); if (found != labelWeights.end()) weight = found->second; continue; }
            auto cost = entry.text.encodedCostEstimate();
            if (cost.first) { work += weight; bytes += cost.first; decodeWork += weight * cost.second; }
        }
        // Price the actual scratch/persistent save set, not one charge per SSA
        // value. Phi edge moves (including cycle scratch) are already in body.
        size_t saves = 0; for (const auto& reg : plan.modifiedRegisters) saves += reg != "eax";
        bool compact = true;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "asm" || i.opcode == "asm_exit" || i.opcode == "call" || i.opcode == "call_raw") compact = false;
        if (saves > 3) {
            // pshall, saved SP, segment writebacks, safe SP reset and popall.
            // Non-void returns also replace the saved EAX with the result.
            bool result = !voidType(f.returnType);
            work += (compact ? 2 : 7) + (result ? 1 : 0); bytes += (compact ? 2 : 37) + (result ? 8 : 0);
            decodeWork += (compact ? 2 : 41) + (result ? 9 : 0);
        } else if (compilerControlled.count(f.name)) {
            work += 2 * saves; bytes += 6 * saves; // Individual PUSH/POP pairs.
            decodeWork += 6 * saves;
        } else { work += 2 * saves + 1; bytes += 11 * saves + 3; decodeWork += 12 * saves + 3; }
        bool allocation = false;
        auto incoming = [&](const std::string& name) {
            return std::any_of(frame->parameters.begin(), frame->parameters.end(), [&](const FrameArgument& p) { return p.name == name || p.localCopy == name; });
        };
        // Finalized frames omit the other alternatives' spills. Determine
        // storage from IR and this plan, never from a previous run's slot set.
        for (const auto& name : plan.frameObjects) if (!incoming(name)) allocation = true;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "alloca" && !incoming(i.result)) allocation = true;
        if (allocation) {
            ++work; bytes += 7; decodeWork += 8;
            if ((saves > 3 && compact) || (saves <= 3 && compilerControlled.count(f.name))) {
                ++work; bytes += saves == 0 ? 3 : 7;
                decodeWork += saves == 0 ? 3 : 8;
            }
        }
        // Account separately for dispatch and decode. A four-byte dispatch
        // weight avoids charging the full cost of a memory operand twice.
        // Price decoder work in hot blocks, not just static image bytes. A
        // register/spill trade can keep the same instruction count while adding
        // a four-byte displacement (and its extra CPU_step) on every iteration.
        // Bulk save/restore costs only two opcodes but touches 22 stack words.
        auto stackTraffic = saves > 3 ? 22u : 2u * saves;
        return {work * 4 + decodeWork + bytes + stackTraffic, work};
    }
    void planFunction(const IRFunction& f) {
        bool eligible = c.optimization == OptimizationLevel::O1 && f.mode == FunctionMode::Normal;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "asm" || i.opcode == "asm_exit") eligible = false;
        allocationWeights = eligible ? loopWeights(f) : std::vector<size_t>(f.blocks.size(), 1);
        allocationLiveness.reset();
        if (c.optimization == OptimizationLevel::O1 && f.mode == FunctionMode::Normal) allocationLiveness.emplace(f);
        integerRanges.reset(); blockCount = f.blocks.size();
        if (c.optimization == OptimizationLevel::O1) integerRanges.emplace(f);
        buildFunctionPlan(f, 3);
        size_t instructions = 0; for (const auto& b : f.blocks) instructions += b.instructions.size();
        // Keep planning cost bounded for large routines (notably BIOS printf).
        // Small/medium functions are where preservation overhead is decisive;
        // large functions retain the existing weighted greedy allocation.
        if (!eligible || instructions > 256 || f.blocks.size() > 64 || c.errors.hasFailed()) return;
        auto best = plans.at(f.name); auto cost = allocationCost(f);
        bool colored = !allocatedRegisters.empty();
        auto consider = [&](size_t count, bool loops, bool recolor = false, bool colorCached = false) {
            try { buildFunctionPlan(f, count, loops, recolor, colorCached); }
            catch (const ScratchExhausted&) {
                // Optional colors/counters must never turn a valid baseline
                // plan into a compilation error under register pressure.
                planning = nullptr; cachedValue.clear(); nextCachedValue.clear(); selectedValues.clear();
                return;
            }
            auto candidate = allocationCost(f);
            if (candidate < cost) { best = plans.at(f.name); cost = candidate; }
        };
        if (colored) for (size_t count = 3; count-- > 0;) consider(count, false);
        bool hot = std::any_of(allocationWeights.begin(), allocationWeights.end(), [](size_t w) { return w > 1; });
        bool wide = hot;
        for (const auto& b : f.blocks) for (const auto& i : b.instructions) {
            if (i.opcode == "zero") hot = true;
            // Keep enough scratch for aggregate transfers and signed helpers.
            if (aggregate(i.type) || i.opcode == "binary./" || i.opcode == "binary.%" ||
                (i.opcode == "binary.>>" && i.type.name == "int32" && !integerRanges->nonnegative(i.operands[0])) ||
                i.opcode == "pointer_diff" || i.opcode == "call") wide = false;
        }
        if (hot && compilerControlled.count(f.name)) {
            consider(3, true);
            if (colored) consider(2, true);
            if (wide && colored) { consider(4, false); consider(4, true); }
        }
        if (colored) {
            consider(3, false, true);
            if (hot && compilerControlled.count(f.name)) consider(3, true, true);
            if (hot && compilerControlled.count(f.name)) consider(3, true, true, true);
            if (wide && compilerControlled.count(f.name)) consider(4, true, true, true);
        }
        if (hot && compilerControlled.count(f.name)) {
            auto countdown = f;
            if (irCountdownConditionalLoops(countdown)) {
                allocationLiveness.emplace(countdown);
                for (size_t count : {size_t(2),size_t(3)}) {
                    try {
                        buildFunctionPlan(countdown,count,true,true);
                        auto candidate = allocationCost(countdown);
                        if (candidate < cost) { best = plans.at(f.name); cost = candidate; }
                    } catch (const ScratchExhausted&) { planning = nullptr; cachedValue.clear(); nextCachedValue.clear(); selectedValues.clear(); }
                }
                allocationLiveness.emplace(f);
            }
            auto associated = f;
            if (irReassociateWrappingReductions(associated)) {
                allocationLiveness.emplace(associated);
                for (size_t count : {size_t(2), size_t(3), size_t(4)}) {
                    if (count == 4 && !wide) continue;
                    try {
                        buildFunctionPlan(associated, count, true, true);
                        auto candidate = allocationCost(associated);
                        if (candidate < cost) { best = plans.at(f.name); cost = candidate; }
                    } catch (const ScratchExhausted&) { planning = nullptr; cachedValue.clear(); nextCachedValue.clear(); selectedValues.clear(); }
                }
                allocationLiveness.emplace(f);
            }
        }
        // Pointer updates are a scheduling alternative, not a mandatory IR
        // rewrite: extending an old pointer's lifetime can lose under pressure.
        // Recompute interference for the alternative and price its whole plan.
        if (hot && compilerControlled.count(f.name)) {
            auto scheduled = f;
            bool changed = irScheduleLoopRecurrences(scheduled);
            changed = irReassociateWrappingReductions(scheduled) || changed;
            for (auto& b : scheduled.blocks) for (size_t k = 0; k + 1 < b.instructions.size(); ++k) {
                auto update = b.instructions[k];
                if (update.opcode != "field_addr" || update.operands.size() != 2 ||
                    update.operands[1].empty() || update.operands[1].find_first_not_of("0123456789") != std::string::npos) continue;
                size_t last = k; std::set<std::string> old {update.operands[0]};
                for (size_t j = k + 1; j + 1 < b.instructions.size(); ++j) {
                    const auto& use = b.instructions[j];
                    if (use.opcode == "call" || use.opcode == "call_raw" || use.opcode == "asm" || use.opcode == "asm_read") break;
                    auto values = irValueUses(use);
                    if (std::find(values.begin(), values.end(), update.result) != values.end()) break;
                    bool readsOld = std::any_of(values.begin(), values.end(), [&](const std::string& v) { return old.count(v); });
                    if (readsOld) {
                        last = j;
                        // Delay the pure pointer step through the loaded
                        // value's consumer too. This leaves each original read
                        // adjacent to its ALU and never changes read order.
                        if (irPure(use) || use.opcode == "load") old.insert(use.result);
                    }
                }
                if (last > k) {
                    b.instructions.erase(b.instructions.begin() + k);
                    b.instructions.insert(b.instructions.begin() + last, std::move(update)); changed = true;
                }
            }
            if (changed) {
                allocationLiveness.emplace(scheduled);
                for (size_t count : {size_t(2), size_t(3), size_t(4)}) {
                    if (count == 4 && !wide) continue;
                    try {
                        buildFunctionPlan(scheduled, count, true, true);
                        // New plan-private recurrences must stay in registers.
                        // The public function's frame is laid out from its IR;
                        // never accept a speculative spill with no typed slot.
                        bool representable = true;
                        for (const auto& object : plans.at(f.name).frameObjects) {
                            bool known = object == "$phi.copy";
                            for (const auto& b : f.blocks) for (const auto& i : b.instructions)
                                known |= i.result == object || (i.opcode == "materialize" && i.result+"$object" == object);
                            for (const auto& p : f.parameters) known |= p.first == object;
                            representable &= known;
                        }
                        if (!representable) continue;
                        auto candidate = allocationCost(scheduled);
                        if (candidate < cost) { best = plans.at(f.name); cost = candidate; }
                    } catch (const ScratchExhausted&) { planning = nullptr; cachedValue.clear(); nextCachedValue.clear(); selectedValues.clear(); }
                }
            }
        }
        plans[f.name] = std::move(best);
    }
    void emitFunction(const IRFunction& f) {
        frame = &c.frames.at(f.name);
        label(named(f.name));
        if (f.mode != FunctionMode::Freestanding) {
            line("; generated prologue"); line("push bp"); line("mov bp, sp");
            if (frame->bulkRegisterSave) { line("pshall"); if (!frame->compactBulkSave) line("push sp"); }
            else for (const auto& reg : frame->savedRegisters) line("push " + reg.name);
            if (frame->allocationBytes) line("sub sp, " + std::to_string(frame->allocationBytes));
        }
        for (const auto& entry : plans.at(f.name).body)
            out << (entry.label ? "." : "    ") << entry.text.render(*frame) << '\n';
        if (f.mode == FunctionMode::Freestanding) { out << '\n'; return; }
        label("TKY_F" + std::to_string(size_t(&f - c.ir.functions.data())) + "_return");
        line("; generated epilogue");
        // Keep live saved registers above SP until they have all been restored.
        // Resetting SP to BP first lets an interrupt overwrite those save slots.
        if (frame->bulkRegisterSave) {
            if (frame->result.kind != ReturnKind::Void) line("mov " + memoryAt(FrameLayout::bulkEAX) + ", eax");
            if (frame->compactBulkSave) {
                // Compiler-only leaves balance all stack operations and cannot
                // change segments. Raise SP only to the live block's bottom.
                if (frame->allocationBytes) line("add sp, " + std::to_string(frame->allocationBytes));
            } else {
            // Bulk instructions also include CS/DS/SS. Keep their current
            // values, matching the ordinary ABI's existing segment behavior.
            line("mov " + memoryAt(FrameLayout::bulkCS) + ", cs"); line("mov " + memoryAt(FrameLayout::bulkDS) + ", ds");
            // SP jumps directly to the bottom of the still-live save block.
            // Interrupt pushes can only overwrite dead locals/saved-SP storage.
            line("mov sp, " + memoryAt(FrameLayout::bulkSP)); line("mov " + memoryAt(FrameLayout::bulkSS) + ", ss");
            }
            line("popall");
        } else if (c.optimization == OptimizationLevel::O1 && compilerControlled.count(f.name)) {
            // Only compiler-controlled call graphs have a proven fixed SP here.
            // Release dead locals, then pop in LIFO order. Never raise SP above
            // a still-live save slot, even between interrupt boundaries.
            if (frame->allocationBytes) {
                if (frame->savedRegisters.empty()) line("mov sp, bp");
                else line("add sp, " + std::to_string(frame->allocationBytes));
            }
            for (auto it = frame->savedRegisters.rbegin(); it != frame->savedRegisters.rend(); ++it)
                line("pop " + it->name);
        } else {
            for (auto it = frame->savedRegisters.rbegin(); it != frame->savedRegisters.rend(); ++it)
                line("mov " + it->name + ", dword[bp - " + std::to_string(-it->offset) + "]");
            line("mov sp, bp");
        }
        line("pop bp"); line(f.mode == FunctionMode::Interrupt ? "iret" : "ret"); out << '\n';
    }
    std::string expression(const IRLayout& event) const {
        if (event.value) return std::to_string(*event.value);
        // Layout IR currently serializes expressions. Support the assembler's actual
        // arithmetic grammar only, and substitute complete IR symbol tokens.
        std::string result;
        for (size_t i = 0; i < event.symbol.size();) {
            char ch = event.symbol[i];
            if (ch == '@') {
                size_t end = i + 1;
                while (end < event.symbol.size() && (std::isalnum(static_cast<unsigned char>(event.symbol[end])) ||
                    event.symbol[end] == '_' || event.symbol[end] == '.')) ++end;
                result += named(event.symbol.substr(i, end - i)); i = end;
            } else {
                if (!std::isdigit(static_cast<unsigned char>(ch)) && std::string("abcdefABCDEFxX()+-*/%&|^~!<>= ").find(ch) == std::string::npos)
                    fail("layout expression requires an operator or cast not yet supported by assembly lowering");
                result += ch; ++i;
            }
        }
        return result;
    }
    void emitData(const IRGlobal& global) {
        auto items = global.data;
        std::stable_sort(items.begin(), items.end(), [](const IRData& a, const IRData& b) { return a.offset < b.offset; });
        uint32_t cursor = 0;
        for (const auto& item : items) {
            if (item.offset < cursor || uint64_t(item.offset) + item.width > global.size ||
                (item.width != 1 && item.width != 2 && item.width != 4)) fail("invalid static data layout");
            if (item.offset > cursor) line("resb " + std::to_string(item.offset - cursor));
            IRLayout literal{"data", item.value, {}, {}};
            line(std::string(item.width == 1 ? "defb " : item.width == 2 ? "defw " : "defdw ") + expression(literal));
            cursor = item.offset + item.width;
        }
        if (cursor < global.size || !global.size) line("resb " + std::to_string(global.size - cursor));
    }
    void emitObjectLayout() {
        struct Policy { bool write = true, exec = false, bss = false; };
        std::map<std::string, Policy> policies;
        std::string selected, custom, alignment = "1";
        auto select = [&](std::string name, const std::vector<std::string>& attributes = std::vector<std::string>{}) {
            if (name.empty() || name.front() != '.') name = "." + name;
            if (selected == name && attributes.empty()) return;
            if (!policies.count(name)) {
                Policy policy;
                if (name == ".code" || name.find(".code.") == 0) { policy.write = false; policy.exec = true; }
                if (name == ".rodata" || name.find(".rodata.") == 0) policy.write = false;
                if (name == ".bss" || name.find(".bss.") == 0) policy.bss = true;
                policies[name] = policy;
            }
            auto& policy = policies.at(name);
            std::string directive = "section " + name;
            for (const auto& attribute : attributes) {
                directive += ", " + attribute;
                if (attribute == "write") policy.write = true;
                else if (attribute == "readonly") policy.write = false;
                else if (attribute == "exec") policy.exec = true;
                else if (attribute == "noexec") policy.exec = false;
                else if (attribute == "bss") policy.bss = true;
            }
            line(directive); selected = name;
        };
        auto align = [&]() { if (alignment != "1") line("align " + alignment); };
        auto emitGlobal = [&](const IRGlobal& global, const std::string& overrideSection) {
            const bool zero = std::all_of(global.data.begin(), global.data.end(), [](const IRData& item) { return item.value == "0"; });
            select(!overrideSection.empty() ? overrideSection : !global.writable ? ".rodata" :
                (global.data.empty() || (global.uninitialized && zero)) ? ".bss" : ".data");
            const auto& policy = policies.at(selected);
            if (global.writable && !policy.write) fail("mutable object cannot be placed in a readonly section");
            if (policy.bss && (!zero || (!global.uninitialized && !global.data.empty())))
                fail("initialized object cannot be placed in a bss section");
            align(); label(named(global.name));
            if (policy.bss) line("resb " + std::to_string(global.size));
            else emitData(global);
        };
        size_t globalAssembly = 0;
        for (const auto& event : c.ir.layout) {
            location = event.location;
            try {
                if (event.kind == "section") { custom = event.symbol; select(custom, event.attributes); }
                else if (event.kind == "section_default") { custom.clear(); }
                else if (event.kind == "align" || event.kind == "align_expr") alignment = expression(event);
                else if (event.kind == "address" || event.kind == "address_expr") {
                    select(custom.empty() ? ".code" : custom);
                    line("org " + expression(event));
                } else if (event.kind == "asm") {
                    select(custom.empty() ? ".code" : custom);
                    if (!policies.at(selected).exec) fail("global assembly requires an executable section");
                    inlineAssembly(event.assembly, "TKY_A" + std::to_string(globalAssembly++) + "_", false);
                } else if (event.kind == "symbol") {
                    if (!emitted.insert(event.symbol).second) fail("duplicate layout symbol");
                    bool found = false;
                    for (const auto& f : c.ir.functions) if (f.name == event.symbol) {
                        select(custom.empty() ? ".code" : custom);
                        if (!policies.at(selected).exec) fail("function requires an executable section");
                        align(); emitFunction(f); found = true; break;
                    }
                    if (!found) for (const auto& global : c.ir.globals) if (global.name == event.symbol) {
                        emitGlobal(global, custom); found = true; break;
                    }
                    if (!found) fail("layout references an unknown definition");
                } else fail("unsupported object layout event: " + event.kind);
            } catch (const std::runtime_error& error) { c.errors.add(location, "assembly", error.what()); }
        }
        for (const auto& f : c.ir.functions) if (!emitted.count(f.name)) {
            location = f.location; select(".code"); align(); emitFunction(f);
        }
        for (const auto& global : c.ir.globals) if (!global.external && !emitted.count(global.name))
            emitGlobal(global, global.section);
        if (!c.ir.strings.empty()) select(".rodata");
        for (size_t i = 0; i < c.ir.strings.size(); ++i) {
            label(named("@.str" + std::to_string(i)));
            for (unsigned char byte : c.ir.strings[i]) line("defb " + std::to_string(byte));
            line("defb 0");
        }
    }
    void run() {
        if (c.optimization == OptimizationLevel::O1) findCompilerControlledFunctions();
        for (size_t i = 0; i < c.ir.strings.size(); ++i) names["@.str" + std::to_string(i)] = "TKY_C" + std::to_string(i);
        for (size_t i = 1; i < c.symbols.size(); ++i) {
            const auto& s = c.symbols[i];
            if (s.kind == Symbol::Kind::Data) names[s.irName] = c.objectOutput && !s.privateLinkage ? "TKY_G_" + safeName(s.name) : s.storage == StorageClass::Extern ? s.name :
                "TKY_G" + std::to_string(i) + "_" + safeName(s.name);
            if (c.objectOutput && s.kind == Symbol::Kind::Function && !s.privateLinkage) names[s.irName] = "TKY_FN_" + safeName(s.name);
            if (s.kind == Symbol::Kind::Section) names[s.irName] = c.objectOutput ?
                (s.name.front() == '.' ? s.name.substr(1) : s.name) : "TKY_S" + std::to_string(i);
        }
        for (size_t i = 0; i < c.ir.globals.size(); ++i) {
            const auto& g = c.ir.globals[i];
            if (!names.count(g.name)) names[g.name] = "TKY_L" + std::to_string(i);
        }
        for (size_t i = 0; i < c.ir.functions.size(); ++i) {
            auto name = c.ir.functions[i].name;
            auto display = name.substr(1, name.find('.') == std::string::npos ? std::string::npos : name.find('.') - 1);
            if (!names.count(name)) names[name] = "TKY_F" + std::to_string(i) + "_fn_" + safeName(display);
        }
        for (auto& symbol : c.symbols) if (names.count(symbol.irName)) symbol.assemblyName = names.at(symbol.irName);
        out << (c.objectOutput ? "; TKYC relocatable assembly translation; TKYO v2.0.\n" : "; TKYC flat assembly translation; no entry point or startup code.\n");
        if (c.objectOutput) {
            for (size_t i = 1; i < c.symbols.size(); ++i) {
                const auto& symbol = c.symbols[i];
                auto* function = dynamic_cast<Function*>(symbol.declaration);
                const bool external = symbol.kind == Symbol::Kind::Data ? symbol.storage == StorageClass::Extern : function && !function->body;
                if (symbol.kind != Symbol::Kind::Data && symbol.kind != Symbol::Kind::Function) continue;
                if (external && symbol.privateLinkage) continue; // Unused private prototypes need no import.
                if (external) line("extern " + named(symbol.irName));
                else if (!symbol.privateLinkage) line("global " + named(symbol.irName));
            }
            for (const auto& function : c.ir.functions) if (function.entry) line("entry " + named(function.name));
        }
        for (const auto& g : c.ir.globals) if (g.external) out << "; extern " << named(g.name) << '\n';
        // File IDs are deterministic in the order source-bearing IR is encountered.
        for (const auto& f : c.ir.functions) for (const auto& b : f.blocks) for (const auto& ins : b.instructions)
            if (!ins.location.sourceFile.empty() && ins.location.row) files.emplace(ins.location.sourceFile, files.size());
        for (const auto& [file, id] : files) {
            std::string comment = file;
            for (auto& ch : comment) if (static_cast<unsigned char>(ch) < 32) ch = '?';
            out << "; S" << id << " = " << comment << '\n';
        }
        for (const auto& f : c.ir.functions) {
            location = f.location;
            try { planFunction(f); }
            catch (const std::runtime_error& error) { planning = nullptr; c.errors.add(location, "assembly", error.what()); }
        }
        if (c.errors.hasFailed()) return;
        FrameLayoutOptions options; options.defaultWorkingRegisters.clear(); options.bindIncomingParameters = true;
        options.useBulkRegisterSaves = c.optimization == OptimizationLevel::O1;
        options.compactSafeBulkFrames = c.optimization == OptimizationLevel::O1;
        for (const auto& [name, plan] : plans) {
            options.usedWorkingRegisters[name] = plan.modifiedRegisters;
            options.materializedValues[name] = plan.frameObjects;
        }
        frame = nullptr;
        if (!FrameLayoutPass{}.run(c, options)) return;
        if (c.optimization == OptimizationLevel::O1) {
            // Physical reuse is known only after materialization and save sets
            // have been laid out. Always retry from the valid logical plan.
            // Bound the fixed point; on oscillation retain that original plan.
            const auto logicalPlans = plans;
            bool stable = false;
            for (unsigned round = 0; round < 3; ++round) {
                auto nextPlans = logicalPlans;
                bool same = true;
                for (auto& [name, plan] : nextPlans) {
                    plan.simplifyCopies(&c.frames.at(name));
                    same &= plan.frameObjects == plans.at(name).frameObjects;
                }
                plans = std::move(nextPlans);
                for (const auto& [name, plan] : plans) options.materializedValues[name] = plan.frameObjects;
                if (same) { stable = true; break; }
                if (!FrameLayoutPass{}.run(c, options)) return;
            }
            if (!stable) {
                plans = logicalPlans;
                for (const auto& [name, plan] : plans) options.materializedValues[name] = plan.frameObjects;
                if (!FrameLayoutPass{}.run(c, options)) return;
            }
        }
        if (c.objectOutput) { emitObjectLayout(); return; }
        std::string alignment = "1";
        size_t globalAssembly = 0;
        auto align = [&]() {
            if (alignment != "1") line("resb (((($ + (" + alignment + " - 1)) / " + alignment + ") * " + alignment + ") - $)");
        };
        for (const auto& event : c.ir.layout) {
            location = event.location;
            try {
                if (event.kind == "address" || event.kind == "address_expr") line("org " + expression(event));
                else if (event.kind == "align" || event.kind == "align_expr") { alignment = expression(event); align(); }
                else if (event.kind == "section_default") { line("section TKY_DEFAULT"); }
                else if (event.kind == "section") {
                    auto id = c.lookup(0, event.symbol);
                    if (!id) fail("unknown layout section");
                    line("section " + named(c.symbols.at(id).irName));
                } else if (event.kind == "asm") {
                    // Emit directly in the source stream: no frame, register
                    // saves, alignment padding or implicit stack access.
                    inlineAssembly(event.assembly, "TKY_A" + std::to_string(globalAssembly++) + "_", false);
                } else if (event.kind == "symbol") {
                    if (!emitted.insert(event.symbol).second) fail("duplicate layout symbol");
                    align(); bool found = false;
                    for (const auto& f : c.ir.functions) if (f.name == event.symbol) { emitFunction(f); found = true; break; }
                    if (!found) for (const auto& g : c.ir.globals) if (g.name == event.symbol) {
                        label(named(g.name)); emitData(g); found = true; break;
                    }
                    if (!found) fail("layout references an unknown definition");
                } else fail("unsupported layout event '" + event.kind + "'");
            } catch (const std::runtime_error& error) { c.errors.add(location, "assembly", error.what()); }
        }
        // Hoisted nested functions absent from the layout
        // are appended after the user stream, preserving every explicit placement.
        for (const auto& f : c.ir.functions) if (!emitted.count(f.name)) {
            location = f.location;
            try { align(); emitFunction(f); }
            catch (const std::runtime_error& error) { c.errors.add(location, "assembly", error.what()); }
        }
        for (const auto& g : c.ir.globals) if (!g.external && !emitted.count(g.name)) {
            label(named(g.name)); emitData(g);
        }
        for (size_t i = 0; i < c.ir.strings.size(); ++i) {
            label(named("@.str" + std::to_string(i)));
            for (unsigned char byte : c.ir.strings[i]) line("defb " + std::to_string(byte));
            line("defb 0");
        }
    }
};
}
bool AssemblyLoweringPass::run(CompilerContext& context, std::string& output) const {
    if (context.errors.hasFailed()) return false;
    auto originalFrames = context.frames;
    Lowering lowering(context);
    try { lowering.run(); }
    catch (const std::runtime_error& error) { context.errors.add(lowering.location, "assembly", error.what()); }
    if (context.errors.hasFailed()) { context.frames = std::move(originalFrames); return false; }
    output = lowering.out.str(); return true;
}
}
