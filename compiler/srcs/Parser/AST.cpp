#include<Visitors/Visitors.hpp>

namespace tky {
Type Type::pointer(const Type& value) { Type type; type.kind = Kind::Pointer; type.element = std::make_shared<Type>(value); return type; }
Type Type::array(const Type& value, std::optional<uint32_t> count) {
    Type type; type.kind = Kind::Array; type.element = std::make_shared<Type>(value); type.bound = count; return type;
}
bool Type::constQualified() const { return isConst || (kind == Kind::Array && element->constQualified()); }
Type Type::qualified() const {
    Type type = *this;
    if (kind == Kind::Array) type.element = std::make_shared<Type>(element->qualified());
    else type.isConst = true;
    return type;
}
Type Type::unqualified() const {
    Type type = *this; type.isConst = false;
    if (kind == Kind::Array) type.element = std::make_shared<Type>(element->unqualified());
    return type;
}
std::string Type::str(bool qualifiers) const {
    if (kind == Kind::Value) return std::string(qualifiers && isConst ? "const " : "") + name;
    return element->str(qualifiers) + (kind == Kind::Pointer ? std::string("*") +
        (qualifiers && isConst ? " const" : "") : "[" + (bound ? std::to_string(*bound) : "") + "]");
}
bool Type::operator==(const Type& rhs) const {
    if (kind != rhs.kind || isConst != rhs.isConst) return false;
    if (kind == Kind::Value) return name == rhs.name;
    return *element == *rhs.element && (kind != Kind::Array || bound == rhs.bound);
}
#define TKYC_ACCEPT(T) std::any T::accept(NodeVisitor& v, CompilerContext& c) { return v.visit(*this, c); }
TKYC_NODES(TKYC_ACCEPT)
#undef TKYC_ACCEPT
#define TKYC_DEFAULT(T) std::any NodeVisitor::visit(T&, CompilerContext&) { return {}; }
TKYC_NODES(TKYC_DEFAULT)
#undef TKYC_DEFAULT
}
