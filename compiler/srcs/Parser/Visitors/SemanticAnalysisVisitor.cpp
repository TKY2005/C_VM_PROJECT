#include<Visitors/Visitors.hpp>
#include<IR/Float32.hpp>
#include<Parser/Initializers.hpp>
#include<Parser/InlineAssembly.hpp>
#include<algorithm>
#include<functional>
#include<stdexcept>
#include<set>

namespace tky {
namespace {
using K = Expression::Kind;
using namespace initializers;
bool isVoid(const Type& t) { return t.kind == Type::Kind::Value && t.name == "void"; }
bool isChar(const Type& t) { return t.kind == Type::Kind::Value && t.name == "char"; }
Type word() { Type t; t.name = "int32"; return t; }
Type common(const Type& a, const Type& b) {
    Type t = word();
    if (a.name == "float32" || b.name == "float32") t.name = "float32";
    else if (a.name == "uint32" || b.name == "uint32") t.name = "uint32";
    return t;
}
void setInitializer(Expression& root, const std::vector<uint32_t>& path, ExprPtr value, CompilerContext& c) {
    auto* node = &root;
    for (size_t depth = 0; depth < path.size(); ++depth) {
        const auto index = path[depth];
        auto position = std::lower_bound(node->initializerIndices.begin(), node->initializerIndices.end(), index);
        const auto at = size_t(position - node->initializerIndices.begin());
        if (position == node->initializerIndices.end() || *position != index) {
            node->initializerIndices.insert(position, index);
            node->operands.insert(node->operands.begin() + at, nullptr);
        }
        auto& slot = node->operands[at];
        if (depth + 1 == path.size()) { slot = std::move(value); return; }
        if (!slot || slot->kind != K::Initializer || slot->initializerZero) {
            auto nested = std::make_unique<Expression>(); nested->kind = K::Initializer;
            nested->token = value->token; nested->scope = value->scope;
            nested->type = childType(node->type, index, c); nested->initializerNormalized = true;
            nested->initializerBase = std::move(slot); slot = std::move(nested);
        }
        node = slot.get();
    }
}
void walk(ParseObject& node, const std::function<void(ParseObject&)>& action) {
    action(node);
    if (auto* block = dynamic_cast<Block*>(&node)) for (auto& n : block->statements) walk(*n, action);
    if (auto* f = dynamic_cast<Function*>(&node); f && f->body) walk(*f->body, action);
    if (auto* s = dynamic_cast<Statement*>(&node)) {
        if (s->initializer) walk(*s->initializer, action);
        if (s->body) walk(*s->body, action);
        if (s->alternative) walk(*s->alternative, action);
        for (auto& clause : s->cases) walk(*clause, action);
    }
}
struct Flow { bool falls = true, breaks = false; };
Flow flow(ParseObject& node, CompilerContext& c) {
    if (auto* block = dynamic_cast<Block*>(&node)) {
        Flow result;
        for (auto& statement : block->statements) {
            if (!result.falls) break;
            auto next = flow(*statement, c); result.breaks = result.breaks || next.breaks; result.falls = next.falls;
        }
        return result;
    }
    if (auto* s = dynamic_cast<Statement*>(&node)) {
        using S = Statement::Kind;
        if (s->kind == S::Assembly) return {s->assemblyFallsThrough, false};
        if (s->kind == S::Return) return {false, false};
        if (s->kind == S::Break) return {false, true};
        if (s->kind == S::If) {
            auto test = c.constant(*s->expression);
            if (test) return *test ? flow(*s->body, c) : s->alternative ? flow(*s->alternative, c) : Flow{};
            auto yes = flow(*s->body, c); auto no = s->alternative ? flow(*s->alternative, c) : Flow{};
            return {yes.falls || no.falls, yes.breaks || no.breaks};
        }
        if (s->kind == S::Switch) {
            bool hasDefault = false, anyExit = false, nextFalls = true;
            for (auto it = s->cases.rbegin(); it != s->cases.rend(); ++it) {
                hasDefault = hasDefault || !(*it)->expression;
                auto body = flow(*(*it)->body, c);
                nextFalls = body.breaks || (body.falls && nextFalls);
                anyExit = anyExit || nextFalls;
            }
            return {!hasDefault || anyExit, false};
        }
        if (s->kind == S::For || s->kind == S::While) {
            auto test = s->expression ? c.constant(*s->expression) : std::optional<int64_t>{1};
            auto body = flow(*s->body, c);
            return {!test || !*test || body.breaks, false};
        }
    }
    return {};
}
}
void SemanticAnalysisVisitor::collectNode(ParseObject& node, CompilerContext& c) {
    if (auto* f = dynamic_cast<Function*>(&node)) {
        if (f->entry && (!f->body || f->scope))
            c.errors.add(f->token, "semantic", "__entry requires a file-scope function definition");
        f->returnType = c.resolve(f->returnType, f->scope, f->token);
        Signature signature; signature.result = f->returnType;
        signature.variadic = f->variadic;
        signature.interrupt = f->mode == FunctionMode::Interrupt;
        if (signature.interrupt && (!isVoid(f->returnType) || !f->parameters.empty()))
            c.errors.add(f->token, "semantic", "__interrupt requires void return type and no parameters");
        if (f->returnType.kind == Type::Kind::Array) c.errors.add(f->token, "semantic", "function cannot return an array");
        for (auto& parameter : f->parameters) {
            parameter->type = c.resolve(parameter->type, f->scope, parameter->token);
            if (f->variadic && parameter == f->parameters.back()) continue;
            if (isVoid(parameter->type)) c.errors.add(parameter->token, "semantic", "parameter cannot be void; use () or (void)");
            signature.parameterDeclarations.push_back(parameter->type);
            if (parameter->type.kind == Type::Kind::Array) parameter->type = Type::pointer(*parameter->type.element);
            signature.parameters.push_back(parameter->type);
        }
        Type type; type.name = "$function:" + std::to_string(f->scope) + ":" + f->name;
        auto existing = c.symMap.find({f->scope, f->name});
        if (existing != c.symMap.end()) {
            auto& symbol = c.symbols[existing->second];
            auto* previous = dynamic_cast<Function*>(symbol.declaration);
            bool matches = previous && previous->mode == f->mode && previous->privateLinkage == f->privateLinkage && symbol.signature &&
                symbol.signature->result.unqualified() == signature.result.unqualified() &&
                symbol.signature->variadic == signature.variadic &&
                symbol.signature->parameters.size() == signature.parameters.size();
            if (matches) for (size_t i = 0; i < signature.parameters.size(); ++i)
                if (symbol.signature->parameters[i].unqualified() != signature.parameters[i].unqualified()) matches = false;
            if (!matches) c.errors.add(f->token, "semantic", "conflicting declaration: " + f->name);
            else if (previous->body && f->body) c.errors.add(f->token, "semantic", "duplicate definition: " + f->name);
            else {
                f->symbol = existing->second;
                if (f->body) {
                    symbol.declaration = f; symbol.signature = signature;
                    c.types.at(type.name).node = f; c.types.at(type.name).signature = signature;
                    if (f->entry) {
                        if (c.entryFunction && c.entryFunction != f->symbol) c.errors.add(f->token, "semantic", "multiple __entry function definitions");
                        c.entryFunction = f->symbol;
                    }
                }
            }
            return;
        }
        TypeDefinition def; def.node = f; def.signature = signature; c.types[type.name] = std::move(def);
        Symbol symbol; symbol.kind = Symbol::Kind::Function; symbol.name = f->name;
        symbol.scope = f->scope; symbol.type = type; symbol.signature = signature; symbol.declaration = f;
        symbol.privateLinkage = f->privateLinkage || f->scope != 0;
        f->symbol = c.define(std::move(symbol), f->token);
        if (f->entry && f->body) {
            if (c.entryFunction) c.errors.add(f->token, "semantic", "multiple __entry function definitions");
            c.entryFunction = f->symbol;
        }
    } else if (auto* v = dynamic_cast<Variable*>(&node); v && !v->scope) {
        // Publish the declared type first. Field-bound inference can reference
        // global struct values before object sizes and inferred bounds are known.
        v->symbol = c.declareVariable(*v);
    }
}
void SemanticAnalysisVisitor::collect(std::vector<NodePtr>& nodes, CompilerContext& c) {
    for (auto& node : nodes) walk(*node, [&](ParseObject& n) {
        std::string name;
        if (auto* s = dynamic_cast<StructDefinition*>(&n)) name = s->name;
        if (auto* f = dynamic_cast<FunctionPointerDefinition*>(&n)) name = f->name;
        if (!name.empty()) {
            auto key = std::to_string(n.scope) + "::" + name;
            auto found = c.types.find(key);
            if (found == c.types.end()) { TypeDefinition definition; definition.node = &n; c.types[key] = std::move(definition); }
            else {
                auto* previous = dynamic_cast<StructDefinition*>(found->second.node);
                auto* structure = dynamic_cast<StructDefinition*>(&n);
                if (!previous || !structure || (!previous->forward && !structure->forward))
                    c.errors.add(n.token, "semantic", "duplicate type: " + name);
                else if (!structure->forward) found->second.node = structure;
            }
        }
    });
    // Publish all globals before resolving sizeof-dependent signatures and bounds.
    for (auto& node : nodes) if (dynamic_cast<Variable*>(node.get())) collectNode(*node, c);
    for (auto& [key, definition] : c.types) {
        (void)key;
        if (auto* f = dynamic_cast<FunctionPointerDefinition*>(definition.node)) {
            f->returnType = c.resolve(f->returnType, f->scope, f->token);
            Signature signature; signature.result = f->returnType;
            signature.variadic = f->variadic;
            if (f->returnType.kind == Type::Kind::Array) c.errors.add(f->token, "semantic", "callback cannot return an array");
            for (auto& t : f->parameters) {
                t = c.resolve(t, f->scope, f->token);
                signature.parameterDeclarations.push_back(t);
                if (t.kind == Type::Kind::Array) t = Type::pointer(*t.element);
                if (isVoid(t)) c.errors.add(f->token, "semantic", "callback parameter cannot be void; use () for no parameters");
                signature.parameters.push_back(t);
            }
            definition.signature = signature;
        }
    }
    for (auto& node : nodes) walk(*node, [&](ParseObject& n) {
        if (dynamic_cast<Function*>(&n)) collectNode(n, c);
    });
    for (auto& [key, definition] : c.types) {
        auto* structure = dynamic_cast<StructDefinition*>(definition.node);
        if (!structure || !structure->forward) c.layoutType(key, definition.node->token);
    }
    for (auto& node : nodes) if (auto* v = dynamic_cast<Variable*>(node.get())) {
        if (v->symbol) v->type = c.resolveSymbolType(v->symbol, v->token);
    }
    for (auto& node : nodes) if (auto* d = dynamic_cast<Directive*>(node.get()); d && d->name == "SECTION" && !d->none) {
        size_t found = c.lookup(0, d->section);
        if (found && c.symbols[found].kind == Symbol::Kind::Section) continue;
        Symbol symbol; symbol.name = d->section; symbol.kind = Symbol::Kind::Section; symbol.type = word(); symbol.declaration = d;
        c.define(std::move(symbol), d->token);
    }
}
void SemanticAnalysisVisitor::analyze(ParseResult& result, CompilerContext& c) {
    c.scopeParents = result.scopeParents; collect(result.declarations, c);
    if (c.errors.hasFailed()) return;
    for (auto& node : result.declarations) node->accept(*this, c);
}
std::any SemanticAnalysisVisitor::visit(Block& node, CompilerContext& c) {
    for (auto& statement : node.statements) statement->accept(*this, c);
    return true;
}
void SemanticAnalysisVisitor::checkInitializer(Expression& e, const Type& target, CompilerContext& c, bool checked) {
    if (e.kind == K::Initializer) {
        if (e.initializerNormalized) return;
        e.initializerNormalized = true;
        e.type = target;
        if (e.operands.size() == 1 && e.operands[0]->designators.empty() && e.operands[0]->kind == K::Integer && c.constant(*e.operands[0]) == 0) {
            e.initializerZero = true; return;
        }
        if (target.kind == Type::Kind::Array && isChar(*target.element) && e.operands.size() == 1 &&
            e.operands[0]->designators.empty() && e.operands[0]->kind == K::String) {
            checkInitializer(*e.operands[0], target, c);
            e.initializerBase = std::move(e.operands[0]); e.operands.clear(); return;
        }
        if (target.kind != Type::Kind::Array && !structure(target, c)) {
            if (e.operands.size() != 1) c.errors.add(e.token, "semantic", "scalar initializer requires one value");
            for (auto& value : e.operands) {
                if (!value->designators.empty()) c.errors.add(value->token, "semantic", "designator requires an aggregate");
                checkInitializer(*value, target, c);
            }
            return;
        }
        auto values = std::move(e.operands); e.operands.clear();
        std::vector<uint32_t> cursor;
        if (children(target, c)) cursor.push_back(0);
        for (auto& value : values) {
            auto path = cursor;
            if (!value->designators.empty()) {
                path.clear(); Type selected = target; bool valid = true;
                for (auto& designator : value->designators) {
                    uint32_t index = 0;
                    if (designator.index) {
                        designator.index->accept(*this, c); auto constant = c.constant(*designator.index);
                        if (selected.kind != Type::Kind::Array || !c.integer(designator.index->type) || !constant ||
                            *constant < 0 || uint64_t(*constant) >= children(selected, c)) {
                            c.errors.add(designator.token, "semantic", "array designator requires an in-bounds integer constant"); valid = false; break;
                        }
                        index = uint32_t(*constant);
                    } else {
                        auto* s = structure(selected, c);
                        if (s) while (index < s->fields.size() && s->fields[index]->name != designator.member) ++index;
                        if (!s || index == s->fields.size()) {
                            c.errors.add(designator.token, "semantic", "unknown struct initializer member: " + designator.member); valid = false; break;
                        }
                        c.references.push_back({designator.token, s->fields[index].get()});
                    }
                    path.push_back(index); selected = childType(selected, index, c);
                }
                value->designators.clear();
                if (!valid) continue;
            }
            if (path.empty()) {
                c.errors.add(value->token, "semantic", target.kind == Type::Kind::Array ? "too many array initializers" : "too many struct initializers");
                continue;
            }
            auto selected = pathType(target, path, c);
            bool valueChecked = false;
            if (value->kind != K::Initializer && (selected.kind == Type::Kind::Array || structure(selected, c))) {
                value->accept(*this, c); valueChecked = true;
                // C brace elision descends until an expression initializes a whole
                // compatible struct, a character array string, or a scalar leaf.
                while (children(selected, c) && !(structure(selected, c) && c.compatible(selected, value->type)) &&
                       !(selected.kind == Type::Kind::Array && isChar(*selected.element) && value->kind == K::String)) {
                    path.push_back(0); selected = childType(selected, 0, c);
                }
            }
            checkInitializer(*value, selected, c, valueChecked);
            setInitializer(e, path, std::move(value), c);
            cursor = std::move(path); nextSubobject(target, cursor, c);
        }
        return;
    }
    if (!checked) e.accept(*this, c);
    if (e.kind == K::String && target.kind == Type::Kind::Array && isChar(*target.element)) {
        if (target.bound && e.text.size() + 1 > *target.bound) c.errors.add(e.token, "semantic", "string including terminator exceeds array bound");
    } else if (!c.compatible(target, e.type))
        c.errors.add(e.token, "semantic", "cannot initialize " + target.str() + " with " + e.type.str());
}
void SemanticAnalysisVisitor::inlineArray(Expression& expression, const Type& context, CompilerContext& c) {
    Type array;
    if (context.kind == Type::Kind::Array) array = context;
    else if (context.kind == Type::Kind::Pointer) array = Type::array(*context.element, {});
    else {
        c.errors.add(expression.token, "semantic", "inline array requires an array or element-pointer parameter"); return;
    }
    if (isVoid(*array.element)) {
        c.errors.add(expression.token, "semantic", "inline array requires a concrete element type; void* is insufficient"); return;
    }
    if (!array.bound) {
        if (expression.operands.empty() || expression.operands.size() > UINT32_MAX) {
            c.errors.add(expression.token, "semantic", "cannot infer a nonempty inline array bound"); return;
        }
        array.bound = arrayBound(*array.element, expression, c);
        if (!array.bound) {
            c.errors.add(expression.token, "semantic", "cannot infer an inline array bound"); return;
        }
    }
    c.sizeOf(array, expression.token);
    checkInitializer(expression, array, c);
}
std::any SemanticAnalysisVisitor::visit(Variable& node, CompilerContext& c) {
    if (!node.symbol) {
        node.type = c.resolveObjectType(node.type, node.initializer.get(), node.scope, node.token);
        node.symbol = c.declareVariable(node, function ? function->symbol : 0);
    }
    if (!node.symbol) return false;
    const bool incompleteImport = c.symbols[node.symbol].storage == StorageClass::Extern &&
        node.type.kind == Type::Kind::Array && !node.type.bound;
    auto size = incompleteImport ? 0 : c.sizeOf(node.type, node.token);
    if (node.symbol) c.symbols[node.symbol].size = size;
    if (node.initializer) checkInitializer(*node.initializer, node.type, c);
    return true;
}
std::any SemanticAnalysisVisitor::visit(Function& node, CompilerContext& c) {
    if (!node.body) return true;
    auto* outer = function; unsigned outerDepth = breakDepth; function = &node; breakDepth = 0;
    if (!isVoid(node.returnType)) c.sizeOf(node.returnType, node.token);
    for (auto& parameter : node.parameters) parameter->accept(*this, c);
    node.body->accept(*this, c);
    if (node.mode == FunctionMode::Freestanding && flow(*node.body, c).falls)
        c.errors.add(node.token, "semantic", "__freestanding function may fall through; supply an assembly exit");
    else if (!isVoid(node.returnType) && flow(*node.body, c).falls)
        c.errors.add(node.token, "semantic", "non-void function may reach its end without returning a value");
    function = outer; breakDepth = outerDepth; return true;
}
std::any SemanticAnalysisVisitor::visit(StructDefinition& node, CompilerContext& c) {
    bool outer = fieldDefault; fieldDefault = true;
    for (auto& field : node.fields) if (field->initializer) checkInitializer(*field->initializer, field->type, c);
    fieldDefault = outer; return true;
}
std::any SemanticAnalysisVisitor::visit(FunctionPointerDefinition&, CompilerContext&) { return true; }
std::any SemanticAnalysisVisitor::visit(Import&, CompilerContext&) { return true; }
std::any SemanticAnalysisVisitor::visit(Directive& node, CompilerContext& c) {
    if (node.expression) node.expression->accept(*this, c);
    return true;
}
void SemanticAnalysisVisitor::condition(Expression& e, CompilerContext& c) {
    e.accept(*this, c); if (!c.scalar(e.type)) c.errors.add(e.token, "semantic", "condition requires a scalar value");
}
std::any SemanticAnalysisVisitor::visit(Statement& node, CompilerContext& c) {
    using S = Statement::Kind;
    if (node.kind == S::Assembly) {
        analyzeInlineAssembly(node, function ? function->symbol : 0, c); return true;
    }
    if (node.kind == S::Return) {
        if (function && function->mode == FunctionMode::Freestanding)
            c.errors.add(node.token, "semantic", "C return is not allowed in __freestanding; supply an assembly exit");
        if (!function) c.errors.add(node.token, "semantic", "return outside a function");
        if (node.expression) node.expression->accept(*this, c);
        if (function && ((isVoid(function->returnType) && node.expression) ||
            (!isVoid(function->returnType) && (!node.expression || !c.compatible(function->returnType, node.expression->type)))))
            c.errors.add(node.token, "semantic", "return value does not match " + function->returnType.str());
        return true;
    }
    if (node.kind == S::Break) { if (!breakDepth) c.errors.add(node.token, "semantic", "break outside a loop or switch"); return true; }
    bool breakable = node.kind == S::For || node.kind == S::While || node.kind == S::Switch;
    if (breakable) ++breakDepth;
    if (node.initializer) node.initializer->accept(*this, c);
    if (node.expression) {
        if (node.kind == S::If || node.kind == S::For || node.kind == S::While) condition(*node.expression, c);
        else node.expression->accept(*this, c);
    }
    if (node.kind == S::Switch) {
        if (!c.integer(node.expression->type)) c.errors.add(node.token, "semantic", "switch requires an integer");
        std::set<int64_t> values;
        for (auto& clause : node.cases) {
            if (clause->expression) {
                clause->expression->accept(*this, c); auto value = c.constant(*clause->expression);
                if (!value || !c.integer(clause->expression->type)) c.errors.add(clause->token, "semantic", "case requires an integer constant");
                else if (!values.insert(*value).second) c.errors.add(clause->token, "semantic", "duplicate case value");
            }
            clause->body->accept(*this, c);
        }
    }
    for (auto& update : node.updates) update->accept(*this, c);
    if (node.body) node.body->accept(*this, c);
    if (node.alternative) node.alternative->accept(*this, c);
    if (breakable) --breakDepth;
    return true;
}
std::any SemanticAnalysisVisitor::visit(Expression& e, CompilerContext& c) {
    auto error = [&](const std::string& message) { c.errors.add(e.token, "semantic", message); };
    if (e.kind == K::Sizeof) {
        if (e.sizeofBytes) return e.type;
        Type measured;
        if (e.operands.empty()) measured = c.resolve(e.sizeofType, e.scope, e.token);
        else {
            bool outer = unevaluated; unevaluated = true;
            auto& operand = *e.operands[0]; operand.accept(*this, c);
            unevaluated = outer; measured = operand.type;
            const bool functionName = operand.kind == K::Name && operand.symbol &&
                c.symbols[operand.symbol].kind == Symbol::Kind::Function;
            if (functionName || (operand.kind == K::Unary && operand.text == "*" && c.signature(measured))) {
                error("sizeof requires an object type, not a function");
                measured.name = "<error>";
            }
            // String literals keep pointer behavior elsewhere in TKYC; sizeof sees
            // their entire character array, including embedded NULs and terminator.
            if (operand.kind == K::String) {
                Type ch; ch.name = "char";
                measured = Type::array(ch, uint32_t(operand.text.size() + 1));
            }
        }
        if (isVoid(measured)) error("sizeof requires a complete object type; void has no size");
        else e.sizeofBytes = c.sizeOf(measured, e.token);
        e.type.name = "uint32";
        return e.type;
    }
    if (e.kind == K::Integer) {
        auto value = c.constant(e); e.type = word();
        if (!value) error("integer literal exceeds 32 bits");
        else if (*value > INT32_MAX) e.type.name = "uint32";
        return e.type;
    }
    if (e.kind == K::Float) {
        e.type.name = "float32";
        try { float32Bits(e.text); }
        catch (const std::runtime_error& failure) { error(failure.what()); }
        return e.type;
    }
    if (e.kind == K::String) { Type ch; ch.name = "char"; e.type = Type::pointer(ch); return e.type; }
    if (e.kind == K::Name) {
        e.symbol = c.lookup(e.scope, e.text);
        if (!e.symbol) { error("undefined name: " + e.text); e.type.name = "<error>"; return e.type; }
        auto& symbol = c.symbols[e.symbol]; e.type = c.resolveSymbolType(e.symbol, e.token);
        if (!unevaluated) symbol.referenced = true;
        if (symbol.declaration) c.references.push_back({e.token, symbol.declaration});
        if (!unevaluated && fieldDefault && (symbol.kind == Symbol::Kind::Local || symbol.kind == Symbol::Kind::Parameter))
            error("field default cannot reference automatic storage: " + e.text);
        if (!unevaluated && function && (symbol.kind == Symbol::Kind::Local || symbol.kind == Symbol::Kind::Parameter) && symbol.ownerFunction != function->symbol)
            error("nested function cannot capture enclosing local: " + e.text);
        e.addressable = symbol.kind != Symbol::Kind::Section;
        e.writable = !e.type.isConst && symbol.kind != Symbol::Kind::Function && symbol.kind != Symbol::Kind::Section;
        return e.type;
    }
    if (e.kind == K::CompoundLiteral) return e.type;
    if (e.kind == K::Initializer) { error("initializer list requires a declaration, struct assignment, typed call argument, or explicit cast"); return e.type; }
    if (e.kind == K::Cast && e.operands[0]->kind == K::Initializer) {
        e.type = c.resolve(e.type, e.scope, e.token);
        auto found = c.types.find(e.type.name);
        if (e.type.kind == Type::Kind::Value && found != c.types.end() && !found->second.signature) {
            e.kind = K::CompoundLiteral; e.addressable = true; e.writable = !e.type.isConst;
            checkInitializer(*e.operands[0], e.type, c);
        } else if (e.type.kind != Type::Kind::Pointer) error("inline array cast requires a pointer type or a struct type");
        else inlineArray(*e.operands[0], e.type, c);
        return e.type;
    }
    if (e.kind == K::Call) {
        auto& callee = *e.operands[0]; callee.accept(*this, c);
        auto signature = c.signature(callee.type);
        if (signature && signature->interrupt)
            error("interrupt entry cannot be called as a function; use the interrupt instruction");
        if (signature) {
            e.type = signature->result.unqualified();
            auto count = e.operands.size() - 1;
            if (count < signature->parameters.size() || (!signature->variadic && count != signature->parameters.size()))
                error("argument count does not match callback/function signature");
        } else if (callee.type.kind == Type::Kind::Pointer) e.type = word();
        else error("called expression is not a function or pointer");
        for (size_t i = 1; i < e.operands.size(); ++i) {
            auto& argument = *e.operands[i];
            const Type* expected = nullptr;
            if (signature && i <= signature->parameters.size()) {
                expected = &signature->parameters[i - 1];
                if (signature->parameterDeclarations.size() == signature->parameters.size())
                    expected = &signature->parameterDeclarations[i - 1];
            }
            if (argument.kind == K::Initializer) {
                if (!expected) c.errors.add(argument.token, "semantic", signature && signature->variadic
                    ? "variadic inline arrays require an explicit pointer cast"
                    : "raw callback inline arrays require an explicit pointer cast");
                else inlineArray(argument, *expected, c);
            } else {
                // A matching pointer cast keeps a typed signature's fixed array bound.
                bool contextualCast = false;
                if (expected && expected->kind == Type::Kind::Array && argument.kind == K::Cast &&
                    argument.operands[0]->kind == K::Initializer) {
                    argument.type = c.resolve(argument.type, argument.scope, argument.token);
                    if (argument.type.kind == Type::Kind::Pointer && *argument.type.element == *expected->element) {
                        inlineArray(*argument.operands[0], *expected, c); contextualCast = true;
                    }
                }
                if (!contextualCast) argument.accept(*this, c);
            }
            if (signature && i <= signature->parameters.size() && !c.compatible(signature->parameters[i - 1], argument.type))
                error("argument " + std::to_string(i) + " has incompatible type");
            if (signature && signature->variadic && i > signature->parameters.size() && argument.kind != K::Initializer && !c.scalar(argument.type))
                c.errors.add(argument.token, "semantic", "variadic arguments must be scalars or pointers; pass a struct by pointer");
        }
        return e.type;
    }
    if (e.kind == K::Assignment && e.text == "=" && e.operands[1]->kind == K::Initializer) {
        auto& target = *e.operands[0]; target.accept(*this, c);
        auto found = c.types.find(target.type.name);
        if (target.type.kind == Type::Kind::Value && found != c.types.end() && !found->second.signature) {
            // TKYC permits a contextually typed struct list on the RHS of '='.
            // Use a separate compound object so reads from the target see its old value.
            auto literal = std::make_unique<Expression>(); literal->kind = K::CompoundLiteral;
            literal->token = e.operands[1]->token; literal->scope = e.scope; literal->type = target.type;
            literal->addressable = true; literal->writable = !literal->type.isConst;
            checkInitializer(*e.operands[1], target.type, c);
            literal->operands.push_back(std::move(e.operands[1])); e.operands[1] = std::move(literal);
        } else e.operands[1]->accept(*this, c);
    } else for (auto& operand : e.operands) operand->accept(*this, c);
    auto& a = *e.operands[0];
    if (e.kind == K::Cast) {
        e.type = c.resolve(e.type, e.scope, e.token).unqualified();
        if ((!c.scalar(e.type) && !isVoid(e.type)) || (!c.scalar(a.type) && !(a.type.bitSequence && c.numeric(e.type)))) error("cast requires scalar types");
    } else if (e.kind == K::Placement) {
        e.type = a.type;
        if (a.type.kind != Type::Kind::Pointer || !isChar(*a.type.element)) error("string placement requires a char pointer");
        else if (a.type.element->isConst) error("string placement requires writable characters");
    } else if (e.kind == K::Unary) {
        e.type = a.type;
        if (e.text == "&") {
            if (!a.addressable) error("address-of requires an object or function");
            const bool functionName = a.kind == K::Name && a.symbol && c.symbols[a.symbol].kind == Symbol::Kind::Function;
            if (!(c.signature(a.type) && functionName)) e.type = Type::pointer(a.type.kind == Type::Kind::Array ? *a.type.element : a.type);
        } else if (e.text == "*") {
            if (c.signature(a.type)) { e.type = a.type; e.addressable = true; }
            else if (a.type.kind != Type::Kind::Pointer && a.type.kind != Type::Kind::Array) error("dereference requires a pointer");
            else { e.type = *a.type.element; e.addressable = true; e.writable = !e.type.isConst && !isVoid(e.type); if (isVoid(e.type)) error("cannot dereference void*"); }
        } else if (e.text == "!") { if (!c.scalar(a.type)) error("logical not requires a scalar"); e.type = word(); }
        else if (e.text == "~") { if (!c.integer(a.type)) error("bitwise not requires an integer"); e.type = common(a.type, word()); }
        else if (e.text == "$") { if (!c.integer(a.type)) error("square root requires an integer"); e.type = word(); e.type.name = "uint32"; }
        else { if (!c.numeric(a.type)) error("unary arithmetic requires a number"); e.type = common(a.type, word()); }
    } else if (e.kind == K::BitExtract) {
        e.type = a.type.unqualified();
        if (e.operands.size() == 1) {
            // Expand [:] after the source type is known, retaining normal range
            // checks, write semantics, and one-time runtime operand evaluation.
            const auto width = c.numeric(a.type) ? c.sizeOf(a.type, e.token) * 8 : 1;
            for (auto bound : {0u, width - 1}) {
                auto literal = std::make_unique<Expression>(); literal->kind = K::Integer;
                literal->token = e.token; literal->scope = e.scope;
                literal->text = std::to_string(bound); literal->type = word();
                e.operands.push_back(std::move(literal));
            }
        }
        // A range is writable like a bit-field, but never has a byte address.
        e.writable = c.numeric(a.type) && a.addressable && a.writable;
        if (!c.numeric(a.type)) error("bit extraction requires a primitive value (not an array, pointer, struct, or function)");
        // Function designators share the name of their return type in the AST.
        if (a.kind == K::Name && a.symbol && c.symbols[a.symbol].kind == Symbol::Kind::Function)
            error("bit extraction requires a primitive value, not a function");
        if (!c.integer(e.operands[1]->type) || !c.integer(e.operands[2]->type))
            error("bit extraction bounds must be integers");
        if (c.numeric(a.type)) {
            const auto bits = c.sizeOf(a.type, e.token) * 8;
            auto low = c.constant(*e.operands[1]), high = c.constant(*e.operands[2]);
            if ((low && (*low < 0 || uint64_t(*low) >= bits)) ||
                (high && (*high < 0 || uint64_t(*high) >= bits)))
                error("bit extraction bounds must be within 0.." + std::to_string(bits - 1));
            if (low && high && *low > *high) error("bit extraction lower bound must not exceed higher bound");
            if (low && high && *low >= 0 && *high >= *low && uint64_t(*high) < bits)
                e.bitWidth = uint32_t(*high - *low + 1);
        }
    } else if (e.kind == K::BitConcat) {
        e.type.name = "uint32";
        for (auto& operand : e.operands) {
            if (operand->kind == K::BitExtract || operand->kind == K::BitConcat || operand->kind == K::BitField) continue;
            auto constant = c.integer(operand->type) ? c.constant(*operand) : std::optional<int64_t>{};
            if (!constant) {
                error("bit concatenation operands require an explicit bit range or an integer constant");
                continue;
            }
            uint32_t bits = uint32_t(*constant), width = 1;
            while (bits >>= 1) ++width;
            operand->bitWidth = width;
        }
        if (e.operands[0]->bitWidth && e.operands[1]->bitWidth)
            e.bitWidth = std::min(32u, *e.operands[0]->bitWidth + *e.operands[1]->bitWidth);
    } else if (e.kind == K::Index) {
        if (a.type.kind != Type::Kind::Array && a.type.kind != Type::Kind::Pointer) error("index requires an array or pointer");
        else { e.type = *a.type.element; c.sizeOf(e.type, e.token); e.addressable = true; e.writable = !e.type.isConst && (a.type.kind == Type::Kind::Pointer || a.writable); }
        if (!c.integer(e.operands[1]->type)) error("array index must be an integer");
    } else if (e.kind == K::Member) {
        Type base = a.type.kind == Type::Kind::Pointer ? *a.type.element : a.type;
        if (base.bitSequence) {
            Variable* field = nullptr;
            for (auto& candidate : base.bitSequence->fields) if (candidate->name == e.text) field = candidate.get();
            if (!field) error("unknown bitseq field: " + e.text);
            else {
                e.kind = K::BitField; e.bitField = field; e.type = field->type;
                e.bitWidth = field->bitCount;
                if (base.isConst) e.type = e.type.qualified();
                auto backing = base; backing.bitSequence.reset();
                e.writable = !e.type.isConst && !c.containsConst(backing) &&
                    (a.type.kind == Type::Kind::Pointer || (a.addressable && a.writable));
                c.references.push_back({e.token, field});
            }
            return e.type;
        }
        if (base.kind == Type::Kind::Value && c.types.count(base.name)) c.layoutType(base.name, e.token);
        auto found = c.types.find(base.name);
        if (base.kind != Type::Kind::Value || found == c.types.end() || !found->second.fields.count(e.text)) error("unknown struct member: " + e.text);
        else {
            e.type = found->second.fields.at(e.text).first;
            if (auto* structure = dynamic_cast<StructDefinition*>(found->second.node))
                for (auto& field : structure->fields) if (field->name == e.text) c.references.push_back({e.token, field.get()});
            if (base.isConst) e.type = e.type.qualified();
            e.addressable = a.type.kind == Type::Kind::Pointer || a.addressable;
            e.writable = !e.type.isConst && (a.type.kind == Type::Kind::Pointer || a.writable);
        }
    } else if (e.kind == K::Update) {
        e.type = a.type.unqualified();
        if (!a.writable || a.type.kind == Type::Kind::Array || (!c.numeric(a.type) && a.type.kind != Type::Kind::Pointer)) error("update requires a writable scalar");
        if (a.type.kind == Type::Kind::Pointer) c.sizeOf(*a.type.element, e.token);
    } else if (e.kind == K::Assignment) {
        auto& b = *e.operands[1]; e.type = a.type.unqualified();
        if (!a.writable || c.containsConst(a.type) || a.type.kind == Type::Kind::Array) error("assignment requires a writable non-array target");
        bool stringStore = e.text == "=" && a.kind != K::BitExtract && a.kind != K::BitField && isChar(a.type) && b.kind == K::String;
        if (e.text == "=") { if (!stringStore && !c.compatible(a.type, b.type)) error("assignment has incompatible types"); }
        else if (e.text == "**=") {
            if (!c.integer(a.type) || !c.integer(b.type)) error("exponentiation requires integer operands");
        }
        else if ((e.text == "+=" || e.text == "-=") && a.type.kind == Type::Kind::Pointer && c.integer(b.type)) c.sizeOf(*a.type.element, e.token);
        else {
            bool bits = e.text == "%=" || e.text == "<<=" || e.text == ">>=" || e.text == "&=" || e.text == "|=" || e.text == "^=";
            if (!c.numeric(a.type) || !c.numeric(b.type) || (bits && (!c.integer(a.type) || !c.integer(b.type)))) error("invalid operands for compound assignment");
        }
    } else if (e.kind == K::Binary) {
        auto& b = *e.operands[1]; auto op = e.text;
        bool logical = op == "&&" || op == "||";
        bool compare = op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
        bool bitwise = op == "%" || op == "<<" || op == ">>" || op == "&" || op == "|" || op == "^";
        Type left = a.type.kind == Type::Kind::Array ? Type::pointer(*a.type.element) : a.type;
        Type right = b.type.kind == Type::Kind::Array ? Type::pointer(*b.type.element) : b.type;
        if (op == "**") {
            e.type.name = "uint32";
            if (!c.integer(left) || !c.integer(right)) error("exponentiation requires integer operands");
        }
        else if (logical) { e.type = word(); if (!c.scalar(left) || !c.scalar(right)) error("logical operands must be scalar"); }
        else if (compare) {
            e.type = word();
            if (!c.scalar(left) || !c.scalar(right) || (!c.compatible(left, right) && !c.compatible(right, left))) error("incompatible comparison operands");
        } else if ((op == "+" || op == "-") && left.kind == Type::Kind::Pointer && c.integer(right)) {
            e.type = left.unqualified(); c.sizeOf(*left.element, e.token);
        } else if (op == "+" && right.kind == Type::Kind::Pointer && c.integer(left)) {
            e.type = right.unqualified(); c.sizeOf(*right.element, e.token);
        } else if (op == "-" && left.kind == Type::Kind::Pointer && right.kind == Type::Kind::Pointer &&
                   left.element->unqualified() == right.element->unqualified()) {
            e.type = word(); c.sizeOf(*left.element, e.token);
        } else {
            e.type = common(left, op == "<<" || op == ">>" ? word() : right);
            if (!c.numeric(left) || !c.numeric(right) || (bitwise && (!c.integer(left) || !c.integer(right)))) error("invalid binary operands for " + op);
        }
    }
    return e.type;
}
}
