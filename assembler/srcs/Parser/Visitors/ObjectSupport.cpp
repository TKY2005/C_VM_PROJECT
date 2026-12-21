#include<Visitors/Visitors.hpp>
#include<Parser/Parser.hpp>
#include<algorithm>

namespace {
std::string normalized(std::string name) { if (!name.empty() && name[0] == '.') name.erase(0,1); return name; }
}
std::any NodeVisitor::visit(Linkage&, AsmContext&) { return true; }
std::any NodeVisitor::visit(DirEntry&, AsmContext&) { return true; }
std::any NodeVisitor::visit(DirAlign&, AsmContext&) { return true; }
void AsmContext::resetObjectLayout() {
    objectSections.clear(); objectSectionNames.clear(); objectSymbols.clear(); equExpressions.clear(); equLocations.clear(); nodeSections.clear();
    currentSection = 0; selectSection(".code");
}
void AsmContext::selectSection(const std::string& raw, const std::vector<std::string>& attributes) {
    const auto name = "." + normalized(raw);
    if (!objectSections.empty()) objectSections[currentSection].cursor = program_counter;
    auto found = objectSectionNames.find(name);
    if (found == objectSectionNames.end()) {
        tkyo::Section section; section.name = name;
        if (name == ".code" || name.find(".code.") == 0) section.flags = tkyo::Alloc | tkyo::Exec;
        else if (name == ".rodata" || name.find(".rodata.") == 0) { section.flags = tkyo::Alloc; section.alignment = 4; }
        else if (name == ".bss" || name.find(".bss.") == 0) { section.type = tkyo::Nobits; section.alignment = 4; }
        else if (name == ".data" || name.find(".data.") == 0) section.alignment = 4;
        tkyo::require(name != ".symtab" && name != ".strtab" && name != ".reloc", "metadata section names are reserved");
        currentSection = tkyo::checked(objectSections.size()); objectSectionNames[name] = currentSection;
        objectSections.push_back({std::move(section), program_counter, program_counter, false});
    } else currentSection = found->second;
    auto& state = objectSections[currentSection];
    if(!attributes.empty())state.explicitAttributes=true;
    auto type = state.section.type, flags = state.section.flags;
    for (const auto& attribute : attributes) {
        if (attribute == "exec") flags |= tkyo::Exec;
        else if (attribute == "noexec") flags &= uint8_t(~tkyo::Exec);
        else if (attribute == "readonly") flags &= uint8_t(~tkyo::Write);
        else if (attribute == "write") flags |= tkyo::Write;
        else if (attribute == "bss") type = tkyo::Nobits;
        else throw std::runtime_error("unknown section attribute '" + attribute + "'");
    }
    if (state.anchored) tkyo::require(type == state.section.type && flags == state.section.flags, "conflicting attributes when reopening section");
    state.section.type = type; state.section.flags = flags;
    program_counter = state.cursor; section_begin = state.origin; section_offset = program_counter - section_begin;
    const auto symbol = normalized(name);
    symMap[symbol] = state.origin; objectSymbols[symbol] = {currentSection, tkyo::SectionSymbol};
}
void AsmContext::anchorSection() {
    auto& state = objectSections[currentSection];
    if (!state.anchored) { state.origin = program_counter; state.anchored = true; section_begin = state.origin; }
    else if(program_counter<state.origin) {
        state.section.memorySize=tkyo::checked(uint64_t(state.section.memorySize)+state.origin-program_counter);
        state.origin=program_counter;section_begin=state.origin;
    }
    symMap[normalized(state.section.name)]=state.origin;
}
SymbolicValue RelocationExpressionVisitor::evaluate(ParseObject& expression, AsmContext& context) {
    auto result = std::any_cast<SymbolicValue>(expression.accept(*this, context)); simplify(result, context); return result;
}
void RelocationExpressionVisitor::simplify(SymbolicValue& value, AsmContext& c) {
    std::map<std::string, std::pair<std::string,int64_t>> groups;
    for (const auto& term : value.terms) if (term.second) {
        auto found = c.objectSymbols.find(term.first);
        tkyo::require(found != c.objectSymbols.end(), "undefined symbol '" + term.first + "'");
        const auto key = found->second.section == tkyo::Undefined ? "U:" + term.first : "S:" + std::to_string(found->second.section);
        auto& group = groups[key]; if (group.first.empty()) group.first = term.first; group.second += term.second;
    }
    value.terms.clear();
    for (const auto& group : groups) if (group.second.second) value.terms[group.second.first] = group.second.second;
}
std::any RelocationExpressionVisitor::visit(Number& a, AsmContext&) { return SymbolicValue{a.value,{}}; }
std::any RelocationExpressionVisitor::visit(Register&, AsmContext&) { return SymbolicValue{}; }
std::any RelocationExpressionVisitor::visit(StringNode&, AsmContext&) { throw std::runtime_error("string is not an address expression"); }
std::any RelocationExpressionVisitor::visit(Grouping& a, AsmContext& c) { return evaluate(*a.expr,c); }
std::any RelocationExpressionVisitor::visit(Special& a, AsmContext& c) {
    if (a.type == SubType::SPECIAL_SECT_OFFSET) return SymbolicValue{c.section_offset,{}};
    const auto name = normalized(c.objectSections[c.currentSection].section.name);
    return SymbolicValue{c.program_counter,{{name,1}}};
}
std::any RelocationExpressionVisitor::visit(Symbol& a, AsmContext& c) {
    const auto name = normalized(a.name);
    auto alias = c.equExpressions.find(name);
    if (alias != c.equExpressions.end()) {
        tkyo::require(active.insert(name).second, "cyclic equ expression: " + name);
        struct Restore {
            AsmContext& c;uint32_t section,pc,begin,offset;
            ~Restore(){c.currentSection=section;c.program_counter=pc;c.section_begin=begin;c.section_offset=offset;}
        } restore{c,c.currentSection,c.program_counter,c.section_begin,c.section_offset};
        const auto location=c.equLocations.at(name);c.currentSection=location.first;c.program_counter=location.second;
        c.section_begin=c.objectSections[c.currentSection].origin;c.section_offset=c.program_counter-c.section_begin;
        auto result = evaluate(*alias->second, c); active.erase(name); return result;
    }
    auto found = c.objectSymbols.find(name);
    tkyo::require(found != c.objectSymbols.end(), "undefined symbol '" + name + "'");
    return SymbolicValue{c.symMap.at(name),found->second.section == tkyo::Absolute ? std::map<std::string,int64_t>{} : std::map<std::string,int64_t>{{name,1}}};
}
std::any RelocationExpressionVisitor::visit(Unary& a, AsmContext& c) {
    auto right = evaluate(*a.right,c); const auto& op = a.oper.tokenstr;
    if (op == "+") return right;
    if (op == "-") { right.value = 0u-right.value; for (auto& term : right.terms) term.second = -term.second; return right; }
    tkyo::require(right.terms.empty(), "unsupported relocatable unary expression");
    right.value = op == "~" ? ~right.value : uint32_t(!right.value); return right;
}
std::any RelocationExpressionVisitor::visit(Binary& a, AsmContext& c) {
    auto left = evaluate(*a.left,c); const auto& op = a.oper.tokenstr;
    if (left.terms.empty() && ((op == "&&" && !left.value) || (op == "||" && left.value)))
        return SymbolicValue{uint32_t(op == "||"),{}};
    auto right = evaluate(*a.right,c);
    if (op == "+" || op == "-") {
        left.value = op == "+" ? left.value+right.value : left.value-right.value;
        for (const auto& term : right.terms) left.terms[term.first] += op == "+" ? term.second : -term.second;
        simplify(left,c); return left;
    }
    tkyo::require(left.terms.empty() && right.terms.empty(), "expression cannot be represented as one symbol plus an addend");
    // Evaluate the reduced constants through the existing expression visitor.
    auto l = std::make_unique<Number>(left.value), r = std::make_unique<Number>(right.value);
    Binary reduced(std::move(l),a.oper,std::move(r)); ExpressionEvalVisitor evaluator;
    return SymbolicValue{std::any_cast<uint32_t>(evaluator.eval(reduced,c)),{}};
}
void recordObjectValue(ParseObject& expression, uint32_t address, uint8_t width, AsmContext& c) {
    if (!c.objectMode) return;
    RelocationExpressionVisitor visitor; auto result = visitor.evaluate(expression,c);
    if (result.terms.empty()) return;
    tkyo::require(result.terms.size() == 1 && result.terms.begin()->second == 1, "expression cannot be represented as one symbol plus an addend");
    tkyo::require(width == 4, "relocatable addresses require a DWORD field (ABS32/SEGOFF32)");
    const auto name = result.terms.begin()->first;
    if(c.objectSymbols.at(name).kind==tkyo::SectionSymbol)c.referencedSections.insert(name);
    const auto bits = result.value-c.symMap.at(name);
    int32_t addend = bits <= INT32_MAX ? int32_t(bits) : int32_t(int64_t(bits)-0x100000000ll);
    const auto& section = c.objectSections[c.currentSection];
    c.objectRelocations.push_back({name,{c.currentSection,0,address-section.origin,uint8_t(c.absoluteOutput?tkyo::Abs32:tkyo::SegOff32),addend}});
}
tkyo::ObjectFile buildObject(AsmContext& c) {
    tkyo::ObjectFile object; object.path = c.sourceFile;
    // Resolve equ aliases before deciding which otherwise-empty sections to retain.
    for (const auto& alias : c.equExpressions) {
        Symbol reference(alias.first);RelocationExpressionVisitor visitor; auto result = visitor.evaluate(reference,c);
        if (!result.terms.empty()) {
            tkyo::require(result.terms.size() == 1 && result.terms.begin()->second == 1, "unsupported relocatable equ: " + alias.first);
            c.objectSymbols[alias.first].section = c.objectSymbols.at(result.terms.begin()->first).section;
            tkyo::require(c.objectSymbols[alias.first].section != tkyo::Undefined, "equ alias to an unresolved import is not supported");
        }
    }
    std::vector<uint32_t> order;
    for (uint32_t i=0;i<c.objectSections.size();++i) {
        bool needed = c.objectSections[i].section.memorySize != 0 || c.objectSections[i].explicitAttributes;
        for (const auto& symbol : c.objectSymbols) if (symbol.second.section == i &&
            (symbol.second.kind != tkyo::SectionSymbol || c.referencedSections.count(symbol.first) || c.exports.count(symbol.first))) needed = true;
        if (needed) order.push_back(i);
    }
    auto priority = [&](uint32_t i) {
        const auto& n = c.objectSections[i].section.name;
        return n == ".code" ? 0 : n == ".data" ? 1 : n == ".rodata" ? 2 : n == ".bss" ? 4 : 3;
    };
    std::stable_sort(order.begin(),order.end(),[&](uint32_t a,uint32_t b){return priority(a)<priority(b);});
    std::map<uint32_t,uint32_t> remap;
    for (auto i : order) { remap[i]=tkyo::checked(object.sections.size()); object.sections.push_back(c.objectSections[i].section); }
    std::map<std::string,uint32_t> indices;
    for (const auto& item : c.objectSymbols) {
        const auto& state = item.second;
        if (state.kind == tkyo::SectionSymbol && !c.referencedSections.count(item.first) && !c.exports.count(item.first)) continue;
        tkyo::Symbol symbol{item.first,state.section,c.symMap.at(item.first),uint8_t(state.kind | (c.exports.count(item.first)||c.imports.count(item.first) ? tkyo::Global : 0))};
        if (state.section != tkyo::Absolute && state.section != tkyo::Undefined) {
            symbol.value -= c.objectSections[state.section].origin; symbol.section = remap.at(state.section);
        }
        if (state.section == tkyo::Undefined) symbol.value=0;
        indices[item.first]=tkyo::checked(object.symbols.size()); object.symbols.push_back(std::move(symbol));
    }
    for (const auto& name : c.exports) tkyo::require(indices.count(name) && c.objectSymbols.at(name).section != tkyo::Undefined, "global symbol has no definition: " + name);
    if (!c.entrySymbol.empty()) {
        const auto found = indices.find(c.entrySymbol);
        tkyo::require(found != indices.end(), "entry symbol has no definition: " + c.entrySymbol);
        object.entrySymbol = found->second;
    }
    for (const auto& item : c.objectRelocations) {
        auto r=item.second; r.section=remap.at(r.section); r.symbol=indices.at(item.first); object.relocations.push_back(r);
    }
    return object;
}
