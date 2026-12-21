#include<IR/StaticData.hpp>
#include<IR/IntegerMath.hpp>
#include<IR/Float32.hpp>
#include<IR/FloatEnvironment.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>
#include<cmath>
#include<cstring>
#include<functional>

namespace tky {
namespace {
using K = Expression::Kind;
bool floating(const Type& type) { return type.kind == Type::Kind::Value && type.name == "float32"; }
struct Constant { uint32_t bits = 0; Type type; std::string symbol; };
struct Cell { uint32_t offset, width; Constant value; };
using Object = std::vector<Cell>;
float asFloat(uint32_t bits) { float value; std::memcpy(&value, &bits, 4); return value; }
uint32_t asBits(float value) { uint32_t bits; std::memcpy(&bits, &value, 4); return bits; }
bool truth(const Constant& value) { return !value.symbol.empty() || (floating(value.type) ? (value.bits & 0x7fffffffu) != 0 : value.bits != 0); }
uint32_t normalize(uint32_t value, const Type& type) {
    if (type.kind != Type::Kind::Value) return value;
    if (type.name == "bool") return value != 0;
    if (type.name == "int8" || type.name == "uint8" || type.name == "char") {
        value &= 255; if (type.name == "int8" && (value & 128)) value |= 0xffffff00u;
    } else if (type.name == "int16" || type.name == "uint16") {
        value &= 65535; if (type.name == "int16" && (value & 32768)) value |= 0xffff0000u;
    }
    return value;
}
struct Builder {
    CompilerContext& c;
    Object data;
    std::vector<std::string> strings;
    uint64_t dataEnd = 0;
    std::map<std::string, Variable*> declarations;
    std::map<std::string, std::optional<Object>> objects;
    std::map<std::string, uint32_t> objectSizes;
    explicit Builder(CompilerContext& context) : c(context) {
        for (auto& symbol : c.symbols) if (symbol.kind == Symbol::Kind::Data &&
            symbol.storage != StorageClass::Extern && !symbol.scope)
            if (auto* variable = dynamic_cast<Variable*>(symbol.declaration)) {
                declarations.emplace(symbol.irName, variable); objectSizes.emplace(symbol.irName, symbol.size);
            }
    }
    std::vector<IRData> encode(const Object& object) const {
        std::vector<IRData> result;
        for (const auto& cell : object) {
            auto value = cell.value;
            if (value.symbol.empty()) value.bits &= cell.width == 1 ? 255u : cell.width == 2 ? 65535u : UINT32_MAX;
            result.push_back({cell.offset, cell.width, text(value)});
        }
        return result;
    }
    const std::optional<Object>& object(const std::string& name) {
        auto found = objects.find(name);
        if (found != objects.end()) return found->second;
        auto declaration = declarations.find(name);
        // A missing value also marks an active dependency. Re-entering it is a cycle.
        auto& result = objects[name];
        if (declaration == declarations.end()) return result;
        auto outer = std::move(data); data.clear();
        const auto outerEnd = dataEnd; dataEnd = 0;
        auto& variable = *declaration->second;
        if (initialize(variable.type, variable.initializer.get(), 0)) result = std::move(data);
        data = std::move(outer); dataEnd = outerEnd;
        return result;
    }
    std::optional<Constant> load(const Constant& pointer, const Type& type, const Token& token) {
        if (pointer.symbol.empty() || !c.scalar(type)) return {};
        const auto& source = object(pointer.symbol);
        if (!source) return {};
        auto size = objectSizes.find(pointer.symbol);
        if (size == objectSizes.end()) return {};
        const auto width = c.sizeOf(type, token);
        if (uint64_t(pointer.bits) + width > size->second) return {};
        uint32_t bits = 0;
        for (const auto& cell : *source) {
            if (cell.offset >= uint64_t(pointer.bits) + width || uint64_t(cell.offset) + cell.width <= pointer.bits) continue;
            if (!cell.value.symbol.empty()) {
                if (cell.offset != pointer.bits || cell.width != width) return {};
                auto value = cell.value; value.type = type; return convert(value, type);
            }
            // Read the stored representation using the VM's big-endian byte order.
            for (uint32_t byte = 0; byte < width; ++byte) {
                const auto at = pointer.bits + byte;
                if (at < cell.offset || at >= uint64_t(cell.offset) + cell.width) continue;
                const auto value = (cell.value.bits >> (8 * (cell.width - 1 - (at - cell.offset)))) & 255u;
                bits |= value << (8 * (width - 1 - byte));
            }
        }
        return Constant{normalize(bits, type), type, {}}; // Omitted static storage is zero-filled.
    }
    std::string text(const Constant& v) const {
        return v.symbol.empty() ? std::to_string(v.bits) : "(" + v.symbol + " + " + std::to_string(v.bits) + ")";
    }
    std::optional<Constant> convert(Constant v, const Type& to) {
        if (v.type.bitSequence && !c.numeric(v.type)) v.type.name = "uint32";
        if (!v.symbol.empty()) {
            if (to.name == "bool") return Constant{0, to, "(" + text(v) + "!=0)"};
            if (floating(to) || c.sizeOf(to, {}) != 4) return {};
            v.type = to; return v;
        }
        if (floating(v.type) && to.name == "bool") return Constant{uint32_t(truth(v)), to, {}};
        if (floating(v.type) != floating(to)) {
            if (floating(to)) {
                if (!c.integer(v.type)) return {};
                const int64_t n = v.type.name == "uint32" ? int64_t(v.bits) : int64_t(int32_t(v.bits));
                v.bits = float32Bits(std::to_string(n) + ".0");
            } else {
                if (!c.integer(to)) return {};
                const double n = std::trunc(double(asFloat(v.bits)));
                if (!std::isfinite(n) || (to.name == "uint32" ? n < 0 || n > UINT32_MAX : n < INT32_MIN || n > INT32_MAX)) return {};
                v.bits = n < 0 ? uint32_t(int64_t(n)) : uint32_t(n);
            }
        }
        v.type = to; v.bits = normalize(v.bits, to); return v;
    }
    Constant string(const std::string& text, const Type& type) {
        auto name = "@.str" + std::to_string(c.ir.strings.size() + strings.size()); strings.push_back(text);
        Object characters;
        for (size_t i = 0; i < text.size(); ++i) characters.push_back({uint32_t(i), 1, Constant{uint8_t(text[i]), *type.element, {}}});
        objects[name] = std::move(characters); objectSizes[name] = uint32_t(text.size() + 1);
        return {0, type, name};
    }
    std::optional<Constant> address(Expression& e) {
        if (e.kind == K::CompoundLiteral) {
            if (e.text.empty()) {
                // File-scope literals own static storage, including nested literals.
                const auto index = c.ir.globals.size();
                e.text = "@.compound" + std::to_string(index);
                c.ir.globals.push_back({e.text, e.type, c.sizeOf(e.type, e.token), {}, {}});
                c.ir.globals[index].writable = !e.type.constQualified();
                auto outer = std::move(data); data.clear();
                const auto outerEnd = dataEnd; dataEnd = 0;
                const bool initialized = initialize(e.type, e.operands[0].get(), 0);
                c.ir.globals[index].data = encode(data);
                c.ir.globals[index].staticInitialized = initialized;
                if (initialized) objects[e.text] = data;
                else objects[e.text] = {};
                objectSizes[e.text] = c.sizeOf(e.type, e.token);
                data = std::move(outer); dataEnd = outerEnd;
                if (!initialized) return {};
            }
            return Constant{0, Type::pointer(e.type), e.text};
        }
        if (e.kind == K::Name) {
            const auto& s = c.symbols.at(e.symbol);
            if (s.kind == Symbol::Kind::Data || s.kind == Symbol::Kind::Function)
                return Constant{0, Type::pointer(e.type), s.irName};
        }
        if (e.kind == K::Unary && e.text == "*") return eval(*e.operands[0]);
        if (e.kind == K::Member) {
            auto& owner = *e.operands[0]; auto base = owner.type.kind == Type::Kind::Pointer ? eval(owner) : address(owner);
            if (!base) return {};
            auto type = owner.type.kind == Type::Kind::Pointer ? *owner.type.element : owner.type;
            base->bits += c.types.at(type.name).fields.at(e.text).second; base->type = Type::pointer(e.type); return base;
        }
        if (e.kind == K::Index) {
            auto base = eval(*e.operands[0]), index = eval(*e.operands[1]);
            if (!base || !index || !index->symbol.empty()) return {};
            base->bits += index->bits * c.sizeOf(e.type, e.token); base->type = Type::pointer(e.type); return base;
        }
        return {};
    }
    std::optional<Constant> sequenceWord(Constant pointer, const Type& type, const Token& token) {
        Type byte; byte.name = "uint8";
        const auto bytes = type.bitSequence->storageBytes;
        uint32_t bits = 0;
        for (uint32_t i = bytes > 4 ? bytes - 4 : 0; i < bytes; ++i) {
            auto at = pointer; at.bits += i;
            auto part = load(at, byte, token); if (!part || !part->symbol.empty()) return {};
            bits = (bits << 8) | part->bits;
        }
        return Constant{bits, type, {}};
    }
    std::optional<Constant> eval(Expression& e) {
        if (e.kind == K::Integer || e.kind == K::Sizeof) return Constant{uint32_t(*c.constant(e)), e.type, {}};
        if (e.kind == K::Float) return Constant{float32Bits(e.text), e.type, {}};
        if (e.kind == K::String) return string(e.text, e.type);
        if (e.kind == K::Name) {
            const auto& s = c.symbols.at(e.symbol);
            if (s.kind == Symbol::Kind::Function || s.kind == Symbol::Kind::Section || e.type.kind == Type::Kind::Array)
                return Constant{0, e.type, s.irName};
            if (s.kind == Symbol::Kind::Data) {
                Constant pointer{0, Type::pointer(e.type), s.irName};
                return e.type.bitSequence && !c.numeric(e.type) ? sequenceWord(pointer, e.type, e.token) : load(pointer, e.type, e.token);
            }
            return {};
        }
        if (e.kind == K::BitField) {
            auto& owner = *e.operands[0];
            auto pointer = owner.type.kind == Type::Kind::Pointer ? eval(owner) : address(owner);
            if (!pointer) return {};
            Type byte; byte.name = "uint8"; uint32_t bits = 0;
            for (uint32_t done = 0; done < e.bitField->bitCount;) {
                auto position = e.bitField->bitOffset + done;
                auto take = std::min(8u - uint32_t(position % 8), e.bitField->bitCount - done);
                auto at = *pointer; at.bits += uint32_t(position / 8);
                auto part = load(at, byte, e.token); if (!part || !part->symbol.empty()) return {};
                auto low = 8 - uint32_t(position % 8) - take;
                bits = (bits << take) | ((part->bits >> low) & ((1u << take) - 1)); done += take;
            }
            return Constant{normalize(bits, e.type), e.type, {}};
        }
        if (e.kind == K::Member || e.kind == K::Index || (e.kind == K::Unary && e.text == "*")) {
            auto pointer = address(e); if (!pointer) return {};
            if (e.type.kind == Type::Kind::Array) { pointer->type = e.type; return pointer; }
            return e.type.bitSequence && !c.numeric(e.type) ? sequenceWord(*pointer, e.type, e.token) : load(*pointer, e.type, e.token);
        }
        if (e.kind == K::BitConcat && e.operands[0]->bitWidth && e.operands[1]->bitWidth) {
            auto left = eval(*e.operands[0]), right = eval(*e.operands[1]);
            if (!left || !right || !left->symbol.empty() || !right->symbol.empty()) return {};
            const auto width = *e.operands[1]->bitWidth;
            const auto mask = uint32_t((uint64_t(1) << width) - 1);
            const auto leftMask = uint32_t((uint64_t(1) << *e.operands[0]->bitWidth) - 1);
            return Constant{(width == 32 ? 0u : (left->bits & leftMask) << width) | (right->bits & mask), e.type, {}};
        }
        if (e.kind == K::BitExtract) {
            auto source = eval(*e.operands[0]), low = eval(*e.operands[1]), high = eval(*e.operands[2]);
            if (!source || !low || !high || !source->symbol.empty() || !low->symbol.empty() || !high->symbol.empty()) return {};
            const auto bits = c.sizeOf(e.type, e.token) * 8;
            if (low->bits > high->bits || high->bits >= bits) return {};
            auto mask = uint32_t((uint64_t(1) << (high->bits - low->bits + 1)) - 1);
            return Constant{normalize((source->bits >> low->bits) & mask, e.type), e.type, {}};
        }
        if (e.kind == K::Cast) { auto v = eval(*e.operands[0]); return v ? convert(*v, e.type) : std::optional<Constant>{}; }
        if (e.kind == K::Unary && e.text == "&") { auto v = address(*e.operands[0]); if (v) v->type = e.type; return v; }
        if (e.kind == K::Unary) {
            auto v = eval(*e.operands[0]); if (!v) return {};
            if (e.text == "!") {
                if (!v->symbol.empty()) return Constant{0, e.type, "(" + text(*v) + "==0)"};
                return Constant{uint32_t(!truth(*v)), e.type, {}};
            }
            if (!v->symbol.empty()) return e.text == "+" ? v : std::optional<Constant>{};
            v = convert(*v, e.type); if (!v) return {};
            if (e.text == "-") v->bits = floating(e.type) ? v->bits ^ 0x80000000u : 0u - v->bits;
            else if (e.text == "~") v->bits = ~v->bits;
            else if (e.text == "$") v->bits = integerSquareRoot(v->bits);
            else if (e.text != "+") return {};
            return v;
        }
        if (e.kind != K::Binary) return {};
        auto a = eval(*e.operands[0]); if (!a) return {};
        const auto& op = e.text;
        if (a->symbol.empty() && ((op == "&&" && !truth(*a)) || (op == "||" && truth(*a)))) return Constant{uint32_t(op == "||"), e.type, {}};
        auto b = eval(*e.operands[1]); if (!b) return {};
        if (op == "**") {
            if (!a->symbol.empty() || !b->symbol.empty()) return {};
            auto value = integerPower(a->bits, b->bits);
            return value ? std::optional<Constant>{Constant{*value, e.type, {}}} : std::nullopt;
        }
        if (op == "&&" || op == "||") {
            if (!a->symbol.empty() || !b->symbol.empty()) {
                const auto left = a->symbol.empty() ? std::to_string(truth(*a)) : text(*a);
                const auto right = b->symbol.empty() ? std::to_string(truth(*b)) : text(*b);
                return Constant{0, e.type, "(" + left + op + right + ")"};
            }
            return Constant{uint32_t(truth(*b)), e.type, {}};
        }
        if ((op == "==" || op == "!=") && (!a->symbol.empty() || !b->symbol.empty()))
            return Constant{0, e.type, "(" + text(*a) + op + text(*b) + ")"};
        const bool leftPointer = e.operands[0]->type.kind == Type::Kind::Pointer || e.operands[0]->type.kind == Type::Kind::Array;
        const bool rightPointer = e.operands[1]->type.kind == Type::Kind::Pointer || e.operands[1]->type.kind == Type::Kind::Array;
        if (op == "-" && leftPointer && rightPointer) {
            if (a->symbol != b->symbol) return {};
            const auto stride = c.sizeOf(*e.operands[0]->type.element, e.token); if (!stride) return {};
            return Constant{uint32_t(int64_t(int32_t(a->bits - b->bits)) / stride), e.type, {}};
        }
        if (op == "-" && !a->symbol.empty() && a->symbol == b->symbol)
            return Constant{a->bits - b->bits, e.type, {}};
        if (!a->symbol.empty() || !b->symbol.empty() || e.type.kind == Type::Kind::Pointer) {
            if (op != "+" && op != "-") return {};
            if (a->symbol.empty() && (rightPointer || !b->symbol.empty()) && op == "+") std::swap(a, b);
            if (!b->symbol.empty() || (e.operands[0]->type.kind == Type::Kind::Pointer && e.operands[1]->type.kind == Type::Kind::Pointer)) return {};
            const auto& pointer = e.operands[0]->type.kind == Type::Kind::Pointer || e.operands[0]->type.kind == Type::Kind::Array
                ? e.operands[0]->type : e.operands[1]->type;
            const uint32_t stride = pointer.element ? c.sizeOf(*pointer.element, e.token) : 1;
            a->bits += (op == "-" ? 0u - b->bits : b->bits) * stride; a->type = e.type; return a;
        }
        Type calculation; calculation.name = floating(a->type) || floating(b->type) ? "float32" :
            a->type.name == "uint32" || b->type.name == "uint32" || leftPointer || rightPointer ? "uint32" : "int32";
        if (op == "<<" || op == ">>") calculation.name = a->type.name == "uint32" ? "uint32" : "int32";
        a = convert(*a, calculation); b = convert(*b, calculation); if (!a || !b) return {};
        uint32_t result = 0;
        if (floating(calculation)) {
            // The enclosing FloatEnvironment selects nearest-even and gradual
            // underflow; volatile stores round each operation to binary32.
            volatile float x = asFloat(a->bits), y = asFloat(b->bits), z = 0;
            bool valid = true;
            if (op == "+") z = x + y; else if (op == "-") z = x - y;
            else if (op == "*") z = x * y; else if (op == "/") z = x / y;
            else if (op == "==") result = x == y; else if (op == "!=") result = x != y;
            else if (op == "<") result = x < y; else if (op == "<=") result = x <= y;
            else if (op == ">") result = x > y; else if (op == ">=") result = x >= y;
            else valid = false;
            if (floating(e.type)) result = std::isnan(z) ? 0x7fc00000u : asBits(z);
            if (!valid) return {};
        } else {
            const auto x = a->bits, y = b->bits;
            const int64_t sx = int32_t(x), sy = int32_t(y); bool sign = calculation.name == "int32";
            if (op == "+") result = x + y; else if (op == "-") result = x - y; else if (op == "*") result = x * y;
            else if (op == "/" || op == "%") {
                if (!y) return {};
                result = sign ? uint32_t(op == "/" ? sx / sy : sx % sy) : op == "/" ? x / y : x % y;
            } else if (op == "<<" || op == ">>") {
                if (y >= 32) return {};
                result = op == "<<" ? x << y : sign && sx < 0 ? ~(~x >> y) : x >> y;
            } else if (op == "&") result = x & y; else if (op == "|") result = x | y; else if (op == "^") result = x ^ y;
            else if (op == "==") result = x == y; else if (op == "!=") result = x != y;
            else if (op == "<") result = sign ? sx < sy : x < y; else if (op == "<=") result = sign ? sx <= sy : x <= y;
            else if (op == ">") result = sign ? sx > sy : x > y; else if (op == ">=") result = sign ? sx >= sy : x >= y;
            else return {};
        }
        return Constant{result, e.type, {}};
    }
    bool defaults(const Type& type, uint32_t offset) {
        if (type.kind == Type::Kind::Array) {
            // Every defaulted element must be present in the image, regardless of bound.
            if (!hasDefaults(*type.element)) return true;
            for (uint32_t i = 0; i < *type.bound; ++i) if (!defaults(*type.element, offset + i * c.sizeOf(*type.element, {}))) return false;
        } else if (type.kind == Type::Kind::Value && !c.numeric(type) && !c.signature(type)) {
            const auto& def = c.types.at(type.name); auto* structure = dynamic_cast<StructDefinition*>(def.node);
            for (const auto& field : structure->fields) {
                auto at = offset + def.fields.at(field->name).second;
                if (!initialize(field->type, field->initializer.get(), at)) return false;
            }
        }
        return true;
    }
    bool hasDefaults(const Type& type) {
        if (type.kind == Type::Kind::Array) return hasDefaults(*type.element);
        if (type.kind != Type::Kind::Value || c.numeric(type) || c.signature(type)) return false;
        const auto* s = dynamic_cast<StructDefinition*>(c.types.at(type.name).node);
        for (const auto& f : s->fields) if (f->initializer || hasDefaults(f->type)) return true;
        return false;
    }
    bool initialize(const Type& type, Expression* e, uint32_t offset) {
        if (!e) return defaults(type, offset);
        if (e->kind == K::CompoundLiteral && c.compatible(type, e->type))
            return initialize(type, e->operands[0].get(), offset);
        if ((e->kind != K::Initializer || !e->initializerBase) && offset < dataEnd) {
            const auto end = uint64_t(offset) + c.sizeOf(type, e->token);
            data.erase(std::remove_if(data.begin(), data.end(), [&](const Cell& item) {
                return item.offset < end && uint64_t(item.offset) + item.width > offset;
            }), data.end());
        }
        if (e->kind == K::Initializer) {
            if (e->initializerBase && !initialize(type, e->initializerBase.get(), offset)) return false;
            if (e->initializerZero) return true;
            if (type.kind == Type::Kind::Array) {
                for (size_t j = 0; j < e->operands.size(); ++j)
                    if (!initialize(*type.element, e->operands[j].get(), offset + e->initializerIndices.at(j) * c.sizeOf(*type.element, e->token))) return false;
                if (!e->initializerBase && hasDefaults(*type.element)) {
                    for (uint32_t i = 0; i < *type.bound; ++i)
                        if (!std::binary_search(e->initializerIndices.begin(), e->initializerIndices.end(), i) &&
                            !defaults(*type.element, offset + i * c.sizeOf(*type.element, e->token))) return false;
                }
                return true;
            }
            if (type.kind == Type::Kind::Value && !c.numeric(type) && !c.signature(type)) {
                const auto& def = c.types.at(type.name); const auto* s = dynamic_cast<StructDefinition*>(def.node);
                for (size_t i = 0; i < s->fields.size(); ++i) {
                    const auto& f = s->fields[i];
                    auto position = std::lower_bound(e->initializerIndices.begin(), e->initializerIndices.end(), uint32_t(i));
                    auto* value = position != e->initializerIndices.end() && *position == i
                        ? e->operands[size_t(position - e->initializerIndices.begin())].get() : nullptr;
                    if (!value && e->initializerBase) continue;
                    if (!initialize(f->type, value ? value : f->initializer.get(),
                                    offset + def.fields.at(f->name).second)) return false;
                }
                return true;
            }
            return e->operands.empty() || initialize(type, e->operands[0].get(), offset);
        }
        if (type.kind == Type::Kind::Array && e->kind == K::String) {
            for (size_t i = 0; i < e->text.size(); ++i) data.push_back({offset + uint32_t(i), 1, Constant{uint8_t(e->text[i]), *type.element, {}}});
            dataEnd = std::max(dataEnd, uint64_t(offset) + e->text.size());
            return true;
        }
        if (type.kind == Type::Kind::Array) return false;
        if (!c.scalar(type)) {
            if (!c.compatible(type, e->type)) return false;
            auto pointer = address(*e); if (!pointer) return false;
            const auto& source = object(pointer->symbol); if (!source) return false;
            const auto size = c.sizeOf(type, e->token);
            auto objectSize = objectSizes.find(pointer->symbol);
            if (objectSize == objectSizes.end() || uint64_t(pointer->bits) + size > objectSize->second) return false;
            for (const auto& cell : *source) if (cell.offset >= pointer->bits && uint64_t(cell.offset) + cell.width <= uint64_t(pointer->bits) + size)
                data.push_back({offset + cell.offset - pointer->bits, cell.width, cell.value});
            dataEnd = std::max(dataEnd, uint64_t(offset) + size); return true;
        }
        auto value = eval(*e); if (!value) return false;
        value = convert(*value, type); if (!value) return false;
        const auto size = c.sizeOf(type, e->token);
        data.push_back({offset, size, *value}); dataEnd = std::max(dataEnd, uint64_t(offset) + size); return true;
    }
};
}
void initializeStaticData(ParseResult&, CompilerContext& context) {
    FloatEnvironment environment;
    Builder builder{context};
    for (const auto& symbol : context.symbols) {
        auto* variable = dynamic_cast<Variable*>(symbol.declaration);
        if (symbol.kind != Symbol::Kind::Data || !variable) continue;
        IRGlobal global{symbol.irName, variable->type, symbol.size, symbol.address, symbol.section};
        global.external = symbol.storage == StorageClass::Extern;
        global.internal = symbol.privateLinkage;
        global.uninitialized = symbol.scope || !variable->initializer;
        // Runtime-initialized block statics need writable storage even when const.
        global.writable = symbol.scope || !variable->type.constQualified();
        if (!global.external && symbol.scope) global.staticInitialized = true; // Zero-filled; guarded initialization is in the function.
        else if (!global.external) {
            const auto& data = builder.object(symbol.irName);
            if (data) {
                global.staticInitialized = true; global.data = builder.encode(*data);
                if (std::any_of(global.data.begin(), global.data.end(), [](const IRData& item) { return item.value != "0"; }))
                    global.uninitialized = false;
            }
            else context.errors.add(variable->initializer ? variable->initializer->token : variable->token, "semantic",
                "global initializer must be a constant expression representable in static storage (nonconstant or cyclic dependency)");
        }
        context.ir.globals.push_back(std::move(global));
    }
    for (auto& string : builder.strings) context.ir.strings.push_back(std::move(string));
}
}
