#include<Visitors/Visitors.hpp>
#include<IR/StaticData.hpp>
#include<stdexcept>
#include<functional>
#include<algorithm>

namespace tky {
namespace {
using K = Expression::Kind;
Type word() { Type type; type.name = "int32"; return type; }
Type bitWord() { Type type; type.name = "uint32"; return type; }
bool isVoid(const Type& type) { return type.kind == Type::Kind::Value && type.name == "void"; }
bool hasDefaults(const Type& type, CompilerContext& c) {
    if (type.kind == Type::Kind::Array) return hasDefaults(*type.element, c);
    if (type.kind != Type::Kind::Value) return false;
    auto found = c.types.find(type.name);
    if (found == c.types.end() || found->second.signature) return false;
    auto* structure = dynamic_cast<StructDefinition*>(found->second.node);
    for (const auto& field : structure->fields) if (field->initializer || hasDefaults(field->type, c)) return true;
    return false;
}
Type decay(const Type& type) { return type.kind == Type::Kind::Array ? Type::pointer(*type.element) : type; }
Type arithmetic(const Type& a, const Type& b) {
    Type type = word();
    if (a.name == "float32" || b.name == "float32") type.name = "float32";
    else if (a.name == "uint32" || b.name == "uint32") type.name = "uint32";
    return type;
}
}
std::string IRGeneratorVisitor::label() { return "bb" + std::to_string(nextLabel++); }
void IRGeneratorVisitor::start(const std::string& name) {
    function->blocks.push_back({name, {}, false}); blockIndex = function->blocks.size() - 1;
}
std::string IRGeneratorVisitor::emit(const std::string& opcode, const Type& type,
                                    std::vector<std::string> operands, const Token& token, bool hasValue) {
    auto& block = function->blocks.at(blockIndex);
    if (block.terminated) throw std::logic_error("IR emission after a terminator");
    std::string result = hasValue ? "%v" + std::to_string(nextValue++) : "";
    block.instructions.push_back({result, opcode, type, std::move(operands), token}); return result;
}
void IRGeneratorVisitor::jump(const std::string& target, const Token& token) {
    if (function->blocks[blockIndex].terminated) return;
    emit("br", {}, {target}, token, false); function->blocks[blockIndex].terminated = true;
}
void IRGeneratorVisitor::branch(const std::string& test, const std::string& yes, const std::string& no, const Token& token) {
    emit("br_if", word(), {test, yes, no}, token, false); function->blocks[blockIndex].terminated = true;
}
std::string IRGeneratorVisitor::convert(std::string value, const Type& from, const Type& to, const Token& token) {
    Type source = decay(from), target = decay(to);
    if (source.str(false) == target.str(false)) return value;
    Type byte; byte.name = "uint8";
    if (source.kind == Type::Kind::Value && source.bitSequence && !isBuiltinType(source.name)) {
        const auto bytes = source.bitSequence->storageBytes;
        std::string bits = "0";
        for (uint32_t i = bytes > 4 ? bytes - 4 : 0; i < bytes; ++i) {
            auto part = emit("extract", byte, {value, std::to_string(i)}, token);
            part = convert(part, byte, bitWord(), token);
            bits = emit("binary.<<", bitWord(), {bits, "8"}, token);
            bits = emit("binary.|", bitWord(), {bits, part}, token);
        }
        return convert(bits, bitWord(), target, token);
    }
    if (target.kind == Type::Kind::Value && target.bitSequence && !isBuiltinType(target.name)) {
        value = convert(value, source, bitWord(), token);
        const auto bytes = target.bitSequence->storageBytes;
        auto pointer = allocate(target, bytes, token);
        if (bytes > 4) emit("zero", target, {pointer, std::to_string(bytes)}, token, false);
        for (uint32_t i = bytes > 4 ? bytes - 4 : 0; i < bytes; ++i) {
            auto part = value;
            if (bytes - i > 1) part = emit("binary.>>", bitWord(), {part, std::to_string((bytes - i - 1) * 8)}, token);
            part = convert(part, bitWord(), byte, token);
            auto at = emit("field_addr", Type::pointer(byte), {pointer, std::to_string(i)}, token);
            emit("store", byte, {part, at}, token, false);
        }
        return emit("load", target, {pointer}, token);
    }
    return emit("cast<" + source.str(false) + ">", target, {value}, token);
}
std::string IRGeneratorVisitor::allocate(const Type& type, uint32_t bytes, const Token& token) {
    auto pointer = "%v" + std::to_string(nextValue++);
    IRInstruction allocation{pointer, "alloca", type, {std::to_string(bytes)}, token};
    auto& entry = function->blocks.front().instructions;
    auto after = std::find_if(entry.begin(), entry.end(), [](const IRInstruction& ins) { return ins.opcode != "alloca"; });
    entry.insert(after, std::move(allocation)); return pointer;
}
IRGeneratorVisitor::PackedTarget IRGeneratorVisitor::packedTarget(Expression& e, CompilerContext& c) {
    auto& owner = *e.operands[0];
    PackedTarget target; target.backing = owner.type.kind == Type::Kind::Pointer ? *owner.type.element : owner.type;
    target.field = e.type.unqualified(); target.offset = e.bitField->bitOffset; target.count = e.bitField->bitCount;
    target.bytes = target.backing.bitSequence->storageBytes; target.primitive = c.numeric(target.backing);
    if (owner.type.kind == Type::Kind::Pointer) target.pointer = value(owner, c);
    else if (owner.addressable) target.pointer = address(owner, c);
    else {
        auto object = value(owner, c);
        if (target.primitive) {
            target.pointer = allocate(target.backing, target.bytes, e.token);
            emit("store", target.backing, {object, target.pointer}, e.token, false);
        } else target.pointer = emit("materialize", Type::pointer(target.backing), {object}, e.token);
    }
    return target;
}
std::string IRGeneratorVisitor::readPacked(const PackedTarget& target, const Token& token) {
    std::string bits;
    if (target.primitive) {
        Type storage; storage.name = target.bytes == 1 ? "uint8" : target.bytes == 2 ? "uint16" : "uint32";
        bits = convert(emit("load", storage, {target.pointer}, token), storage, bitWord(), token);
        auto low = target.bytes * 8 - target.offset - target.count;
        if (low) bits = emit("binary.>>", bitWord(), {bits, std::to_string(low)}, token);
        if (target.count < 32) bits = emit("binary.&", bitWord(), {bits, std::to_string((uint64_t(1) << target.count) - 1)}, token);
    } else {
        Type byte; byte.name = "uint8"; bits = "0";
        for (uint32_t done = 0; done < target.count;) {
            auto position = target.offset + done;
            auto take = std::min(8u - uint32_t(position % 8), target.count - done);
            auto at = emit("field_addr", Type::pointer(byte), {target.pointer, std::to_string(position / 8)}, token);
            auto part = convert(emit("load", byte, {at}, token), byte, bitWord(), token);
            auto low = 8 - uint32_t(position % 8) - take;
            if (low) part = emit("binary.>>", bitWord(), {part, std::to_string(low)}, token);
            part = emit("binary.&", bitWord(), {part, std::to_string((1u << take) - 1)}, token);
            bits = emit("binary.<<", bitWord(), {bits, std::to_string(take)}, token);
            bits = emit("binary.|", bitWord(), {bits, part}, token); done += take;
        }
    }
    return bitConvert(bits, bitWord(), target.field, token);
}
std::string IRGeneratorVisitor::writePacked(const PackedTarget& target, std::string replacement, const Token& token) {
    auto bits = bitConvert(replacement, target.field, bitWord(), token);
    auto mask = uint32_t((uint64_t(1) << target.count) - 1);
    if (target.count < 32) bits = emit("binary.&", bitWord(), {bits, std::to_string(mask)}, token);
    if (target.primitive) {
        BitTarget range; range.pointer = target.pointer;
        range.type.name = target.bytes == 1 ? "uint8" : target.bytes == 2 ? "uint16" : "uint32";
        const auto low = unsigned(target.bytes * 8 - target.offset - target.count);
        range.low = std::to_string(low); range.mask = std::to_string(mask); range.positionedMask = std::to_string(mask << low);
        range.fullWidth = target.count == target.bytes * 8;
        storeBits(range, convert(bits, bitWord(), range.type, token), token);
    } else {
        Type byte; byte.name = "uint8";
        for (uint32_t done = 0; done < target.count;) {
            auto position = target.offset + done;
            auto take = std::min(8u - uint32_t(position % 8), target.count - done);
            auto low = 8 - uint32_t(position % 8) - take;
            auto part = bits;
            auto sourceLow = target.count - done - take;
            if (sourceLow) part = emit("binary.>>", bitWord(), {part, std::to_string(sourceLow)}, token);
            part = emit("binary.&", bitWord(), {part, std::to_string((1u << take) - 1)}, token);
            if (low) part = emit("binary.<<", bitWord(), {part, std::to_string(low)}, token);
            auto at = emit("field_addr", Type::pointer(byte), {target.pointer, std::to_string(position / 8)}, token);
            auto current = convert(emit("load", byte, {at}, token), byte, bitWord(), token);
            current = emit("binary.&", bitWord(), {current, std::to_string(255u ^ (((1u << take) - 1) << low))}, token);
            current = emit("binary.|", bitWord(), {current, part}, token);
            emit("store", byte, {convert(current, bitWord(), byte, token), at}, token, false); done += take;
        }
    }
    return bitConvert(bits, bitWord(), target.field, token);
}
std::string IRGeneratorVisitor::bitConvert(std::string value, const Type& from, const Type& to, const Token& token) {
    if ((from.name == "float32") != (to.name == "float32")) return emit("bitcast", to, {value}, token);
    return convert(value, from, to, token);
}
IRGeneratorVisitor::BitValue IRGeneratorVisitor::bitExtraction(Expression& e, CompilerContext& c, bool raw) {
    auto& source = *e.operands[0];
    auto extracted = value(source, c);
    auto low = value(*e.operands[1], c), high = value(*e.operands[2], c);
    auto lo = c.constant(*e.operands[1]), hi = c.constant(*e.operands[2]);
    std::string width = e.bitWidth ? std::to_string(*e.bitWidth) : "";
    if (lo && hi && *lo == 0 && *hi == c.sizeOf(e.type, e.token) * 8 - 1 && !raw) return {extracted, width};
    extracted = bitConvert(extracted, source.type, bitWord(), e.token);
    low = lo ? std::to_string(*lo) : convert(low, e.operands[1]->type, bitWord(), e.token);
    high = hi ? std::to_string(*hi) : convert(high, e.operands[2]->type, bitWord(), e.token);
    // Width uses the captured bounds, never a second evaluation of a bound.
    if (raw && width.empty()) {
        width = emit("binary.-", bitWord(), {high, low}, e.token);
        width = emit("binary.+", bitWord(), {width, "1"}, e.token);
    }
    if (low != "0") extracted = emit("binary.>>", bitWord(), {extracted, low}, e.token);
    std::string mask;
    if (hi && *hi == 31) mask = "4294967295";
    else if (lo && hi) mask = std::to_string(uint32_t((uint64_t(1) << (*hi - *lo + 1)) - 1));
    else {
        auto count = raw ? emit("binary.-", bitWord(), {"32", width}, e.token) :
            emit("binary.-", bitWord(), {"31", high}, e.token);
        if (!raw) count = emit("binary.+", bitWord(), {count, low}, e.token);
        mask = emit("binary.>>", bitWord(), {"4294967295", count}, e.token);
    }
    if (mask != "4294967295") extracted = emit("binary.&", bitWord(), {extracted, mask}, e.token);
    return {raw ? extracted : bitConvert(extracted, bitWord(), e.type, e.token), width};
}
IRGeneratorVisitor::BitValue IRGeneratorVisitor::concatOperand(Expression& e, CompilerContext& c, bool widthNeeded) {
    if (e.kind == K::BitField) {
        auto bits = bitConvert(value(e, c), e.type, bitWord(), e.token);
        if (*e.bitWidth < 32) bits = emit("binary.&", bitWord(), {bits, std::to_string((uint64_t(1) << *e.bitWidth) - 1)}, e.token);
        return {bits, std::to_string(*e.bitWidth)};
    }
    if (e.kind == K::BitExtract) return bitExtraction(e, c, true);
    if (e.kind == K::BitConcat) return concatenate(e, c, widthNeeded);
    return {convert(value(e, c), e.type, bitWord(), e.token), std::to_string(*e.bitWidth)};
}
IRGeneratorVisitor::BitValue IRGeneratorVisitor::concatenate(Expression& e, CompilerContext& c, bool widthNeeded) {
    auto left = concatOperand(*e.operands[0], c, widthNeeded && !e.bitWidth);
    auto right = concatOperand(*e.operands[1], c, true);
    // A full-width right operand discards the left payload, but not its effects.
    auto result = right.first;
    if (right.second != "32") {
        auto shifted = emit("binary.<<", bitWord(), {left.first, right.second}, e.token);
        result = emit("binary.|", bitWord(), {shifted, right.first}, e.token);
    }
    std::string width;
    if (e.bitWidth) width = std::to_string(*e.bitWidth);
    else if (widthNeeded) {
        if (left.second == "32" || right.second == "32") width = "32";
        else {
            auto total = emit("binary.+", bitWord(), {left.second, right.second}, e.token);
            auto over = emit("compare.><uint32>", word(), {total, "32"}, e.token);
            auto previous = function->blocks[blockIndex].label, small = label(), merge = label();
            branch(over, merge, small, e.token);
            start(small); jump(merge, e.token); start(merge);
            width = emit("phi", bitWord(), {"[32, " + previous + "]", "[" + total + ", " + small + "]"}, e.token);
        }
    }
    return {result, width};
}
IRGeneratorVisitor::BitTarget IRGeneratorVisitor::bitTarget(Expression& e, CompilerContext& c) {
    BitTarget target;
    target.type = e.type;
    target.pointer = address(*e.operands[0], c);
    // Capture the target and both bounds once, before evaluating the RHS.
    auto low = value(*e.operands[1], c), high = value(*e.operands[2], c);
    auto lo = c.constant(*e.operands[1]), hi = c.constant(*e.operands[2]);
    target.low = lo ? std::to_string(*lo) : convert(low, e.operands[1]->type, bitWord(), e.token);
    if (lo && hi) {
        const auto mask = uint32_t((uint64_t(1) << (*hi - *lo + 1)) - 1);
        target.mask = std::to_string(mask);
        target.positionedMask = std::to_string(mask << *lo);
        target.fullWidth = *lo == 0 && *hi == c.sizeOf(e.type, e.token) * 8 - 1;
    } else {
        high = hi ? std::to_string(*hi) : convert(high, e.operands[2]->type, bitWord(), e.token);
        auto count = emit("binary.-", bitWord(), {"31", high}, e.token);
        count = emit("binary.+", bitWord(), {count, target.low}, e.token);
        target.mask = emit("binary.>>", bitWord(), {"4294967295", count}, e.token);
        target.positionedMask = target.low == "0" ? target.mask : emit("binary.<<", bitWord(), {target.mask, target.low}, e.token);
    }
    return target;
}
std::string IRGeneratorVisitor::extractBits(const BitTarget& target, std::string current, const Token& token) {
    if (target.fullWidth) return current;
    current = bitConvert(current, target.type, bitWord(), token);
    if (target.low != "0") current = emit("binary.>>", bitWord(), {current, target.low}, token);
    if (target.mask != "4294967295") current = emit("binary.&", bitWord(), {current, target.mask}, token);
    return bitConvert(current, bitWord(), target.type, token);
}
std::string IRGeneratorVisitor::storeBits(const BitTarget& target, std::string replacement, const Token& token, std::string current) {
    if (target.fullWidth) {
        emit("store", target.type, {replacement, target.pointer}, token, false); return replacement;
    }
    auto payload = bitConvert(replacement, target.type, bitWord(), token);
    if (target.mask != "4294967295") payload = emit("binary.&", bitWord(), {payload, target.mask}, token);
    auto positioned = target.low == "0" ? payload : emit("binary.<<", bitWord(), {payload, target.low}, token);
    // Read after RHS effects, preserving any changes it made outside the range.
    if (current.empty()) current = emit("load", target.type, {target.pointer}, token);
    current = bitConvert(current, target.type, bitWord(), token);
    auto inverse = target.positionedMask[0] == '%' ? emit("bit_not", bitWord(), {target.positionedMask}, token) :
        std::to_string(~uint32_t(std::stoull(target.positionedMask)));
    current = emit("binary.&", bitWord(), {current, inverse}, token);
    current = emit("binary.|", bitWord(), {current, positioned}, token);
    current = bitConvert(current, bitWord(), target.type, token);
    emit("store", target.type, {current, target.pointer}, token, false);
    return bitConvert(payload, bitWord(), target.type, token);
}
std::string IRGeneratorVisitor::address(Expression& e, CompilerContext& c) {
    if (e.kind == K::CompoundLiteral) return literal(e, c);
    if (e.kind == K::Name) return c.symbols.at(e.symbol).irName;
    if (e.kind == K::Unary && e.text == "*") return value(*e.operands[0], c);
    if (e.kind == K::Index) {
        auto base = value(*e.operands[0], c); auto index = value(*e.operands[1], c);
        index = convert(index, e.operands[1]->type, word(), e.token);
        return emit("element_addr", Type::pointer(e.type), {base, index, std::to_string(c.sizeOf(e.type, e.token))}, e.token);
    }
    if (e.kind == K::Member) {
        auto& owner = *e.operands[0];
        Type base = owner.type.kind == Type::Kind::Pointer ? *owner.type.element : owner.type;
        auto pointer = owner.type.kind == Type::Kind::Pointer ? value(owner, c) : address(owner, c);
        auto offset = c.types.at(base.name).fields.at(e.text).second;
        return emit("field_addr", Type::pointer(e.type), {pointer, std::to_string(offset)}, e.token);
    }
    throw std::logic_error("non-addressable expression reached IR generator");
}
std::string IRGeneratorVisitor::literal(Expression& e, CompilerContext& c) {
    if (staticInitializer) {
        const auto pointer = "@.static_literal" + std::to_string(c.ir.globals.size());
        IRGlobal global{pointer, e.type, c.sizeOf(e.type, e.token), {}, {}, true}; global.internal = true;
        c.ir.globals.push_back(std::move(global));
        initialize(pointer, e.type, e.kind == K::CompoundLiteral ? *e.operands[0] : e, c);
        return pointer;
    }
    // Fixed caller-frame storage, even for a literal evaluated repeatedly in a loop.
    auto pointer = "%v" + std::to_string(nextValue++);
    IRInstruction allocation {pointer, "alloca", e.type, {std::to_string(c.sizeOf(e.type, e.token))}, e.token};
    auto& entry = function->blocks.front().instructions;
    auto afterAllocations = std::find_if(entry.begin(), entry.end(), [](const IRInstruction& ins) { return ins.opcode != "alloca"; });
    entry.insert(afterAllocations, std::move(allocation));
    initialize(pointer, e.type, e.kind == K::CompoundLiteral ? *e.operands[0] : e, c);
    return pointer;
}
std::string IRGeneratorVisitor::value(Expression& e, CompilerContext& c) {
    if (e.kind == K::Sizeof) return std::to_string(*e.sizeofBytes);
    if (e.kind == K::CompoundLiteral) return emit("load", e.type, {literal(e, c)}, e.token);
    if (e.kind == K::Initializer) {
        if (e.type.kind != Type::Kind::Array || !e.type.bound)
            throw std::logic_error("untyped inline initializer reached IR generator");
        return literal(e, c);
    }
    if (e.kind == K::Integer || e.kind == K::Float) return e.text;
    if (e.kind == K::String) {
        size_t id = c.ir.strings.size(); c.ir.strings.push_back(e.text); return "@.str" + std::to_string(id);
    }
    if (e.kind == K::Name) {
        auto& symbol = c.symbols.at(e.symbol);
        if (symbol.kind == Symbol::Kind::Section) return emit("section_addr", word(), {symbol.irName}, e.token);
        if (symbol.kind == Symbol::Kind::Function || e.type.kind == Type::Kind::Array) return symbol.irName;
        return emit("load", e.type, {symbol.irName}, e.token);
    }
    if (e.kind == K::BitExtract) return bitExtraction(e, c).first;
    if (e.kind == K::BitConcat) return concatenate(e, c, false).first;
    if (e.kind == K::BitField) return readPacked(packedTarget(e, c), e.token);
    if (e.kind == K::Index || e.kind == K::Member) {
        if (!e.addressable && e.kind == K::Member) {
            auto aggregate = value(*e.operands[0], c);
            auto offset = c.types.at(e.operands[0]->type.name).fields.at(e.text).second;
            auto extracted = emit("extract", e.type, {aggregate, std::to_string(offset)}, e.token);
            if (e.type.kind == Type::Kind::Array) return emit("materialize", Type::pointer(e.type), {extracted}, e.token);
            return extracted;
        }
        auto pointer = address(e, c);
        return e.type.kind == Type::Kind::Array ? pointer : emit("load", e.type, {pointer}, e.token);
    }
    if (e.kind == K::Cast) {
        auto v = value(*e.operands[0], c);
        return isVoid(e.type) ? "" : convert(v, e.operands[0]->type, e.type, e.token);
    }
    if (e.kind == K::Placement) {
        auto pointer = value(*e.operands[0], c), string = value(*e.operands[1], c);
        emit("copy_string", e.type, {pointer, string, std::to_string(e.operands[1]->text.size() + 1)}, e.token, false); return pointer;
    }
    if (e.kind == K::Call) {
        auto callee = value(*e.operands[0], c); std::vector<std::string> args {callee};
        auto signature = c.signature(e.operands[0]->type);
        std::vector<IRCallArgument> callArguments;
        const size_t fixed = signature ? signature->parameters.size() : e.operands.size() - 1;
        const bool variadic = signature && signature->variadic;
        Type slot; slot.name = "uint32";
        const auto tailType = Type::pointer(slot);
        std::string tail = "0";
        if (variadic && e.operands.size() - 1 > fixed) {
            // One pack per call site and activation, initialized only when executed.
            // Keeping it in the fixed frame makes nested calls and recursion safe.
            auto array = Type::array(slot, uint32_t(e.operands.size() - 1 - fixed));
            tail = "%v" + std::to_string(nextValue++);
            IRInstruction allocation {tail, "alloca", array, {std::to_string(c.sizeOf(array, e.token))}, e.token};
            auto& entry = function->blocks.front().instructions;
            auto after = std::find_if(entry.begin(), entry.end(), [](const IRInstruction& ins) { return ins.opcode != "alloca"; });
            entry.insert(after, std::move(allocation));
        }
        for (size_t i = 1; i < e.operands.size(); ++i) {
            auto argument = value(*e.operands[i], c);
            auto type = decay(e.operands[i]->type).unqualified();
            if (variadic && i > fixed) {
                // Widen narrow numbers; write floats/pointers in their own type so
                // their bits are preserved without a numeric float-to-word cast.
                if (c.integer(type)) {
                    argument = convert(argument, type, slot, e.operands[i]->token);
                    type = slot;
                }
                auto target = emit("element_addr", Type::pointer(type),
                    {tail, std::to_string(i - fixed - 1), "4"}, e.token);
                emit("store", type, {argument, target}, e.token, false);
                continue;
            }
            if (signature) {
                type = signature->parameters[i - 1];
                argument = convert(argument, e.operands[i]->type, type, e.token);
            }
            callArguments.push_back({type, argument});
            args.push_back(type.str() + " " + argument);
        }
        if (variadic) {
            callArguments.push_back({tailType, tail});
            args.push_back(tailType.str() + " " + tail);
        }
        auto result = emit(signature ? "call" : "call_raw", e.type, std::move(args), e.token, !isVoid(e.type));
        function->blocks[blockIndex].instructions.back().callArguments = std::move(callArguments);
        return result;
    }
    if (e.kind == K::Unary) {
        auto& operand = *e.operands[0];
        if (e.text == "&") return address(operand, c);
        if (e.text == "*") {
            auto pointer = value(operand, c);
            if (c.signature(operand.type)) return pointer;
            return e.type.kind == Type::Kind::Array ? pointer : emit("load", e.type, {pointer}, e.token);
        }
        auto v = value(operand, c);
        if (e.text == "!") return emit("logical_not<" + decay(operand.type).str(false) + ">", word(), {v}, e.token);
        v = convert(v, operand.type, e.type, e.token);
        return e.text == "+" ? v : emit(e.text == "$" ? "sqrt" : e.text == "-" ? "neg" : "bit_not", e.type, {v}, e.token);
    }
    if (e.kind == K::Update) {
        if (e.operands[0]->kind == K::BitField) {
            auto target = packedTarget(*e.operands[0], c);
            auto old = readPacked(target, e.token);
            auto updated = emit(e.text == "++" ? "add" : "sub", e.type,
                {old, e.type.name == "float32" ? "1.0" : "1"}, e.token);
            updated = writePacked(target, updated, e.token);
            return e.postfix ? old : updated;
        }
        if (e.operands[0]->kind == K::BitExtract) {
            auto target = bitTarget(*e.operands[0], c);
            auto current = emit("load", target.type, {target.pointer}, e.token);
            auto old = extractBits(target, current, e.token);
            auto updated = emit(e.text == "++" ? "add" : "sub", e.type,
                {old, e.type.name == "float32" ? "1.0" : "1"}, e.token);
            updated = storeBits(target, updated, e.token, current);
            return e.postfix ? old : updated;
        }
        auto pointer = address(*e.operands[0], c); auto old = emit("load", e.type, {pointer}, e.token);
        std::string updated;
        if (e.type.kind == Type::Kind::Pointer)
            updated = emit("element_addr", e.type, {old, e.text == "++" ? "1" : "-1", std::to_string(c.sizeOf(*e.type.element, e.token))}, e.token);
        else updated = emit(e.text == "++" ? "add" : "sub", e.type,
                            {old, e.type.name == "float32" ? "1.0" : "1"}, e.token);
        emit("store", e.type, {updated, pointer}, e.token, false); return e.postfix ? old : updated;
    }
    if (e.kind == K::Assignment) {
        auto& target = *e.operands[0]; auto& source = *e.operands[1];
        if (target.kind == K::BitField) {
            auto packed = packedTarget(target, c);
            std::string old;
            if (e.text != "=") old = readPacked(packed, e.token);
            auto replacement = value(source, c);
            if (e.text != "=") {
                auto op = e.text.substr(0, e.text.size() - 1);
                auto operationType = op == "**" ? bitWord() : arithmetic(e.type, op == "<<" || op == ">>" ? word() : source.type);
                old = convert(old, e.type, operationType, e.token);
                replacement = convert(replacement, source.type, operationType, e.token);
                replacement = emit(op == "**" ? "pow" : "binary." + op, operationType, {old, replacement}, e.token);
                replacement = convert(replacement, operationType, e.type, e.token);
            } else replacement = convert(replacement, source.type, e.type, e.token);
            return writePacked(packed, replacement, e.token);
        }
        if (target.kind == K::BitExtract) {
            auto range = bitTarget(target, c);
            std::string old;
            if (e.text != "=") old = extractBits(range, emit("load", e.type, {range.pointer}, e.token), e.token);
            auto replacement = value(source, c);
            if (e.text != "=") {
                auto op = e.text.substr(0, e.text.size() - 1);
                Type operationType = op == "**" ? bitWord() : arithmetic(e.type, op == "<<" || op == ">>" ? word() : source.type);
                old = convert(old, e.type, operationType, e.token);
                replacement = convert(replacement, source.type, operationType, e.token);
                replacement = emit(op == "**" ? "pow" : "binary." + op, operationType, {old, replacement}, e.token);
                replacement = convert(replacement, operationType, e.type, e.token);
            } else replacement = convert(replacement, source.type, e.type, e.token);
            return storeBits(range, replacement, e.token);
        }
        auto pointer = address(target, c);
        // Keep a single evaluation of side-effecting targets such as a[i++].
        std::string old;
        if (e.text != "=") old = emit("load", e.type, {pointer}, e.token);
        auto v = value(source, c);
        if (e.text == "=" && source.kind == K::String && target.type.kind == Type::Kind::Value && target.type.name == "char") {
            emit("copy_string", Type::pointer(target.type), {pointer, v, std::to_string(source.text.size() + 1)}, e.token, false);
            return emit("load", target.type, {pointer}, e.token);
        }
        if (e.text != "=") {
            auto op = e.text.substr(0, e.text.size() - 1);
            if (target.type.kind == Type::Kind::Pointer) {
                v = convert(v, source.type, word(), e.token);
                if (op == "-") v = emit("neg", word(), {v}, e.token);
                v = emit("element_addr", target.type, {old, v, std::to_string(c.sizeOf(*target.type.element, e.token))}, e.token);
            } else {
                Type operationType = op == "**" ? bitWord() : arithmetic(target.type, op == "<<" || op == ">>" ? word() : source.type);
                old = convert(old, target.type, operationType, e.token); v = convert(v, source.type, operationType, e.token);
                v = emit(op == "**" ? "pow" : "binary." + op, operationType, {old, v}, e.token); v = convert(v, operationType, target.type, e.token);
            }
        } else v = convert(v, source.type, target.type, e.token);
        emit("store", target.type, {v, pointer}, e.token, false); return v;
    }
    if (e.kind == K::Binary) {
        auto& a = *e.operands[0]; auto& b = *e.operands[1];
        auto left = value(a, c);
        if (e.text == "&&" || e.text == "||") {
            auto leftBlock = function->blocks[blockIndex].label, rhs = label(), merge = label();
            auto test = emit("truth<" + decay(a.type).str(false) + ">", word(), {left}, e.token);
            branch(test, e.text == "&&" ? rhs : merge, e.text == "&&" ? merge : rhs, e.token);
            start(rhs); auto right = value(b, c);
            auto boolean = emit("truth<" + decay(b.type).str(false) + ">", word(), {right}, e.token);
            auto rightBlock = function->blocks[blockIndex].label; jump(merge, e.token); start(merge);
            return emit("phi", word(), {"[" + std::string(e.text == "&&" ? "0" : "1") + ", " + leftBlock + "]", "[" + boolean + ", " + rightBlock + "]"}, e.token);
        }
        auto right = value(b, c); Type at = decay(a.type), bt = decay(b.type);
        if (e.text == "**") {
            left = convert(left, at, e.type, e.token); right = convert(right, bt, e.type, e.token);
            return emit("pow", e.type, {left, right}, e.token);
        }
        if ((e.text == "+" || e.text == "-") && (at.kind == Type::Kind::Pointer || bt.kind == Type::Kind::Pointer)) {
            if (at.kind == Type::Kind::Pointer && bt.kind == Type::Kind::Pointer)
                return emit("pointer_diff", word(), {left, right, std::to_string(c.sizeOf(*at.element, e.token))}, e.token);
            auto pointer = at.kind == Type::Kind::Pointer ? left : right;
            auto index = at.kind == Type::Kind::Pointer ? right : left;
            index = convert(index, at.kind == Type::Kind::Pointer ? bt : at, word(), e.token);
            if (e.text == "-") index = emit("neg", word(), {index}, e.token);
            return emit("element_addr", e.type, {pointer, index, std::to_string(c.sizeOf(*e.type.element, e.token))}, e.token);
        }
        bool comparison = e.text == "==" || e.text == "!=" || e.text == "<" || e.text == "<=" || e.text == ">" || e.text == ">=";
        Type operationType = (c.numeric(at) && c.numeric(bt)) ? arithmetic(at, e.text == "<<" || e.text == ">>" ? word() : bt) : at;
        left = convert(left, at, operationType, e.token); right = convert(right, bt, operationType, e.token);
        return emit((comparison ? "compare." : "binary.") + e.text + (comparison ? "<" + operationType.str(false) + ">" : ""),
                    comparison ? word() : operationType, {left, right}, e.token);
    }
    throw std::logic_error("initializer used as an IR value");
}
void IRGeneratorVisitor::defaults(const std::string& pointer, const Type& type, const Token& token, CompilerContext& c, uint32_t begin, std::optional<uint32_t> end) {
    if (!hasDefaults(type, c)) return;
    if (type.kind == Type::Kind::Array) {
        if (!type.bound || begin >= end.value_or(*type.bound)) return;
        Type countType; countType.name = "uint32";
        auto previous = function->blocks[blockIndex].label, test = label(), body = label(), exit = label();
        jump(test, token); start(test);
        size_t phiBlock = blockIndex, phiIndex = function->blocks[blockIndex].instructions.size();
        auto index = emit("phi", countType, {"[" + std::to_string(begin) + ", " + previous + "]", ""}, token);
        auto condition = emit("compare.<<uint32>", word(), {index, std::to_string(end.value_or(*type.bound))}, token);
        branch(condition, body, exit, token); start(body);
        auto element = emit("element_addr", Type::pointer(*type.element), {pointer, index, std::to_string(c.sizeOf(*type.element, token))}, token);
        defaults(element, *type.element, token, c);
        auto next = emit("binary.+", countType, {index, "1"}, token); auto tail = function->blocks[blockIndex].label;
        jump(test, token);
        function->blocks[phiBlock].instructions[phiIndex].operands[1] = "[" + next + ", " + tail + "]";
        start(exit); return;
    }
    auto& definition = c.types.at(type.name); auto* structure = dynamic_cast<StructDefinition*>(definition.node);
    for (auto& field : structure->fields) {
        if (!field->initializer && !hasDefaults(field->type, c)) continue;
        auto target = emit("field_addr", Type::pointer(field->type), {pointer, std::to_string(definition.fields.at(field->name).second)}, token);
        if (field->initializer) initialize(target, field->type, *field->initializer, c);
        else defaults(target, field->type, token, c);
    }
}
void IRGeneratorVisitor::initialize(const std::string& pointer, const Type& type, Expression& init, CompilerContext& c) {
    if (init.kind == K::Initializer) {
        if (init.initializerBase) initialize(pointer, type, *init.initializerBase, c);
        else emit("zero", type, {pointer, std::to_string(c.sizeOf(type, init.token))}, init.token, false);
        if (init.initializerZero) return;
        if (type.kind == Type::Kind::Array) {
            uint32_t begin = 0;
            for (size_t j = 0; j < init.operands.size(); ++j) {
                auto i = init.initializerIndices.at(j);
                if (!init.initializerBase) defaults(pointer, type, init.token, c, begin, i);
                auto element = emit("element_addr", Type::pointer(*type.element), {pointer, std::to_string(i), std::to_string(c.sizeOf(*type.element, init.token))}, init.token);
                initialize(element, *type.element, *init.operands[j], c); begin = i + 1;
            }
            if (!init.initializerBase) defaults(pointer, type, init.token, c, begin);
        } else if (auto found = c.types.find(type.name); type.kind == Type::Kind::Value && found != c.types.end() && !found->second.signature) {
            auto* definition = dynamic_cast<StructDefinition*>(found->second.node);
            for (size_t j = 0; j < init.operands.size(); ++j) {
                auto i = init.initializerIndices.at(j);
                auto& field = *definition->fields[i];
                auto offset = found->second.fields.at(field.name).second;
                auto target = emit("field_addr", Type::pointer(field.type), {pointer, std::to_string(offset)}, init.token);
                initialize(target, field.type, *init.operands[j], c);
            }
            // Omitted fields retain explicit defaults after zero initialization.
            for (size_t i = 0; !init.initializerBase && i < definition->fields.size(); ++i) {
                if (std::binary_search(init.initializerIndices.begin(), init.initializerIndices.end(), uint32_t(i))) continue;
                auto& field = *definition->fields[i];
                if (field.initializer || hasDefaults(field.type, c)) {
                    auto target = emit("field_addr", Type::pointer(field.type), {pointer, std::to_string(found->second.fields.at(field.name).second)}, init.token);
                    if (field.initializer) initialize(target, field.type, *field.initializer, c);
                    else defaults(target, field.type, init.token, c);
                }
            }
        } else if (!init.operands.empty()) initialize(pointer, type, *init.operands[0], c);
    } else if (init.kind == K::String && type.kind == Type::Kind::Array) {
        auto string = value(init, c); emit("zero", type, {pointer, std::to_string(c.sizeOf(type, init.token))}, init.token, false);
        emit("copy_string", Type::pointer(*type.element), {pointer, string, std::to_string(init.text.size() + 1)}, init.token, false);
    } else {
        auto v = value(init, c); v = convert(v, init.type, type, init.token); emit("store", type, {v, pointer}, init.token, false);
    }
}
void IRGeneratorVisitor::generate(ParseResult& tree, CompilerContext& c) {
    for (const auto& [name, definition] : c.types) {
        std::string text = "type " + name + " = ";
        if (definition.signature) {
            text += "funcptr " + definition.signature->result.str() + "(";
            for (size_t i = 0; i < definition.signature->parameters.size(); ++i) {
                if (i) text += ", ";
                text += definition.signature->parameters[i].str();
            }
            if (definition.signature->variadic) text += (definition.signature->parameters.empty() ? "" : ", ") + std::string("...");
            text += ")";
        } else {
            auto* structure = dynamic_cast<StructDefinition*>(definition.node);
            if (structure->forward) { c.ir.typeDefinitions.push_back(text + "struct incomplete"); continue; }
            text += "struct size " + std::to_string(definition.size) + " {";
            for (auto& field : structure->fields) {
                auto info = definition.fields.at(field->name);
                text += " " + field->name + ": " + info.first.str() + " offset " + std::to_string(info.second) + ";";
            }
            text += " }";
        }
        c.ir.typeDefinitions.push_back(std::move(text));
    }
    initializeStaticData(tree, c);
    if (c.errors.hasFailed()) return;
    std::function<void(ParseObject&)> generateFunctions = [&](ParseObject& n) {
        if (auto* f = dynamic_cast<Function*>(&n); f && f->body) { f->accept(*this, c); generateFunctions(*f->body); }
        if (auto* b = dynamic_cast<Block*>(&n)) for (auto& child : b->statements) generateFunctions(*child);
        if (auto* s = dynamic_cast<Statement*>(&n)) {
            if (s->initializer) generateFunctions(*s->initializer);
            if (s->body) generateFunctions(*s->body);
            if (s->alternative) generateFunctions(*s->alternative);
            for (auto& clause : s->cases) generateFunctions(*clause);
        }
    };
    for (auto& node : tree.declarations) generateFunctions(*node);
}
std::any IRGeneratorVisitor::visit(Expression& e, CompilerContext& c) { return value(e, c); }
std::any IRGeneratorVisitor::visit(Variable& node, CompilerContext& c) {
    const auto& symbol = c.symbols.at(node.symbol);
    if (node.storage == StorageClass::Extern || symbol.declaration != &node) return true;
    auto pointer = symbol.irName;
    if (node.storage == StorageClass::Static) {
        if (!node.initializer && !hasDefaults(node.type, c)) return true;
        Type guardType; guardType.name = "uint8";
        const auto guard = "@.guard" + std::to_string(node.symbol);
        IRGlobal global{guard, guardType, 1, {}, {}, true}; global.internal = true;
        c.ir.globals.push_back(std::move(global));
        const auto ready = emit("load", guardType, {guard}, node.token);
        const auto init = label(), done = label();
        branch(ready, done, init, node.token); start(init);
        const bool outer = staticInitializer; staticInitializer = true;
        if (node.initializer) initialize(pointer, node.type, *node.initializer, c);
        else defaults(pointer, node.type, node.token, c);
        staticInitializer = outer;
        emit("store", guardType, {"1", guard}, node.token, false);
        jump(done, node.token); start(done); return true;
    }
    if (node.initializer) initialize(pointer, node.type, *node.initializer, c);
    else defaults(pointer, node.type, node.token, c);
    return true;
}
std::any IRGeneratorVisitor::visit(Function& node, CompilerContext& c) {
    if (!node.body) return true;
    if (function) return true; // Nested definitions are emitted separately, never inline.
    c.ir.functions.push_back({c.symbols.at(node.symbol).irName, node.returnType, {}, {}});
    function = &c.ir.functions.back(); function->location = node.token; start("entry");
    function->mode = node.mode;
    function->entry = node.entry;
    for (size_t i = 0; i < node.parameters.size(); ++i) {
        function->parameters.push_back({"%arg" + std::to_string(i), node.parameters[i]->type});
        function->parameterLocals.push_back(c.symbols.at(node.parameters[i]->symbol).irName);
    }
    for (const auto& symbol : c.symbols) {
        if (symbol.kind != Symbol::Kind::Local && symbol.kind != Symbol::Kind::Parameter) continue;
        if (symbol.ownerFunction != node.symbol) continue;
        emit("alloca", symbol.type, {std::to_string(symbol.size)}, symbol.declaration->token, false);
        function->blocks[blockIndex].instructions.back().result = symbol.irName;
    }
    for (size_t i = 0; i < node.parameters.size(); ++i) {
        auto& parameter = *node.parameters[i];
        emit("store", parameter.type, {"%arg" + std::to_string(i), c.symbols.at(parameter.symbol).irName}, parameter.token, false);
    }
    node.body->accept(*this, c);
    if (!function->blocks[blockIndex].terminated) {
        if (isVoid(node.returnType) && node.mode != FunctionMode::Freestanding) emit("ret", {}, {}, node.token, false);
        else emit("unreachable", {}, {}, node.token, false);
        function->blocks[blockIndex].terminated = true;
    }
    function = nullptr; return true;
}
std::any IRGeneratorVisitor::visit(Block& node, CompilerContext& c) {
    for (auto& statement : node.statements) {
        if (function->blocks[blockIndex].terminated) break;
        statement->accept(*this, c);
    }
    return true;
}
std::any IRGeneratorVisitor::visit(Statement& node, CompilerContext& c) {
    using S = Statement::Kind;
    if (node.kind == S::Assembly) {
        emit(node.assemblyFallsThrough ? "asm" : "asm_exit", {}, {}, node.token, false);
        function->blocks[blockIndex].instructions.back().assembly = node.assemblyPlan;
        if (!node.assemblyFallsThrough) function->blocks[blockIndex].terminated = true;
    } else if (node.kind == S::Return) {
        std::vector<std::string> operands;
        if (node.expression) operands.push_back(convert(value(*node.expression, c), node.expression->type, function->returnType, node.token));
        emit("ret", function->returnType, std::move(operands), node.token, false);
        function->blocks[blockIndex].terminated = true;
    } else if (node.kind == S::Break) jump(breakTargets.back(), node.token);
    else if (node.kind == S::Expression) {
        if (node.expression) value(*node.expression, c);
        for (auto& expression : node.updates) value(*expression, c);
    } else if (node.kind == S::If) {
        auto yes = label(), no = label(), merge = label(); auto test = value(*node.expression, c);
        test = emit("truth<" + decay(node.expression->type).str(false) + ">", word(), {test}, node.token);
        branch(test, yes, no, node.token);
        start(yes); node.body->accept(*this, c); jump(merge, node.token);
        start(no); if (node.alternative) node.alternative->accept(*this, c); jump(merge, node.token); start(merge);
    } else if (node.kind == S::For || node.kind == S::While) {
        if (node.initializer) node.initializer->accept(*this, c);
        auto testLabel = label(), body = label(), update = label(), exit = label(); jump(testLabel, node.token); start(testLabel);
        if (node.expression) {
            auto test = value(*node.expression, c); test = emit("truth<" + decay(node.expression->type).str(false) + ">", word(), {test}, node.token);
            branch(test, body, exit, node.token);
        } else jump(body, node.token);
        start(body); breakTargets.push_back(exit); node.body->accept(*this, c); breakTargets.pop_back(); jump(update, node.token);
        start(update); for (auto& expression : node.updates) value(*expression, c);
        jump(testLabel, node.token); start(exit);
    } else if (node.kind == S::Switch) {
        auto control = value(*node.expression, c), exit = label(); std::vector<std::string> labels;
        for (size_t i = 0; i < node.cases.size(); ++i) labels.push_back(label());
        std::vector<std::string> operands {control, exit};
        for (size_t i = 0; i < node.cases.size(); ++i) {
            if (node.cases[i]->expression) { operands.push_back(std::to_string(*c.constant(*node.cases[i]->expression))); operands.push_back(labels[i]); }
            else operands[1] = labels[i];
        }
        emit("switch", node.expression->type, operands, node.token, false); function->blocks[blockIndex].terminated = true;
        breakTargets.push_back(exit);
        for (size_t i = 0; i < node.cases.size(); ++i) {
            start(labels[i]); node.cases[i]->body->accept(*this, c);
            jump(i + 1 < labels.size() ? labels[i + 1] : exit, node.token);
        }
        breakTargets.pop_back(); start(exit);
    }
    return true;
}
}
