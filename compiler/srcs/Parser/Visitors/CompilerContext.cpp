#include<Visitors/Visitors.hpp>
#include<Parser/Initializers.hpp>
#include<algorithm>
#include<cmath>
#include<limits>

namespace tky {
std::string CompilerContext::typeKey(size_t scope, const std::string& name) const {
    while (true) {
        auto key = std::to_string(scope) + "::" + name;
        if (types.count(key)) return key;
        if (!scope) break;
        scope = scopeParents.at(scope);
    }
    return "";
}
Type CompilerContext::resolve(Type type, size_t scope, const Token& token) {
    if (type.kind != Type::Kind::Value) {
        type.element = std::make_shared<Type>(resolve(*type.element, scope, token));
        if (type.kind == Type::Kind::Array && type.boundExpression && !type.bound) {
            auto& expression = *type.boundExpression;
            if (!resolvingBounds.insert(&expression).second) {
                errors.add(expression.token, "semantic", "cyclic array bound in sizeof"); return type;
            }
            SemanticAnalysisVisitor semantic; expression.accept(semantic, *this);
            auto value = constant(expression);
            if (!integer(expression.type) || !value || *value <= 0 || uint64_t(*value) > UINT32_MAX)
                errors.add(expression.token, "semantic", "array bound must be a positive 32-bit integer constant expression");
            else type.bound = uint32_t(*value);
            resolvingBounds.erase(&expression);
        }
        if (type.kind == Type::Kind::Array && type.element->kind == Type::Kind::Value && type.element->name == "void")
            errors.add(token, "semantic", "array elements cannot be void");
        return type;
    }
    if (isBuiltinType(type.name) || types.count(type.name) || type.name == "<error>") return type;
    auto key = typeKey(scope, type.name);
    if (key.empty()) { errors.add(token, "semantic", "unknown type: " + type.name); type.name = "<error>"; }
    else type.name = key;
    return type;
}
Type CompilerContext::resolveSymbolType(size_t id, const Token& token) {
    auto& symbol = symbols.at(id);
    auto* variable = dynamic_cast<Variable*>(symbol.declaration);
    if (!variable || symbol.kind != Symbol::Kind::Data) return symbol.type;
    if (!resolvingSymbolTypes.insert(id).second) {
        errors.add(token, "semantic", "cyclic object type in sizeof: " + symbol.name);
        Type invalid; invalid.name = "<error>"; return invalid;
    }
    variable->type = resolveObjectType(variable->type, variable->initializer.get(), variable->scope, variable->token);
    symbol.type = variable->type;
    resolvingSymbolTypes.erase(id);
    return symbol.type;
}
Type CompilerContext::resolveObjectType(Type type, const Expression* initializer, size_t scope, const Token& token) {
    type = resolve(std::move(type), scope, token);
    if (type.kind != Type::Kind::Array || type.bound || !initializer) return type;
    // Complete stored array types before storage allocation or field layout.
    // Only the outer bound is inferred; element types must have a fixed size.
    if (initializer->kind == Expression::Kind::Initializer &&
        !initializer->operands.empty() && initializer->operands.size() <= UINT32_MAX)
        type.bound = initializers::arrayBound(*type.element, *initializer, *this);
    else if (initializer->kind == Expression::Kind::String &&
             type.element->kind == Type::Kind::Value && type.element->name == "char" &&
             initializer->text.size() < UINT32_MAX)
        type.bound = uint32_t(initializer->text.size() + 1);
    return type;
}
uint32_t CompilerContext::sizeOf(const Type& type, const Token& token) {
    if (type.kind == Type::Kind::Pointer) return 4;
    if (type.kind == Type::Kind::Array) {
        if (!type.bound) { errors.add(token, "semantic", "unsized arrays cannot define storage"); return 0; }
        uint64_t size = uint64_t(sizeOf(*type.element, token)) * *type.bound;
        if (size > UINT32_MAX) { errors.add(token, "semantic", "object size exceeds the TKY address space"); return 0; }
        return uint32_t(size);
    }
    if (type.name == "char" || type.name == "bool" || type.name == "int8" || type.name == "uint8") return 1;
    if (type.name == "int16" || type.name == "uint16") return 2;
    if (type.name == "int32" || type.name == "uint32" || type.name == "float32") return 4;
    if (type.name == "<error>") return 0;
    if (types.count(type.name)) { layoutType(type.name, token); return types.at(type.name).size; }
    errors.add(token, "semantic", "type has no storage: " + type.str()); return 0;
}
void CompilerContext::layoutType(const std::string& key, const Token& token) {
    auto& definition = types.at(key);
    if (definition.resolved) return;
    if (definition.signature || dynamic_cast<FunctionPointerDefinition*>(definition.node)) {
        definition.size = 4; definition.resolved = true; return;
    }
    if (definition.resolving) { errors.add(token, "semantic", "recursive by-value struct layout: " + key); return; }
    definition.resolving = true;
    auto* structure = dynamic_cast<StructDefinition*>(definition.node);
    uint64_t offset = 0;
    if (structure) for (auto& field : structure->fields) {
        field->type = resolveObjectType(field->type, field->initializer.get(), structure->scope, field->token);
        if (definition.fields.count(field->name)) errors.add(field->token, "semantic", "duplicate field: " + field->name);
        else definition.fields[field->name] = {field->type, uint32_t(offset)};
        offset += sizeOf(field->type, field->token);
        if (offset > UINT32_MAX) { errors.add(field->token, "semantic", "struct exceeds TKY address space"); offset = 0; break; }
    }
    definition.size = uint32_t(offset); definition.resolving = false; definition.resolved = true;
}
size_t CompilerContext::lookup(size_t scope, const std::string& name) const {
    while (true) {
        auto found = symMap.find({scope, name}); if (found != symMap.end()) return found->second;
        if (!scope) return 0;
        scope = scopeParents.at(scope);
    }
}
size_t CompilerContext::define(Symbol symbol, const Token& token) {
    if (symbol.name == "__frame_bytes") {
        errors.add(token, "semantic", "__frame_bytes is reserved for freestanding assembly"); return 0;
    }
    auto key = std::make_pair(symbol.scope, symbol.name);
    if (symMap.count(key) || types.count(std::to_string(symbol.scope) + "::" + symbol.name)) {
        errors.add(token, "semantic", "duplicate declaration: " + symbol.name); return 0;
    }
    size_t id = symbols.size();
    symbol.irName = (symbol.scope == 0 || symbol.kind == Symbol::Kind::Function ? "@" : "%") + symbol.name + "." + std::to_string(id);
    symbols.push_back(std::move(symbol)); symMap[key] = id; return id;
}
std::optional<Signature> CompilerContext::signature(const Type& type) const {
    if (type.kind != Type::Kind::Value) return {};
    auto found = types.find(type.name); return found == types.end() ? std::optional<Signature>{} : found->second.signature;
}
bool CompilerContext::numeric(const Type& type) const {
    return type.kind == Type::Kind::Value && isBuiltinType(type.name) && type.name != "void";
}
bool CompilerContext::integer(const Type& type) const { return numeric(type) && type.name != "float32"; }
bool CompilerContext::scalar(const Type& type) const {
    return numeric(type) || type.kind == Type::Kind::Pointer || type.kind == Type::Kind::Array || signature(type).has_value();
}
bool CompilerContext::containsConst(const Type& type) const {
    if (type.isConst) return true;
    if (type.kind == Type::Kind::Array) return containsConst(*type.element);
    if (type.kind == Type::Kind::Value) {
        auto found = types.find(type.name);
        if (found != types.end() && !found->second.signature)
            for (const auto& field : found->second.fields) if (containsConst(field.second.first)) return true;
    }
    return false;
}
bool CompilerContext::compatible(const Type& targetType, const Type& valueType) const {
    // Object values lose their outer qualifier; pointee qualifiers stay intact.
    const Type target = targetType.unqualified(), value = valueType.unqualified();
    if (target.name == "<error>" || value.name == "<error>") return true;
    auto targetSignature = signature(target), valueSignature = signature(value);
    if (targetSignature && valueSignature) {
        if (targetSignature->interrupt != valueSignature->interrupt || targetSignature->variadic != valueSignature->variadic) return false;
        if (targetSignature->result.unqualified() != valueSignature->result.unqualified() ||
            targetSignature->parameters.size() != valueSignature->parameters.size()) return false;
        for (size_t i = 0; i < targetSignature->parameters.size(); ++i)
            if (targetSignature->parameters[i].unqualified() != valueSignature->parameters[i].unqualified()) return false;
        return true;
    }
    if (target == value || (numeric(target) && numeric(value))) return true;
    if (target.kind == Type::Kind::Pointer && (valueType.kind == Type::Kind::Array || value.kind == Type::Kind::Pointer)) {
        const Type& to = *target.element;
        const Type& from = valueType.kind == Type::Kind::Array ? *valueType.element : *value.element;
        // Add const at the immediate pointee only. In particular, T** cannot
        // become const T**, and const T* cannot become T* implicitly.
        if (from.constQualified() && !to.constQualified()) return false;
        return to.unqualified() == from.unqualified() ||
            (to.kind == Type::Kind::Value && to.name == "void") ||
            (from.kind == Type::Kind::Value && from.name == "void");
    }
    // Explicit numeric addresses and raw function addresses are part of TKYC.
    if (target.kind == Type::Kind::Pointer && (integer(value) || signature(value))) return true;
    return false;
}
std::optional<int64_t> CompilerContext::constant(Expression& e) {
    using K = Expression::Kind;
    if (e.kind == K::Sizeof) return e.sizeofBytes ? std::optional<int64_t>{*e.sizeofBytes} : std::nullopt;
    if (e.kind == K::Integer) {
        try {
            size_t used = 0; auto value = std::stoull(e.text, &used, 10);
            if (used == e.text.size() && value <= UINT32_MAX) return int64_t(value);
        } catch (...) {}
        return {};
    }
    if (e.kind == K::Name) {
        size_t id = e.symbol ? e.symbol : lookup(e.scope, e.text);
        if (id && id < symbols.size() && symbols[id].kind == Symbol::Kind::Section && symbols[id].address) return *symbols[id].address;
        return {};
    }
    if (e.kind == K::BitConcat && e.operands[0]->bitWidth && e.operands[1]->bitWidth) {
        auto left = constant(*e.operands[0]), right = constant(*e.operands[1]);
        if (!left || !right) return {};
        const auto width = *e.operands[1]->bitWidth;
        const auto mask = uint32_t((uint64_t(1) << width) - 1);
        const auto leftMask = uint32_t((uint64_t(1) << *e.operands[0]->bitWidth) - 1);
        return int64_t((width == 32 ? 0u : (uint32_t(*left) & leftMask) << width) | (uint32_t(*right) & mask));
    }
    if (e.kind == K::BitExtract && integer(e.type)) {
        auto source = constant(*e.operands[0]), low = constant(*e.operands[1]), high = constant(*e.operands[2]);
        if (!source || !low || !high || *low < 0 || *high < *low ||
            uint64_t(*high) >= sizeOf(e.type, e.token) * 8) return {};
        auto bits = (uint32_t(*source) >> *low) & uint32_t((uint64_t(1) << (*high - *low + 1)) - 1);
        if (e.type.name == "bool") return bits != 0;
        const auto width = sizeOf(e.type, e.token) * 8;
        if ((e.type.name == "int8" || e.type.name == "int16" || e.type.name == "int32") &&
            (bits & (uint32_t(1) << (width - 1)))) return int64_t(bits) - (int64_t(1) << width);
        return int64_t(bits);
    }
    if (e.kind == K::Cast && integer(e.type)) {
        auto value = constant(*e.operands[0]); if (!value) return {};
        auto name = e.type.name;
        if (name == "bool") return *value != 0;
        unsigned width = name == "char" || name == "int8" || name == "uint8" ? 8 : name == "int16" || name == "uint16" ? 16 : 32;
        uint64_t bits = uint32_t(*value) & ((uint64_t(1) << width) - 1);
        if ((name == "int8" || name == "int16" || name == "int32") && (bits & (uint64_t(1) << (width - 1))))
            return int64_t(bits) - int64_t(uint64_t(1) << width);
        return int64_t(bits);
    }
    if (e.kind != K::Unary && e.kind != K::Binary) return {};
    auto a = constant(*e.operands[0]); if (!a) return {};
    const auto& op = e.text;
    if (e.kind == K::Unary) {
        if (op == "+") return a;
        if (op == "-") return -*a;
        if (op == "~") return int64_t(uint32_t(~uint32_t(*a)));
        if (op == "!") return !*a;
        return {};
    }
    if (op == "&&" && !*a) return 0;
    if (op == "||" && *a) return 1;
    auto b = constant(*e.operands[1]); if (!b) return {};
    long double check = 0;
    if (op == "+") check = (long double)*a + *b;
    else if (op == "-") check = (long double)*a - *b;
    else if (op == "*") check = (long double)*a * *b;
    if (op == "+" || op == "-" || op == "*") {
        if (check < -int64_t(UINT32_MAX) || check > UINT32_MAX) return {};
        if (op == "+") return *a + *b;
        if (op == "-") return *a - *b;
        return *a * *b;
    }
    if (op == "/" || op == "%") { if (!*b) return {}; return op == "/" ? *a / *b : *a % *b; }
    if (op == "<<" || op == ">>") {
        if (*b < 0 || *b >= 32) return {};
        return op == "<<" ? int64_t(uint32_t(*a) << *b) : int64_t(uint32_t(*a) >> *b);
    }
    if (op == "&") return int64_t(uint32_t(*a) & uint32_t(*b));
    if (op == "|") return int64_t(uint32_t(*a) | uint32_t(*b));
    if (op == "^") return int64_t(uint32_t(*a) ^ uint32_t(*b));
    if (op == "==") return *a == *b;
    if (op == "!=") return *a != *b;
    if (op == "<") return *a < *b;
    if (op == "<=") return *a <= *b;
    if (op == ">") return *a > *b;
    if (op == ">=") return *a >= *b;
    if (op == "&&") return bool(*a) && bool(*b);
    if (op == "||") return bool(*a) || bool(*b);
    return {};
}
}
