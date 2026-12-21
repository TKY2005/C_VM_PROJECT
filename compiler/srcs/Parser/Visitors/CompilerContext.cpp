#include<Visitors/Visitors.hpp>
#include<IR/IntegerMath.hpp>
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
    if (auto sequence = type.bitSequence; sequence && !sequence->resolved) {
        if (sequence->resolving) { errors.add(token, "semantic", "cyclic bitseq layout"); return type; }
        sequence->resolving = true;
        auto backing = type; backing.bitSequence.reset();
        auto definition = types.find(backing.name);
        if (backing.kind != Type::Kind::Value || (!numeric(backing) &&
            (definition == types.end() || definition->second.signature)))
            errors.add(token, "semantic", "bitseq backing storage must be a primitive or complete struct");
        else sequence->storageBytes = sizeOf(backing, token);
        uint64_t offset = 0;
        std::set<std::string> names;
        if (sequence->fields.empty()) errors.add(sequence->token, "semantic", "bitseq requires at least one field");
        for (auto& field : sequence->fields) {
            field->type = resolve(field->type, scope, field->token);
            if (!names.insert(field->name).second) errors.add(field->token, "semantic", "duplicate bitseq field: " + field->name);
            if (field->bitSize) {
                SemanticAnalysisVisitor semantic; field->bitSize->accept(semantic, *this);
                auto count = constant(*field->bitSize);
                if (!integer(field->bitSize->type) || !count || *count < 1 || *count > 32)
                    errors.add(field->token, "semantic", "bitseq field width must be an integer constant in 1..32");
                else field->bitCount = uint32_t(*count);
            } else if (!numeric(field->type)) errors.add(field->token, "semantic", "typed bitseq fields must be primitive types");
            else field->bitCount = sizeOf(field->type, field->token) * 8;
            field->bitOffset = offset; offset += field->bitCount;
        }
        if (offset > uint64_t(sequence->storageBytes) * 8)
            errors.add(sequence->token, "semantic", "bitseq fields exceed the backing type's size");
        sequence->resolving = false; sequence->resolved = true;
    }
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
    if (auto* structure = dynamic_cast<StructDefinition*>(definition.node); structure && structure->forward) {
        errors.add(token, "semantic", "incomplete struct has no storage layout: " + key); return;
    }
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
    symbol.irName = (symbol.scope == 0 || symbol.kind == Symbol::Kind::Function || symbol.kind == Symbol::Kind::Data ? "@" : "%") + symbol.name + "." + std::to_string(id);
    symbols.push_back(std::move(symbol)); symMap[key] = id; bindingTokens.emplace(key, token); return id;
}
size_t CompilerContext::declareVariable(Variable& node, size_t ownerFunction) {
    const size_t scope = node.scope;
    auto found = symMap.find({node.storage == StorageClass::Extern ? 0 : scope, node.name});
    size_t existingId = found == symMap.end() ? 0 : found->second;
    if (!existingId && node.storage == StorageClass::Extern) {
        auto imported = externalVariables.find(node.name);
        if (imported != externalVariables.end()) existingId = imported->second;
    }
    size_t id = 0;
    if (existingId) {
        id = existingId;
        auto& symbol = symbols[id];
        auto* previous = dynamic_cast<Variable*>(symbol.declaration);
        if (previous && previous->privateLinkage != node.privateLinkage) {
            errors.add(node.token, "semantic", "conflicting linkage: " + node.name); return 0;
        }
        const bool merge = previous && symbol.kind == Symbol::Kind::Data &&
            !(node.scope && node.storage == StorageClass::Automatic) &&
            (node.storage == StorageClass::Extern || symbol.storage == StorageClass::Extern ||
             (node.storage == StorageClass::Static && symbol.storage == StorageClass::Static));
        if (!merge) {
            errors.add(node.token, "semantic", "duplicate declaration: " + node.name); return 0;
        }
        auto before = resolveObjectType(previous->type, previous->initializer.get(), previous->scope, previous->token);
        auto after = resolveObjectType(node.type, node.initializer.get(), node.scope, node.token);
        auto compatibleDeclaration = [](const Type& a, const Type& b, const auto& self) -> bool {
            if (a.kind != b.kind || a.isConst != b.isConst) return false;
            if (a.kind == Type::Kind::Value) return a.name == b.name;
            if (a.kind == Type::Kind::Array && a.bound && b.bound && a.bound != b.bound) return false;
            return self(*a.element, *b.element, self);
        };
        if (!compatibleDeclaration(before, after, compatibleDeclaration)) {
            errors.add(node.token, "semantic", "conflicting declaration: " + node.name); return 0;
        }
        if ((symbol.storage == StorageClass::Static) != (node.storage == StorageClass::Static) &&
            (symbol.storage == StorageClass::Static || node.storage == StorageClass::Static)) {
            errors.add(node.token, "semantic", "conflicting storage class: " + node.name); return 0;
        }
        if (node.initializer && previous->initializer) {
            errors.add(node.token, "semantic", "duplicate initialization: " + node.name); return 0;
        }
        if (node.storage != StorageClass::Extern &&
            (symbol.storage == StorageClass::Extern || node.initializer)) {
            symbol.declaration = &node; symbol.storage = node.storage; symbol.type = after;
        } else if (symbol.type.kind == Type::Kind::Array && !symbol.type.bound && after.bound) {
            symbol.type = after; previous->type = after;
        }
    } else {
        Symbol symbol; symbol.name = node.name; symbol.scope = scope; symbol.type = node.type;
        symbol.declaration = &node; symbol.ownerFunction = ownerFunction; symbol.storage = node.storage;
        symbol.privateLinkage = node.privateLinkage || node.storage == StorageClass::Static ||
            (node.scope != 0 && node.storage != StorageClass::Extern);
        symbol.kind = node.parameter ? Symbol::Kind::Parameter :
            node.scope && node.storage == StorageClass::Automatic ? Symbol::Kind::Local : Symbol::Kind::Data;
        id = define(std::move(symbol), node.token);
    }
    if (id && node.storage == StorageClass::Extern) {
        externalVariables[node.name] = id;
        auto key = std::make_pair(node.scope, node.name);
        auto existing = symMap.find(key);
        if (existing != symMap.end() && existing->second != id) {
            errors.add(node.token, "semantic", "conflicting declaration: " + node.name); return 0;
        }
        symMap[key] = id;
        bindingTokens.emplace(key, node.token);
        if (node.scope) node.type = resolveSymbolType(id, node.token);
    }
    return id;
}
void CompilerContext::validateDefinitions() {
    for (const auto& symbol : symbols)
        if (auto* function = dynamic_cast<Function*>(symbol.declaration); function && !function->body && symbol.referenced &&
            (!objectOutput || symbol.scope || symbol.privateLinkage))
            errors.add(function->token, "semantic", "function declared but not defined: " + function->name);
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
    if (type.bitSequence) for (const auto& field : type.bitSequence->fields) if (field->type.isConst) return true;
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
    if ((target.bitSequence && integer(value)) || (value.bitSequence && numeric(target))) return true;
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
        if (op == "$") return integerSquareRoot(uint32_t(*a));
        return {};
    }
    if (op == "&&" && !*a) return 0;
    if (op == "||" && *a) return 1;
    auto b = constant(*e.operands[1]); if (!b) return {};
    if (op == "**") {
        auto value = integerPower(uint32_t(*a), uint32_t(*b));
        return value ? std::optional<int64_t>{*value} : std::nullopt;
    }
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
