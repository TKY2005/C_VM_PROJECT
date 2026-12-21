#include<Visitors/Visitors.hpp>

namespace tky {
namespace {
// Only section symbols may defer a layout expression. Invalid known subexpressions
// (division by zero, bad shifts, overflow) still produce a frontend diagnostic.
bool deferred(Expression& e, CompilerContext& c) {
    using K = Expression::Kind;
    if (c.constant(e)) return false;
    if (e.kind == K::Name) {
        auto id = c.lookup(e.scope, e.text);
        return id && c.symbols[id].kind == Symbol::Kind::Section && !c.symbols[id].address;
    }
    if (e.kind != K::Unary && e.kind != K::Binary && e.kind != K::Cast && e.kind != K::BitExtract && e.kind != K::BitConcat) return false;
    // The assembler's relocation expression grammar has no POW/SQRT operators.
    if (e.kind == K::Binary && e.text == "**") return false;
    if ((e.kind == K::BitExtract || e.kind == K::BitConcat) && !e.bitWidth) return false;
    if (e.kind == K::Unary && e.text != "+" && e.text != "-" && e.text != "!" && e.text != "~") return false;
    if (e.kind == K::Cast && !c.integer(e.type)) return false;
    bool pending = false;
    for (auto& child : e.operands) {
        if (!c.constant(*child)) {
            if (!deferred(*child, c)) return false;
            pending = true;
        }
    }
    if (e.kind == K::Binary) {
        auto right = c.constant(*e.operands[1]);
        if (right && ((e.text == "/" || e.text == "%") && !*right)) return false;
        if (right && ((e.text == "<<" || e.text == ">>") && (*right < 0 || *right >= 32))) return false;
    }
    return pending;
}
std::string expressionText(Expression& e, CompilerContext& c) {
    if (e.kind == Expression::Kind::Sizeof) return std::to_string(*e.sizeofBytes);
    if (e.kind == Expression::Kind::Name) return c.symbols.at(c.lookup(e.scope, e.text)).irName;
    if (e.operands.empty()) return e.text;
    if (e.kind == Expression::Kind::BitExtract) {
        auto low = *c.constant(*e.operands[1]);
        auto mask = uint32_t((uint64_t(1) << *e.bitWidth) - 1);
        return "((" + expressionText(*e.operands[0], c) + ">>" + std::to_string(low) + ")&" + std::to_string(mask) + ")";
    }
    if (e.kind == Expression::Kind::BitConcat) {
        auto width = *e.operands[1]->bitWidth;
        auto right = "(" + expressionText(*e.operands[1], c) + "&" + std::to_string(uint32_t((uint64_t(1) << width) - 1)) + ")";
        return width == 32 ? right : "((" + expressionText(*e.operands[0], c) + "<<" + std::to_string(width) + ")|" + right + ")";
    }
    if (e.kind == Expression::Kind::Cast) {
        auto source = expressionText(*e.operands[0], c); const auto& type = e.type.name;
        if (type == "bool") return "(" + source + "!=0)";
        if (type == "int8") return "(((" + source + "&255)^128)-128)";
        if (type == "int16") return "(((" + source + "&65535)^32768)-32768)";
        if (type == "uint8" || type == "char") return "(" + source + "&255)";
        if (type == "uint16") return "(" + source + "&65535)";
        return "(" + source + ")";
    }
    if (e.operands.size() == 1) return "(" + e.text + expressionText(*e.operands[0], c) + ")";
    auto left = expressionText(*e.operands[0], c), right = expressionText(*e.operands[1], c);
    const bool sign = e.operands[0]->type.name != "uint32" && e.operands[1]->type.name != "uint32";
    if (sign && (e.text == "<" || e.text == "<=" || e.text == ">" || e.text == ">="))
        return "((" + left + "^2147483648)" + e.text + "(" + right + "^2147483648))";
    if (e.text == ">>" && e.operands[0]->type.name != "uint32")
        return "(((" + left + "^2147483648)>>" + right + ")-(2147483648>>" + right + "))";
    if (sign && (e.text == "/" || e.text == "%")) {
        auto negative = [](const std::string& value) { return "(" + value + ">>31)"; };
        auto magnitude = [&](const std::string& value) { return "((" + value + "^(0-" + negative(value) + "))+" + negative(value) + ")"; };
        const auto resultSign = e.text == "/" ? "(" + negative(left) + "^" + negative(right) + ")" : negative(left);
        return "(((" + magnitude(left) + e.text + magnitude(right) + ")^(0-" + resultSign + "))+" + resultSign + ")";
    }
    return "(" + left + e.text + right + ")";
}
}
void SymbolCollectorVisitor::align(const Token& token, CompilerContext& c) {
    if (alignmentPending) { counter.reset(); return; }
    if (!counter || alignment <= 1) return;
    uint64_t value = ((uint64_t(*counter) + alignment - 1) / alignment) * alignment;
    if (value > UINT32_MAX) { c.errors.add(token, "layout", "alignment exceeds the TKY address space"); counter.reset(); }
    else counter = uint32_t(value);
}
void SymbolCollectorVisitor::collect(ParseResult& result, CompilerContext& c) {
    hasCode = false;
    for (const auto& symbol : c.symbols)
        if (auto* function = dynamic_cast<Function*>(symbol.declaration); function && function->body) hasCode = true;
    for (const auto& node : result.declarations)
        if (auto* statement = dynamic_cast<Statement*>(node.get()); statement &&
            statement->kind == Statement::Kind::Assembly && !statement->assemblyPlan.empty()) hasCode = true;
    bool stable = false;
    for (unsigned pass = 0; pass < 32; ++pass) {
        std::vector<std::optional<uint32_t>> previous;
        for (const auto& symbol : c.symbols) previous.push_back(symbol.address);
        counter = 0; alignment = 1; alignmentPending = false; section.clear(); localOffset = 0; inFunction = false;
        c.ir.layout.clear();
        for (auto& node : result.declarations) node->accept(*this, c);
        if (c.errors.hasFailed()) return;
        stable = true;
        for (size_t i = 0; i < c.symbols.size(); ++i) if (previous[i] != c.symbols[i].address) stable = false;
        if (stable) break;
    }
    if (!stable) {
        if (!result.declarations.empty()) c.errors.add(result.declarations[0]->token, "layout", "section address constraints do not converge");
        return;
    }
    finalPass = true; counter = 0; alignment = 1; alignmentPending = false; section.clear(); c.ir.layout.clear();
    for (auto& node : result.declarations) node->accept(*this, c);
}
std::any SymbolCollectorVisitor::visit(Variable& node, CompilerContext& c) {
    if (!node.symbol) return false;
    auto& symbol = c.symbols[node.symbol];
    if (symbol.storage == StorageClass::Extern || symbol.declaration != &node) return true;
    // Function-local statics are emitted after the user layout stream, not in a frame.
    if (symbol.kind == Symbol::Kind::Data && node.scope) { symbol.address.reset(); symbol.section = section; return true; }
    if (inFunction) {
        symbol.offset = localOffset;
        if (uint64_t(localOffset) + symbol.size > UINT32_MAX) c.errors.add(node.token, "layout", "function storage exceeds 32 bits");
        else localOffset += symbol.size;
    } else {
        c.ir.layout.push_back({"symbol", symbol.irName, {}, node.token});
        align(node.token, c); symbol.address = c.objectOutput ? std::optional<uint32_t>{} : counter; symbol.section = section;
        if (counter) {
            uint64_t end = uint64_t(*counter) + symbol.size;
            if (end > UINT32_MAX) { c.errors.add(node.token, "layout", "data allocation exceeds the TKY address space"); counter.reset(); }
            else counter = uint32_t(end);
        }
    }
    return true;
}
std::any SymbolCollectorVisitor::visit(Function& node, CompilerContext& c) {
    if (!node.body) return true;
    if (node.symbol) c.ir.layout.push_back({"symbol", c.symbols[node.symbol].irName, {}, node.token});
    align(node.token, c);
    if (node.symbol) { c.symbols[node.symbol].address = c.objectOutput ? std::optional<uint32_t>{} : counter; c.symbols[node.symbol].section = section; }
    // No instruction-size guesses: all following placements remain relocatable until ADDRESS.
    counter.reset(); bool outerFunction = inFunction; uint32_t outerOffset = localOffset;
    inFunction = true; localOffset = 0;
    for (auto& parameter : node.parameters) parameter->accept(*this, c);
    node.body->accept(*this, c); inFunction = outerFunction; localOffset = outerOffset; return true;
}
std::any SymbolCollectorVisitor::visit(Block& node, CompilerContext& c) {
    for (auto& statement : node.statements) statement->accept(*this, c);
    return true;
}
std::any SymbolCollectorVisitor::visit(Statement& node, CompilerContext& c) {
    if (node.kind == Statement::Kind::Assembly && !inFunction) {
        c.ir.layout.push_back({"asm", "", {}, node.token, node.assemblyPlan});
        if (!node.assemblyPlan.empty()) counter.reset();
        return true;
    }
    if (node.initializer) node.initializer->accept(*this, c);
    if (node.body) node.body->accept(*this, c);
    if (node.alternative) node.alternative->accept(*this, c);
    for (auto& clause : node.cases) clause->accept(*this, c);
    return true;
}
std::any SymbolCollectorVisitor::visit(Directive& node, CompilerContext& c) {
    if (node.name == "SECTION") {
        c.ir.layout.push_back({node.none ? "section_default" : "section", node.section, {}, node.token, {}, node.attributes});
        section = node.section; size_t id = c.lookup(0, section);
        if (id && c.symbols[id].declaration == &node) c.symbols[id].address = c.objectOutput ? std::optional<uint32_t>{} : counter;
    } else if (node.name == "ALIGN" && node.none) {
        alignment = 1; alignmentPending = false; c.ir.layout.push_back({"align", "", 1, node.token});
    }
    else {
        auto value = c.constant(*node.expression);
        if (!value && deferred(*node.expression, c)) {
            if (finalPass && !hasCode && !c.objectOutput) c.errors.add(node.token, "layout", "unresolved section address constraints");
            c.ir.layout.push_back({node.name == "ADDRESS" ? "address_expr" : "align_expr", expressionText(*node.expression, c), {}, node.token});
            counter.reset();
            if (node.name == "ALIGN") alignmentPending = true;
        } else if (!value || *value < 0 || uint64_t(*value) > UINT32_MAX || (node.name == "ALIGN" && !*value)) {
            c.errors.add(node.token, "layout", "directive requires a resolved 32-bit integer" +
                std::string(node.name == "ALIGN" ? " greater than zero" : ""));
        } else if (node.name == "ADDRESS") {
            counter = uint32_t(*value); c.ir.layout.push_back({"address", "", uint32_t(*value), node.token});
        } else {
            if (c.objectOutput && (uint32_t(*value) & (uint32_t(*value) - 1))) {
                c.errors.add(node.token, "layout", "object alignment must be a power of two"); return false;
            }
            alignment = uint32_t(*value); alignmentPending = false; c.ir.layout.push_back({"align", "", alignment, node.token}); align(node.token, c);
        }
    }
    return true;
}
}
