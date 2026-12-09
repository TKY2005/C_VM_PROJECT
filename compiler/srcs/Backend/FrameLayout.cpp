#include<Backend/FrameLayout.hpp>
#include<Visitors/Visitors.hpp>
#include<IR/Optimizer.hpp>
#include<algorithm>
#include<limits>
#include<set>
#include<stdexcept>

namespace tky {
namespace {
struct FrameFailure {};
constexpr uint64_t maxOffset = uint64_t(std::numeric_limits<int32_t>::max());
const std::vector<std::string> workingRegisters {"eax", "ebx", "ecx", "edx", "eex", "efx", "si", "di"};
bool isVoid(const Type& type) { return type.kind == Type::Kind::Value && type.name == "void"; }

class FrameBuilder {
    public:
    CompilerContext& context;
    const IRFunction& function;
    FrameLayout frame;
    uint64_t cursor = 0;
    std::set<std::string> parameterCopies;
    bool bindIncomingParameters;
    bool useBulkRegisterSaves;
    bool compactSafeBulkFrames;
    const std::set<std::string>* materializedValues;
    FrameBuilder(CompilerContext& context, const IRFunction& function, bool bindIncomingParameters,
                 const std::set<std::string>* materializedValues, bool bulkSaves, bool compactSaves) :
        context(context), function(function), bindIncomingParameters(bindIncomingParameters), useBulkRegisterSaves(bulkSaves), compactSafeBulkFrames(compactSaves), materializedValues(materializedValues) {
        frame.functionName = function.name; frame.epilogueLabel = function.name + ".epilogue";
        frame.mode = function.mode;
    }
    [[noreturn]] void fail(const Token& token, const std::string& message) {
        context.errors.add(token, "frame layout", function.name + ": " + message); throw FrameFailure{};
    }
    uint32_t sizeOf(const Type& type, const Token& token) {
        if (isVoid(type)) fail(token, "void has no frame storage");
        auto before = context.errors.errors.size();
        auto size = context.sizeOf(type, token);
        if (before != context.errors.errors.size()) throw FrameFailure{};
        return size;
    }
    uint32_t roundSlot(uint64_t size, const Token& token) {
        // Even an empty object gets a distinct address; its ABI payload remains size zero.
        uint64_t result = ((std::max(uint64_t(1), size) + 3) / 4) * 4;
        if (result > maxOffset) fail(token, "slot exceeds signed 32-bit frame displacement range");
        return uint32_t(result);
    }
    bool aggregate(const Type& type) const {
        if (type.kind == Type::Kind::Array) return true;
        if (type.kind != Type::Kind::Value) return false;
        auto found = context.types.find(type.name);
        return found != context.types.end() && !found->second.signature;
    }
    ArgumentExtension extension(const Type& type) const {
        if (aggregate(type)) return ArgumentExtension::AggregateCopy;
        if (type.kind != Type::Kind::Value) return ArgumentExtension::None;
        if (type.name == "int8" || type.name == "int16") return ArgumentExtension::Sign;
        if (type.name == "uint8" || type.name == "uint16" || type.name == "char") return ArgumentExtension::Zero;
        if (type.name == "bool") return ArgumentExtension::Boolean;
        if (type.name == "float32") return ArgumentExtension::FloatBits;
        return ArgumentExtension::None;
    }
    FrameArgument argument(const std::string& name, const Type& type, const Token& token) {
        if (type.kind == Type::Kind::Array) fail(token, "array arguments must decay to pointers before frame layout");
        FrameArgument result; result.name = name; result.type = type; result.valueSize = sizeOf(type, token);
        result.extension = extension(type); result.slotSize = aggregate(type) ? roundSlot(result.valueSize, token) : 4;
        return result;
    }
    FrameReturn returnInfo(const Type& type, const Token& token) {
        FrameReturn result; result.type = type;
        if (isVoid(type)) return result;
        if (type.kind == Type::Kind::Array) fail(token, "functions cannot return arrays");
        result.size = sizeOf(type, token); result.extension = extension(type);
        result.kind = aggregate(type) ? ReturnKind::Indirect : ReturnKind::Register;
        if (result.kind == ReturnKind::Register) result.registerName = "eax";
        return result;
    }
    uint32_t placeArguments(std::vector<FrameArgument>& arguments, uint32_t base, const Token& token) {
        uint64_t offset = base;
        for (size_t i = arguments.size(); i > 0; --i) {
            auto& argument = arguments[i - 1];
            if (offset + argument.slotSize > maxOffset) fail(token, "arguments exceed signed 32-bit frame displacement range");
            argument.offset = int32_t(offset);
            auto lane = argument.extension != ArgumentExtension::AggregateCopy && argument.valueSize < 4 ? 4 - argument.valueSize : 0;
            argument.valueOffset = int32_t(offset + lane);
            offset += argument.slotSize;
        }
        return uint32_t(offset - base);
    }
    void allocate(const std::string& name, const Type& type, FrameSlotKind kind, uint32_t size, const Token& token) {
        if (name.empty() || frame.slotIndices.count(name)) fail(token, "duplicate or empty frame slot: " + name);
        uint32_t allocation = roundSlot(size, token);
        if (cursor + allocation > maxOffset) fail(token, "frame exceeds signed 32-bit displacement range");
        cursor += allocation;
        frame.slotIndices[name] = frame.slots.size();
        frame.slots.push_back({name, type, kind, -int32_t(cursor), size, allocation, token});
    }
    void parameters() {
        frame.result = returnInfo(function.returnType, function.location);
        if (!function.parameterLocals.empty() && function.parameterLocals.size() != function.parameters.size())
            fail(function.location, "parameter/local binding count mismatch");
        std::set<std::string> names;
        for (size_t i = 0; i < function.parameters.size(); ++i) {
            const auto& parameter = function.parameters[i];
            if (parameter.first.empty() || !names.insert(parameter.first).second) fail(function.location, "duplicate or empty parameter name");
            auto location = argument(parameter.first, parameter.second, function.location);
            if (!function.parameterLocals.empty()) {
                location.localCopy = function.parameterLocals[i];
                if (!location.localCopy.empty() && !parameterCopies.insert(location.localCopy).second)
                    fail(function.location, "duplicate parameter local binding");
            }
            frame.parameters.push_back(std::move(location));
        }
        frame.incomingArgumentBytes = placeArguments(frame.parameters, FrameLayout::firstArgumentOffset, function.location);
        if (frame.result.kind == ReturnKind::Indirect) {
            uint64_t offset = FrameLayout::firstArgumentOffset + uint64_t(frame.incomingArgumentBytes);
            if (offset + 4 > maxOffset) fail(function.location, "hidden result argument exceeds signed 32-bit displacement range");
            frame.result.bufferPointerOffset = int32_t(offset); frame.incomingArgumentBytes += 4;
        }
    }
    void savedRegisters(const std::vector<std::string>& used) {
        std::set<std::string> unique;
        for (const auto& reg : used) {
            if (std::find(workingRegisters.begin(), workingRegisters.end(), reg) == workingRegisters.end())
                fail(function.location, "invalid working register: " + reg);
            unique.insert(reg);
        }
        size_t count = 0; for (const auto& reg : unique) count += reg != "eax";
        frame.bulkRegisterSave = useBulkRegisterSaves && count > 3;
        frame.compactBulkSave = frame.bulkRegisterSave && compactSafeBulkFrames;
        for (const auto& b : function.blocks) for (const auto& i : b.instructions)
            if (i.opcode == "asm" || i.opcode == "asm_exit" || i.opcode == "call" || i.opcode == "call_raw") frame.compactBulkSave = false;
        if (frame.bulkRegisterSave) cursor = frame.compactBulkSave ? FrameLayout::bulkRegisterBytes : FrameLayout::bulkSaveBytes;
        for (size_t k = 1; k < workingRegisters.size(); ++k) if (unique.count(workingRegisters[k])) {
            if (!frame.bulkRegisterSave) cursor += 4;
            frame.savedRegisters.push_back({workingRegisters[k], -int32_t(frame.bulkRegisterSave ? 4 * (k + 1) : cursor)});
        }
        frame.savedRegisterBytes = uint32_t(cursor);
    }
    void storage() {
        std::set<std::string> results;
        for (const auto& parameter : function.parameters) results.insert(parameter.first);
        for (const auto& block : function.blocks) for (const auto& ins : block.instructions) {
            if (!ins.result.empty() && !results.insert(ins.result).second) fail(ins.location, "duplicate IR result: " + ins.result);
            if (ins.opcode != "alloca") continue;
            auto size = sizeOf(ins.type, ins.location);
            if (ins.operands.size() != 1 || ins.operands[0] != std::to_string(size))
                fail(ins.location, "alloca size does not match its type");
            if (bindIncomingParameters && parameterCopies.count(ins.result)) {
                const auto& parameter = *std::find_if(frame.parameters.begin(), frame.parameters.end(),
                    [&](const FrameArgument& p) { return p.localCopy == ins.result; });
                frame.slotIndices[ins.result] = frame.slots.size();
                frame.slots.push_back({ins.result, ins.type, FrameSlotKind::Parameter, parameter.valueOffset, size, 0, ins.location});
            } else allocate(ins.result, ins.type, parameterCopies.count(ins.result) ? FrameSlotKind::ParameterCopy : FrameSlotKind::Local,
                            size, ins.location);
        }
        for (const auto& parameter : frame.parameters) if (!parameter.localCopy.empty()) {
            auto* slot = frame.findSlot(parameter.localCopy);
            if (!slot || slot->type != parameter.type) fail(function.location, "parameter local binding must name an alloca of the same type");
        }
        uint32_t phiSize = 0; Type phiType; Token phiToken;
        for (const auto& block : function.blocks) for (const auto& ins : block.instructions) {
            if (ins.opcode == "alloca") continue;
            if (ins.result.empty()) {
                if (ins.opcode == "materialize" || ins.opcode == "phi") fail(ins.location, ins.opcode + " requires an IR result");
                continue;
            }
            auto valueSize = sizeOf(ins.type, ins.location);
            uint32_t storageSize = aggregate(ins.type) ? valueSize : 4;
            auto kind = (ins.opcode == "call" || ins.opcode == "call_raw") && aggregate(ins.type)
                ? FrameSlotKind::ReturnBuffer : FrameSlotKind::Temporary;
            if (!materializedValues || materializedValues->count(ins.result) || kind != FrameSlotKind::Temporary ||
                ins.opcode == "materialize")
                allocate(ins.result, ins.type, kind, storageSize, ins.location);
            if (ins.opcode == "materialize") {
                if (ins.type.kind != Type::Kind::Pointer || !ins.type.element) fail(ins.location, "materialize requires a pointer result");
                auto objectName = ins.result + "$object";
                allocate(objectName, *ins.type.element, FrameSlotKind::Materialized, sizeOf(*ins.type.element, ins.location), ins.location);
                frame.materializedObjects[ins.result] = objectName;
            }
            if (ins.opcode == "phi" && (!materializedValues || materializedValues->count("$phi.copy")) &&
                (!frame.phiScratch || storageSize > phiSize)) {
                frame.phiScratch = "$phi.copy"; phiSize = storageSize; phiType = ins.type; phiToken = ins.location;
            }
        }
        if (frame.phiScratch) allocate(*frame.phiScratch, phiType, FrameSlotKind::PhiScratch, phiSize, phiToken);
        reuseTemporarySlots();
        frame.frameBytes = uint32_t(cursor); frame.allocationBytes = frame.frameBytes - frame.savedRegisterBytes;
    }
    void reuseTemporarySlots() {
        if (context.optimization != OptimizationLevel::O1 || function.mode != FunctionMode::Normal) return;
        std::set<std::string> edgeValues;
        for (const auto& b : function.blocks) for (const auto& i : b.instructions) {
            if (i.opcode == "asm" || i.opcode == "asm_exit") return;
            if (i.opcode == "phi") {
                edgeValues.insert(i.result);
                for (const auto& v : irValueUses(i)) edgeValues.insert(v);
            }
        }
        IRLiveness live(function);
        struct Group { int32_t offset; std::set<std::string> members; };
        std::vector<Group> groups;
        cursor = frame.savedRegisterBytes;
        for (auto& slot : frame.slots) {
            if (!slot.allocationSize) continue; // Incoming parameter payload.
            bool reusable = slot.kind == FrameSlotKind::Temporary && slot.allocationSize == 4 &&
                context.scalar(slot.type) && !edgeValues.count(slot.name);
            if (reusable) {
                auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& g) {
                    for (const auto& name : g.members) if (live.interference[slot.name].count(name)) return false;
                    return true;
                });
                if (group != groups.end()) { slot.offset = group->offset; group->members.insert(slot.name); continue; }
            }
            cursor += slot.allocationSize; slot.offset = -int32_t(cursor);
            if (reusable) groups.push_back({slot.offset, {slot.name}});
        }
    }
    void calls() {
        for (size_t b = 0; b < function.blocks.size(); ++b) {
            const auto& block = function.blocks[b];
            for (size_t i = 0; i < block.instructions.size(); ++i) {
                const auto& ins = block.instructions[i];
                if (ins.opcode != "call" && ins.opcode != "call_raw") continue;
                if (ins.operands.empty() || ins.operands[0].empty() || ins.callArguments.size() + 1 != ins.operands.size())
                    fail(ins.location, "call requires structured argument metadata");
                FrameCall call; call.blockIndex = b; call.instructionIndex = i; call.callee = ins.operands[0];
                call.raw = ins.opcode == "call_raw"; call.result = returnInfo(ins.type, ins.location);
                if (call.raw && call.result.kind == ReturnKind::Indirect) fail(ins.location, "aggregate returns require a typed call");
                if ((call.result.kind == ReturnKind::Void) != ins.result.empty()) fail(ins.location, "call result does not match its return type");
                for (const auto& arg : ins.callArguments) {
                    if (arg.value.empty()) fail(ins.location, "call argument has an empty value");
                    call.arguments.push_back(argument(arg.value, arg.type, ins.location));
                }
                call.cleanupBytes = placeArguments(call.arguments, 0, ins.location);
                // The same argument block must fit at bp+8 in the receiving frame.
                if (uint64_t(call.cleanupBytes) + FrameLayout::firstArgumentOffset > maxOffset)
                    fail(ins.location, "outgoing arguments exceed signed 32-bit displacement range");
                if (call.result.kind == ReturnKind::Indirect) {
                    if (uint64_t(call.cleanupBytes) + FrameLayout::firstArgumentOffset + 4 > maxOffset)
                        fail(ins.location, "hidden result argument exceeds signed 32-bit displacement range");
                    call.resultBuffer = ins.result; call.resultPointerOffset = call.cleanupBytes; call.cleanupBytes += 4;
                }
                frame.maxOutgoingArgumentBytes = std::max(frame.maxOutgoingArgumentBytes, call.cleanupBytes);
                frame.calls.push_back(std::move(call));
            }
        }
    }
    FrameLayout build(const std::vector<std::string>& registers) {
        parameters();
        if (function.mode == FunctionMode::Normal) savedRegisters(registers);
        storage(); calls(); return std::move(frame);
    }
};
}

