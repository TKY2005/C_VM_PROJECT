#include<Parser/Initializers.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>

namespace tky::initializers {
StructDefinition* structure(const Type& type, CompilerContext& c) {
    auto found = c.types.find(type.name);
    return type.kind == Type::Kind::Value && found != c.types.end()
        ? dynamic_cast<StructDefinition*>(found->second.node) : nullptr;
}
uint32_t children(const Type& type, CompilerContext& c) {
    if (type.kind == Type::Kind::Array) return type.bound.value_or(0);
    auto* s = structure(type, c); return s ? uint32_t(s->fields.size()) : 0;
}
Type childType(const Type& type, uint32_t index, CompilerContext& c) {
    auto child = type.kind == Type::Kind::Array ? *type.element : structure(type, c)->fields.at(index)->type;
    return type.isConst ? child.qualified() : child;
}
Type pathType(const Type& root, const std::vector<uint32_t>& path, CompilerContext& c) {
    Type type = root;
    for (auto index : path) type = childType(type, index, c);
    return type;
}
void nextSubobject(const Type& root, std::vector<uint32_t>& path, CompilerContext& c) {
    while (!path.empty()) {
        auto index = path.back(); path.pop_back();
        if (index + 1 < children(pathType(root, path, c), c)) { path.push_back(index + 1); return; }
    }
}
namespace {
using K = Expression::Kind;
// Bound inference precedes semantic expression checking. Only the type matters
// here: no initializer expressions are evaluated or rewritten by layout.
Type expressionType(const Expression& e, CompilerContext& c) {
    if (e.kind == K::Name) {
        auto symbol = c.lookup(e.scope, e.text);
        if (symbol) return c.resolveSymbolType(symbol, e.token);
    }
    if (e.kind == K::Cast || e.kind == K::CompoundLiteral) return c.resolve(e.type, e.scope, e.token);
    if (e.operands.empty()) return {};
    auto owner = expressionType(*e.operands[0], c);
    if (e.kind == K::Call) {
        auto signature = c.signature(owner); if (signature) return signature->result;
    }
    if ((e.kind == K::Index || (e.kind == K::Unary && e.text == "*")) && owner.element) return *owner.element;
    if (e.kind == K::Assignment) return owner;
    if (e.kind == K::Member) {
        if (owner.kind == Type::Kind::Pointer) owner = *owner.element;
        if (owner.bitSequence) for (const auto& field : owner.bitSequence->fields) if (field->name == e.text) return field->type;
        auto found = c.types.find(owner.name);
        if (found != c.types.end() && found->second.fields.count(e.text)) return found->second.fields.at(e.text).first;
    }
    return {};
}
}
std::optional<uint32_t> arrayBound(const Type& element, const Expression& list, CompilerContext& c) {
    if (list.operands.empty() || list.operands.size() > UINT32_MAX) return {};
    if (element.kind == Type::Kind::Value && element.name == "char" && list.operands.size() == 1 &&
        list.operands[0]->designators.empty() && list.operands[0]->kind == K::String && list.operands[0]->text.size() < UINT32_MAX)
        return uint32_t(list.operands[0]->text.size() + 1);
    c.sizeOf(element, list.token); // Resolve nested field types before walking subobjects.
    if (c.errors.hasFailed()) return uint32_t(list.operands.size());
    auto root = Type::array(element, UINT32_MAX);
    std::vector<uint32_t> cursor{0};
    uint32_t bound = 0;
    for (const auto& value : list.operands) {
        auto path = cursor;
        if (!value->designators.empty()) {
            path.clear(); Type selected = root;
            for (const auto& designator : value->designators) {
                uint32_t index = 0;
                if (designator.index) {
                    SemanticAnalysisVisitor semantic; designator.index->accept(semantic, c);
                    auto constant = c.constant(*designator.index);
                    if (selected.kind != Type::Kind::Array || !constant || *constant < 0 || uint64_t(*constant) >= children(selected, c))
                        return uint32_t(list.operands.size()); // Semantic checking diagnoses the invalid designator.
                    index = uint32_t(*constant);
                } else {
                    auto* s = structure(selected, c);
                    if (s) while (index < s->fields.size() && s->fields[index]->name != designator.member) ++index;
                    if (!s || index == s->fields.size()) return uint32_t(list.operands.size());
                }
                path.push_back(index); selected = childType(selected, index, c);
            }
        }
        if (path.empty()) return {};
        auto selected = pathType(root, path, c);
        if (value->kind != K::Initializer) {
            auto type = expressionType(*value, c);
            while (children(selected, c) && !(structure(selected, c) && c.compatible(selected, type)) &&
                   !(selected.kind == Type::Kind::Array && selected.element->name == "char" && value->kind == K::String)) {
                path.push_back(0); selected = childType(selected, 0, c);
            }
        }
        bound = std::max(bound, path.front() + 1);
        cursor = std::move(path); nextSubobject(root, cursor, c);
    }
    return bound;
}
}