const FrameSlot* FrameLayout::findSlot(const std::string& name) const {
    auto found = slotIndices.find(name); return found == slotIndices.end() ? nullptr : &slots.at(found->second);
}
const char* argumentExtensionName(ArgumentExtension extension) {
    switch (extension) {
        case ArgumentExtension::None: return "none";
        case ArgumentExtension::Sign: return "sign";
        case ArgumentExtension::Zero: return "zero";
        case ArgumentExtension::Boolean: return "bool";
        case ArgumentExtension::FloatBits: return "float-bits";
        case ArgumentExtension::AggregateCopy: return "aggregate-copy";
    }
    return "unknown";
}
const char* frameSlotKindName(FrameSlotKind kind) {
    switch (kind) {
        case FrameSlotKind::ParameterCopy: return "parameter-copy";
        case FrameSlotKind::Parameter: return "parameter";
        case FrameSlotKind::Local: return "local";
        case FrameSlotKind::Temporary: return "temporary";
        case FrameSlotKind::ReturnBuffer: return "return-buffer";
        case FrameSlotKind::Materialized: return "materialized";
        case FrameSlotKind::PhiScratch: return "phi-scratch";
    }
    return "unknown";
}
void FrameLayout::print(std::ostream& out) const {
    out << "frame " << functionName << " align=" << alignment << " below-bp=" << frameBytes
        << " saved=" << savedRegisterBytes << " allocate=" << allocationBytes
        << " incoming=" << incomingArgumentBytes << " max-outgoing=" << maxOutgoingArgumentBytes << '\n';
    if (mode == FunctionMode::Interrupt)
        out << "  __interrupt: bp+0 saved-bp; bp+4 flags; bp+8 cs; bp+12 saved-pc; epilogue=" << epilogueLabel << '\n';
    else if (mode == FunctionMode::Freestanding)
        out << "  __freestanding: manual frame and exit; __frame_bytes=" << allocationBytes << "; canonical bp+0 saved-bp; bp+4 return-address\n";
    else out << "  bp+0 saved-bp; bp+4 return-address; epilogue=" << epilogueLabel << '\n';
    if (bulkRegisterSave)
        out << "  bulk-save pshall/popall: 44 register bytes; " << (compactBulkSave ? "balanced leaf; " : "saved-sp bp-48; ")
            << "return-eax bp-4; segments bp-36/-40/-44\n";
    out << "  return " << result.type.str();
    if (result.kind == ReturnKind::Register) out << " in " << result.registerName << " extension=" << argumentExtensionName(result.extension);
    if (result.kind == ReturnKind::Indirect) out << " via pointer at bp+" << *result.bufferPointerOffset;
    out << '\n';
    for (const auto& arg : parameters) {
        out << "  argument " << arg.name << " : " << arg.type.str() << " bp+" << arg.offset << " payload-bp+" << arg.valueOffset
            << " size=" << arg.valueSize << " slot=" << arg.slotSize << " extension=" << argumentExtensionName(arg.extension);
        if (!arg.localCopy.empty()) out << " local=" << arg.localCopy;
        out << '\n';
    }
    for (const auto& saved : savedRegisters) out << "  save " << saved.name << " bp" << saved.offset << '\n';
    for (const auto& slot : slots) out << "  " << frameSlotKindName(slot.kind) << ' ' << slot.name << " : " << slot.type.str()
        << " bp" << (slot.offset >= 0 ? "+" : "") << slot.offset << " size=" << slot.size << " reserved=" << slot.allocationSize << '\n';
    for (const auto& call : calls) {
        out << "  " << (call.raw ? "call_raw " : "call ") << call.callee << " block=" << call.blockIndex << " instruction=" << call.instructionIndex
            << " cleanup=" << call.cleanupBytes;
        if (!call.resultBuffer.empty()) out << " result-buffer=" << call.resultBuffer << " hidden-sp+" << *call.resultPointerOffset;
        out << '\n';
        for (const auto& arg : call.arguments) out << "    " << arg.name << " : " << arg.type.str() << " sp+" << arg.offset
            << " size=" << arg.valueSize << " slot=" << arg.slotSize << " extension=" << argumentExtensionName(arg.extension) << '\n';
    }
}
bool FrameLayoutPass::run(CompilerContext& context, const FrameLayoutOptions& options) const {
    context.frames.clear();
    if (context.errors.hasFailed()) return false;
    std::set<std::string> functionNames;
    for (const auto& function : context.ir.functions) {
        if (function.name.empty() || !functionNames.insert(function.name).second)
            context.errors.add(function.location, "frame layout", "duplicate or empty IR function name");
    }
    for (const auto& [name, registers] : options.usedWorkingRegisters) {
        (void)registers;
        if (!functionNames.count(name)) context.errors.add({}, "frame layout", "register usage names an unknown function: " + name);
    }
    for (const auto& [name, values] : options.materializedValues) {
        (void)values;
        if (!functionNames.count(name)) context.errors.add({}, "frame layout", "materialized values name an unknown function: " + name);
    }
    if (context.errors.hasFailed()) return false;
    std::map<std::string, FrameLayout> layouts;
    for (const auto& function : context.ir.functions) {
        try {
            auto found = options.usedWorkingRegisters.find(function.name);
            auto values = options.materializedValues.find(function.name);
            auto frame = FrameBuilder(context, function, options.bindIncomingParameters,
                values == options.materializedValues.end() ? nullptr : &values->second, options.useBulkRegisterSaves, options.compactSafeBulkFrames).build(
                found == options.usedWorkingRegisters.end() ? options.defaultWorkingRegisters : found->second);
            layouts.emplace(function.name, std::move(frame));
        } catch (const FrameFailure&) { /* Keep checking independent functions. */ }
    }
    if (context.errors.hasFailed()) return false;
    context.frames = std::move(layouts); return true;
}
}
