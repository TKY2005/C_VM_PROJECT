#include<Parser/Parser.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>
#include<cctype>
#include<map>
#include<stdexcept>

namespace tky {
namespace {
struct ParseFailure {};
std::vector<NodePtr> single(NodePtr node) {
    std::vector<NodePtr> nodes; nodes.push_back(std::move(node)); return nodes;
}
void append(std::vector<NodePtr>& destination, std::vector<NodePtr> nodes) {
    for (auto& node : nodes) destination.push_back(std::move(node));
}
bool requiresSemanticCheck(const Expression& expression) {
    if (expression.kind == Expression::Kind::Sizeof || expression.kind == Expression::Kind::BitExtract ||
        expression.kind == Expression::Kind::BitConcat) return true;
    for (const auto& operand : expression.operands) if (requiresSemanticCheck(*operand)) return true;
    return false;
}
const std::map<std::string, int> precedence {
    {"=",1},{"+=",1},{"-=",1},{"*=",1},{"**=",1},{"/=",1},{"%=",1},{"<<=",1},{">>=",1},{"&=",1},{"^=",1},{"|=",1},
    {"||",2},{"&&",3},{"|",4},{"^",5},{"&",6},{"==",7},{"!=",7},{"<",8},{"<=",8},{">",8},{">=",8},
    {"<<",9},{">>",9},{"@",10},{"+",11},{"-",11},{"*",12},{"/",12},{"%",12},{"**",13}
};
}
Parser::Parser(std::vector<Token> input, ErrorBucket& bucket, bool allowIncomplete)
    : tokens(std::move(input)), errors(bucket), incomplete(allowIncomplete) {
    if (tokens.empty() || tokens.back().type != TokenType::End) tokens.push_back(Token{});
}
const Token& Parser::peek(size_t offset) const { return tokens[std::min(current + offset, tokens.size() - 1)]; }
Token Parser::advance() {
    Token token = peek();
    if (result) result->tokenScopes[current] = scopeStack.back();
    if (token.type != TokenType::End) ++current;
    return token;
}
bool Parser::match(const std::string& text) { if (peek().tokenstr != text) return false; advance(); return true; }
Token Parser::consume(const std::string& text) {
    if (incomplete && text == "}" && peek().type == TokenType::End) {
        errors.add(peek(), "parser", "expected '}'");
        result->tokenScopes[current] = scopeStack.back();
        return peek();
    }
    if (peek().tokenstr != text) fail("expected '" + text + "'");
    return advance();
}
Token Parser::name() { if (peek().type != TokenType::Name) fail("expected a name"); return advance(); }
void Parser::fail(const std::string& message) { errors.add(peek(), "parser", message); throw ParseFailure{}; }
void Parser::synchronize(size_t start) {
    // Leave a closing brace for the owning block. Always make progress otherwise.
    int braces = 0;
    for (size_t i = start; i < current; ++i) {
        if (tokens[i].tokenstr == "{") ++braces;
        if (tokens[i].tokenstr == "}") --braces;
    }
    while (peek().type != TokenType::End) {
        if (peek().type == TokenType::SourceBoundary) { advance(); return; }
        auto text = peek().tokenstr;
        if (braces <= 0 && text == "}") return;
        if (braces <= 0 && text == ";") { advance(); return; }
        if (current > start && braces <= 0 &&
            (startsType() || text == "static" || text == "extern" || text == "private" || text == "__entry" || text == "struct" || text == "funcptr" || text == "return" || text == "if" ||
             text == "for" || text == "while" || text == "switch" || text == "case" || text == "default")) return;
        if (text == "{") ++braces;
        if (text == "}") --braces;
        advance();
    }
}
void Parser::collectTypeNames() {
    int depth = 0;
    auto& names = typeNames[scopeStack.back()];
    for (size_t i = current; i + 1 < tokens.size(); ++i) {
        const auto& text = tokens[i].tokenstr;
        if (text == "}" && depth == 0) break;
        if (depth == 0 && (text == "struct" || text == "funcptr") && tokens[i + 1].type == TokenType::Name)
            names.insert(tokens[i + 1].tokenstr);
        if (text == "{") ++depth;
        if (text == "}") --depth;
    }
}
void Parser::enterScope() {
    size_t id = result->scopeParents.size();
    result->scopeParents.push_back(scopeStack.back());
    scopeStack.push_back(id); typeNames.emplace_back();
}
void Parser::leaveScope() { scopeStack.pop_back(); }
bool Parser::startsType() const {
    if (peek().tokenstr == "const") return true;
    if (peek().tokenstr == "struct") return true;
    if (peek().type == TokenType::Type) return true;
    if (peek().type != TokenType::Name) return false;
    for (auto scope : scopeStack) if (typeNames[scope].count(peek().tokenstr)) return true;
    return false;
}
Type Parser::type(bool signature) {
    bool constant = false;
    while (match("const")) constant = true;
    if (!(startsType() || (signature && peek().type == TokenType::Name))) fail("expected a type");
    const bool tagged = match("struct");
    if (tagged && peek().type != TokenType::Name) fail("expected a struct name");
    auto typeName = advance();
    if (typeName.type == TokenType::Name) result->typeReferences.push_back({typeName, scopeStack.back()});
    Type value; value.name = typeName.tokenstr;
    if (value.name == "int") value.name = "int32";
    if (value.name == "uint") value.name = "uint32";
    if (value.name == "float") value.name = "float32";
    while (match("const")) constant = true;
    if (constant) value = value.qualified();
    while (true) {
        if (match("*")) value = Type::pointer(value);
        else if (match("**")) value = Type::pointer(Type::pointer(value));
        else if (match("const")) value = value.qualified();
        else if (match("[")) {
            std::optional<uint32_t> bound;
            std::shared_ptr<Expression> pending;
            if (peek().tokenstr != "]") {
                auto expr = expression();
                CompilerContext constants;
                constants.scopeParents = result->scopeParents;
                auto evaluated = constants.constant(*expr);
                if (evaluated && (*evaluated <= 0 || uint64_t(*evaluated) > UINT32_MAX))
                    fail("array bound must be a positive 32-bit integer constant expression");
                // Even a short-circuited sizeof operand must be type-checked.
                if (evaluated && !requiresSemanticCheck(*expr)) bound = uint32_t(*evaluated);
                else pending = std::move(expr);
            }
            consume("]"); value = Type::array(value, bound);
            value.boundExpression = std::move(pending);
        } else break;
    }
    return value;
}
ExprPtr Parser::make(Expression::Kind kind, Token token, std::string text) {
    auto expr = std::make_unique<Expression>(); expr->kind = kind; expr->token = std::move(token);
    expr->text = std::move(text); expr->scope = scopeStack.back(); return expr;
}
std::unique_ptr<ParseResult> Parser::parse() {
    result = std::make_unique<ParseResult>(); result->tokenScopes.resize(tokens.size());
    typeNames.resize(1); collectTypeNames();
    while (peek().type != TokenType::End) {
        if (peek().type == TokenType::SourceBoundary) { advance(); continue; }
        size_t start = current;
        try { append(result->declarations, declaration(true)); }
        catch (const ParseFailure&) { scopeStack.resize(1); synchronize(start); }
        if (current == start) advance();
    }
    return std::move(result);
}
ExprPtr Parser::parseExpressionFragment(size_t scope, const std::set<std::string>& knownTypes) {
    result = std::make_unique<ParseResult>(); result->tokenScopes.resize(tokens.size());
    scopeStack = {scope}; typeNames.resize(scope + 1); typeNames[scope] = knownTypes;
    try {
        auto node = expression();
        if (peek().type == TokenType::End && !errors.hasFailed()) return node;
    } catch (const ParseFailure&) {}
    return {};
}
std::unique_ptr<Variable> Parser::variable(Type value, Token token, bool terminator) {
    auto node = std::make_unique<Variable>(); node->token = token; node->scope = scopeStack.back();
    node->name = token.tokenstr; node->type = std::move(value);
    if (match("=")) {
        if (match("bitseq")) {
            auto sequence = std::make_shared<BitSequence>(); sequence->token = tokens[current - 1];
            sequence->scope = scopeStack.back(); consume("{");
            if (peek().tokenstr != "}") do {
                auto field = std::make_unique<Variable>(); field->scope = scopeStack.back(); field->field = true;
                if (peek().type == TokenType::Name && peek(1).tokenstr == ":") {
                    field->token = name(); field->name = field->token.tokenstr; field->type.name = "uint32";
                    consume(":"); field->bitSize = expression();
                } else {
                    field->type = type(); field->token = name(); field->name = field->token.tokenstr;
                }
                field->endToken = tokens[current - 1]; sequence->fields.push_back(std::move(field));
            } while (match(",") && peek().tokenstr != "}");
            sequence->endToken = consume("}"); node->type.bitSequence = std::move(sequence);
        } else node->initializer = initializer();
        // The declaration-only placement syntax requires a pointer cast, including grouped casts.
        if (node->initializer && peek().type == TokenType::String) {
            if (node->initializer->kind != Expression::Kind::Cast || node->initializer->type.kind != Type::Kind::Pointer)
                fail("string placement requires a pointer cast");
            auto placement = make(Expression::Kind::Placement, node->initializer->token);
            placement->operands.push_back(std::move(node->initializer));
            placement->operands.push_back(primary()); node->initializer = std::move(placement);
        }
    }
    if (terminator) consume(";");
    node->endToken = tokens[current - 1];
    return node;
}
std::vector<std::unique_ptr<Variable>> Parser::variables(Type value, Token identifier, bool terminator) {
    std::vector<std::unique_ptr<Variable>> nodes;
    nodes.push_back(variable(value, std::move(identifier), false));
    while (match(",")) nodes.push_back(variable(value, name(), false));
    if (terminator) consume(";");
    return nodes;
}
std::vector<NodePtr> Parser::declaration(bool global) {
    Token token = peek();
    StorageClass storage = StorageClass::Automatic;
    FunctionMode mode = FunctionMode::Normal;
    bool privateLinkage = false, entry = false, attributed = false;
    while (true) {
        const auto modifier = peek().tokenstr;
        if (modifier == "private") {
            if (privateLinkage) fail("private cannot be repeated");
            if (!global) fail("private is only allowed at file scope");
            advance(); privateLinkage = true;
        } else if (modifier == "static" || modifier == "extern") {
            if (storage != StorageClass::Automatic) fail("storage classes cannot be repeated or combined");
            storage = advance().tokenstr == "static" ? StorageClass::Static : StorageClass::Extern;
        } else if (modifier == "__interrupt" || modifier == "__freestanding" || modifier == "__entry") {
            if (attributed) fail("function attributes cannot be repeated or combined");
            advance(); attributed = true; entry = modifier == "__entry";
            mode = modifier == "__interrupt" ? FunctionMode::Interrupt : FunctionMode::Freestanding;
        } else break;
    }
    if (privateLinkage && storage == StorageClass::Extern) fail("private and extern cannot be combined");
    if ((attributed || storage != StorageClass::Automatic || privateLinkage) &&
        (!startsType() || (peek().tokenstr == "struct" && (peek(2).tokenstr == "{" || peek(2).tokenstr == ";"))))
        fail(attributed ? "function attribute requires a function definition" : "storage class requires a variable declaration");
    if (peek().tokenstr == "__asm") return single(statement());
    if (match("import")) {
        if (!global) fail("imports are only allowed at file scope");
        auto node = std::make_unique<Import>(); node->token = token;
        if (peek().type != TokenType::String) fail("expected import path string");
        node->pathToken = advance(); node->path = decodeString(node->pathToken);
        match(";"); return single(std::move(node));
    }
    if (match("[")) {
        if (!global) fail("layout directives are only allowed at file scope");
        auto node = std::make_unique<Directive>(); node->token = token;
        node->name = advance().tokenstr;
        if (node->name == "SECTION") {
            if (match("DEFAULT")) node->none = true;
            else {
                if (peek().type != TokenType::String) fail("expected section string or DEFAULT");
                node->section = decodeString(advance());
                if (node->section.empty()) fail("section name cannot be empty");
                auto validFirst = [](unsigned char ch) { return std::isalpha(ch) || ch == '_'; };
                auto sectionName = node->section;
                if (sectionName.front() == '.') sectionName.erase(0, 1);
                if (sectionName.empty() || !validFirst(static_cast<unsigned char>(sectionName.front())) ||
                    sectionName.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.") != std::string::npos)
                    fail("section name must be an assembly identifier");
                while (match(",")) {
                    auto attribute = advance().tokenstr;
                    if (attribute != "readonly" && attribute != "write" && attribute != "exec" && attribute != "noexec" && attribute != "bss")
                        fail("unknown section attribute: " + attribute);
                    node->attributes.push_back(std::move(attribute));
                }
            }
        } else if (node->name == "ADDRESS" || node->name == "ALIGN") {
            if (node->name == "ALIGN" && match("NONE")) node->none = true;
            else node->expression = expression();
        } else fail("unknown layout directive");
        consume("]"); return single(std::move(node));
    }
    if (peek().tokenstr == "struct" && (peek(2).tokenstr == "{" || peek(2).tokenstr == ";")) {
        if (mode != FunctionMode::Normal) fail("function attribute requires a function declaration or definition");
        advance();
        auto node = std::make_unique<StructDefinition>(); node->token = token; node->scope = scopeStack.back();
        node->token = name(); node->name = node->token.tokenstr;
        if (peek().tokenstr == ";") {
            node->forward = true; node->endToken = advance(); return single(std::move(node));
        }
        consume("{");
        while (peek().type != TokenType::End && peek().type != TokenType::SourceBoundary && peek().tokenstr != "}") {
            size_t start = current;
            try {
                auto fieldType = type(); auto fieldName = name();
                for (auto& field : variables(std::move(fieldType), fieldName)) {
                    field->field = true; node->fields.push_back(std::move(field));
                }
            } catch (const ParseFailure&) { synchronize(start); }
            if (current == start && peek().tokenstr != "}") advance();
        }
        node->endToken = consume("}"); match(";"); return single(std::move(node));
    }
    if (match("funcptr")) {
        auto node = std::make_unique<FunctionPointerDefinition>(); node->token = token; node->scope = scopeStack.back();
        node->token = name(); node->name = node->token.tokenstr; consume("->"); node->returnType = type(true); consume("(");
        if (peek().tokenstr != ")") do {
            if (match("...")) {
                node->variadic = true;
                if (peek().tokenstr != ")") fail("variadic marker must be last in callback signature");
                break;
            }
            node->parameters.push_back(type(true));
        } while (match(","));
        consume(")"); node->endToken = consume(";"); return single(std::move(node));
    }
    if (startsType()) {
        auto value = type(); auto identifier = name();
        if (match("(")) {
            if (storage == StorageClass::Static) fail("storage classes currently apply only to variables; use private for functions");
            if (storage == StorageClass::Extern && !global) fail("extern functions are only allowed at file scope");
            auto node = std::make_unique<Function>(); node->token = identifier; node->scope = scopeStack.back();
            node->mode = mode;
            node->storage = storage; node->privateLinkage = privateLinkage; node->entry = entry;
            node->name = identifier.tokenstr; node->returnType = std::move(value); enterScope();
            if (peek().tokenstr == "void" && peek(1).tokenstr == ")") advance();
            if (peek().tokenstr != ")") do {
                if (match("...")) {
                    Type slot; slot.name = "uint32";
                    auto parameter = variable(Type::pointer(slot), name(), false);
                    if (parameter->initializer) fail("variadic parameter cannot have an initializer");
                    parameter->parameter = true; node->parameters.push_back(std::move(parameter));
                    node->variadic = true;
                    if (peek().tokenstr != ")") fail("variadic parameter must be last and cannot have an initializer");
                    break;
                }
                auto parameterType = type(true); auto identifierToken = peek();
                if (peek().type == TokenType::Name) identifierToken = name();
                else if (peek().tokenstr == "," || peek().tokenstr == ")") identifierToken.tokenstr.clear();
                else fail("expected a name, ',' or ')'");
                auto parameter = variable(std::move(parameterType), identifierToken, false);
                if (parameter->initializer) fail("parameter initializers are not supported");
                parameter->parameter = true; node->parameters.push_back(std::move(parameter));
            } while (match(","));
            consume(")");
            if (peek().tokenstr == ";") node->endToken = advance();
            else {
                for (const auto& parameter : node->parameters)
                    if (parameter->name.empty()) fail("function definition requires parameter names");
                node->body = block(false); node->endToken = node->body->endToken;
            }
            leaveScope(); return single(std::move(node));
        }
        if (mode != FunctionMode::Normal) fail("function attribute requires a function definition");
        std::vector<NodePtr> nodes;
        for (auto& variableNode : variables(std::move(value), identifier)) {
            variableNode->storage = storage;
            variableNode->privateLinkage = privateLinkage;
            if (storage == StorageClass::Extern && variableNode->initializer)
                errors.add(variableNode->token, "parser", "extern variable cannot have an initializer");
            nodes.push_back(std::move(variableNode));
        }
        return nodes;
    }
    if (global) fail("expected a declaration, import or layout directive");
    return single(statement());
}
std::unique_ptr<Block> Parser::block(bool newScope) {
    Token token = consume("{"); if (newScope) enterScope(); collectTypeNames();
    auto node = std::make_unique<Block>(); node->token = token; node->scope = scopeStack.back();
    while (peek().type != TokenType::End && peek().type != TokenType::SourceBoundary && peek().tokenstr != "}") {
        size_t start = current, depth = scopeStack.size();
        try { append(node->statements, declaration()); }
        catch (const ParseFailure&) { scopeStack.resize(depth); synchronize(start); }
        if (current == start && peek().tokenstr != "}") advance();
    }
    node->endToken = consume("}"); if (newScope) leaveScope(); return node;
}
NodePtr Parser::statement() {
    if (peek().tokenstr == "{") return block();
    Token token = peek();
    auto node = std::make_unique<Statement>(); node->token = token; node->scope = scopeStack.back();
    auto scopedBody = [&]() -> NodePtr {
        if (peek().tokenstr == "{") return block();
        enterScope();
        auto wrapper = std::make_unique<Block>(); wrapper->token = peek(); wrapper->scope = scopeStack.back();
        append(wrapper->statements, declaration()); leaveScope(); return wrapper;
    };
    if (match(";")) return node;
    if (match("__asm")) {
        node->kind = Statement::Kind::Assembly;
        const bool braced = match("{");
        while (peek().type == TokenType::Assembly) node->assembly.push_back(advance());
        if (braced) consume("}");
        else if (node->assembly.empty()) fail("expected an instruction after __asm");
        return node;
    }
    if (match("return")) {
        node->kind = Statement::Kind::Return;
        if (peek().tokenstr != ";") node->expression = expression();
        consume(";"); return node;
    }
    if (match("break")) { node->kind = Statement::Kind::Break; consume(";"); return node; }
    if (match("if")) {
        node->kind = Statement::Kind::If; consume("("); node->expression = expression(); consume(")");
        node->body = scopedBody(); if (match("else")) node->alternative = scopedBody(); return node;
    }
    if (match("while")) {
        node->kind = Statement::Kind::While; consume("("); node->expression = expression(); consume(")");
        node->body = scopedBody(); return node;
    }
    if (match("for")) {
        node->kind = Statement::Kind::For; enterScope(); node->scope = scopeStack.back(); consume("(");
        if (startsType() || peek().tokenstr == "static" || peek().tokenstr == "extern") {
            StorageClass storage = StorageClass::Automatic;
            if (peek().tokenstr == "static" || peek().tokenstr == "extern") {
                storage = advance().tokenstr == "static" ? StorageClass::Static : StorageClass::Extern;
                if (peek().tokenstr == "static" || peek().tokenstr == "extern")
                    fail("storage classes cannot be repeated or combined");
            }
            auto value = type(); auto identifier = name();
            auto initializers = variables(std::move(value), identifier, false);
            for (auto& variableNode : initializers) {
                variableNode->storage = storage;
                if (storage == StorageClass::Extern && variableNode->initializer)
                    errors.add(variableNode->token, "parser", "extern variable cannot have an initializer");
            }
            if (initializers.size() == 1) node->initializer = std::move(initializers.front());
            else {
                // A declaration sequence shares the existing for scope; it introduces
                // no extra lexical scope and each initializer runs in source order.
                auto sequence = std::make_unique<Block>(); sequence->token = identifier; sequence->scope = scopeStack.back();
                for (auto& variableNode : initializers) sequence->statements.push_back(std::move(variableNode));
                node->initializer = std::move(sequence);
            }
        } else if (peek().tokenstr != ";") {
            auto init = std::make_unique<Statement>(); init->kind = Statement::Kind::Expression;
            init->token = peek(); init->scope = scopeStack.back();
            do { init->updates.push_back(expression()); } while (match(","));
            node->initializer = std::move(init);
        }
        consume(";");
        std::vector<ExprPtr> second;
        if (peek().tokenstr != ";" && peek().tokenstr != ")")
            do { second.push_back(expression()); } while (match(","));
        if (match(";")) {
            if (second.size() > 1) fail("expected a single for condition");
            if (!second.empty()) node->expression = std::move(second.front());
            if (peek().tokenstr != ")") do { node->updates.push_back(expression()); } while (match(","));
        } else {
            // TKYC shorthand: for (condition; updates) == for (; condition; updates).
            if (node->initializer) {
                auto* condition = dynamic_cast<Statement*>(node->initializer.get());
                if (!condition || condition->updates.size() != 1) fail("expected ';' after for condition");
                node->expression = std::move(condition->updates.front());
                node->initializer.reset();
            }
            node->updates = std::move(second);
        }
        consume(")"); node->body = scopedBody(); leaveScope(); return node;
    }
    if (match("switch")) {
        node->kind = Statement::Kind::Switch; consume("("); node->expression = expression(); consume(")");
        consume("{"); enterScope(); collectTypeNames(); bool hasDefault = false;
        while (peek().tokenstr != "}" && peek().type != TokenType::End) {
            auto clause = std::make_unique<Statement>(); clause->token = peek(); clause->scope = scopeStack.back();
            clause->kind = Statement::Kind::Case;
            if (match("case")) clause->expression = expression();
            else if (match("default")) {
                if (hasDefault) errors.add(clause->token, "parser", "duplicate default label");
                hasDefault = true;
            } else fail("expected case or default label");
            consume(":"); auto body = std::make_unique<Block>(); body->scope = scopeStack.back(); body->token = clause->token;
            while (peek().type != TokenType::End && peek().tokenstr != "}" && peek().tokenstr != "case" && peek().tokenstr != "default") {
                size_t start = current, depth = scopeStack.size();
                try { append(body->statements, declaration()); }
                catch (const ParseFailure&) { scopeStack.resize(depth); synchronize(start); }
                if (current == start && peek().tokenstr != "}") advance();
            }
            clause->body = std::move(body); node->cases.push_back(std::move(clause));
        }
        consume("}"); leaveScope(); return node;
    }
    node->kind = Statement::Kind::Expression; node->expression = expression(); consume(";"); return node;
}
ExprPtr Parser::initializer() {
    if (peek().tokenstr != "{") return expression();
    auto node = make(Expression::Kind::Initializer, advance());
    if (peek().tokenstr != "}") {
        do {
            std::vector<Expression::Designator> designators;
            while (peek().tokenstr == "." || peek().tokenstr == "[") {
                Expression::Designator designator; designator.token = advance();
                if (designator.token.tokenstr == ".") {
                    designator.token = name(); designator.member = designator.token.tokenstr;
                }
                else { designator.index = expression(); consume("]"); }
                designators.push_back(std::move(designator));
            }
            if (!designators.empty()) consume("=");
            auto value = initializer(); value->designators = std::move(designators);
            node->operands.push_back(std::move(value));
        } while (match(",") && peek().tokenstr != "}");
    }
    consume("}"); return node;
}
ExprPtr Parser::expression(int minimum) {
    auto left = unary();
    while (true) {
        auto found = precedence.find(peek().tokenstr);
        if (found == precedence.end() || found->second < minimum) break;
        Token op = advance(); int level = found->second;
        auto node = make(level == 1 ? Expression::Kind::Assignment : op.tokenstr == "@" ? Expression::Kind::BitConcat : Expression::Kind::Binary, op, op.tokenstr);
        node->operands.push_back(std::move(left));
        node->operands.push_back(expression(level == 1 || op.tokenstr == "**" ? level : level + 1)); left = std::move(node);
    }
    return left;
}
ExprPtr Parser::unary() {
    auto text = peek().tokenstr;
    // Longest-match exponentiation tokens still represent two dereferences in
    // prefix position, just as they represent two pointer suffixes in a type.
    if (text == "**") {
        auto token = advance(); token.tokenstr = "*"; token.sourceLength = 1;
        auto outer = make(Expression::Kind::Unary, token, "*");
        ++token.column; ++token.sourceOffset;
        auto inner = make(Expression::Kind::Unary, token, "*");
        inner->operands.push_back(unary()); outer->operands.push_back(std::move(inner));
        return outer;
    }
    if (text == "sizeof") {
        auto node = make(Expression::Kind::Sizeof, advance());
        if (peek().tokenstr == "(") {
            size_t saved = current; advance(); bool isType = startsType(); current = saved;
            if (isType) {
                advance(); node->sizeofType = type(); consume(")");
                // sizeof (S){...} measures the compound literal, a postfix expression.
                if (peek().tokenstr == "{") {
                    auto literal = make(Expression::Kind::Cast, node->token);
                    literal->type = node->sizeofType; literal->operands.push_back(initializer());
                    node->operands.push_back(postfix(std::move(literal)));
                }
                return node;
            }
        }
        node->operands.push_back(unary()); return node;
    }
    if (text == "+" || text == "-" || text == "!" || text == "~" || text == "$" || text == "*" || text == "&" || text == "++" || text == "--") {
        Token token = advance();
        auto node = make(text == "++" || text == "--" ? Expression::Kind::Update : Expression::Kind::Unary, token, text);
        node->operands.push_back(unary()); return node;
    }
    if (text == "(") {
        size_t saved = current; advance(); bool isType = startsType(); current = saved;
        if (isType) {
            Token token = advance(); auto node = make(Expression::Kind::Cast, token);
            node->type = type(); consume(")");
            // A compound literal is a postfix expression: (Pair){1, 2}.field.
            if (peek().tokenstr == "{") {
                node->operands.push_back(initializer()); return postfix(std::move(node));
            }
            node->operands.push_back(unary()); return node;
        }
    }
    return postfix();
}
ExprPtr Parser::postfix(ExprPtr value) {
    if (!value) value = primary();
    while (true) {
        Token token = peek(); ExprPtr node;
        if (match("(")) {
            node = make(Expression::Kind::Call, token); node->operands.push_back(std::move(value));
            if (peek().tokenstr != ")") do { node->operands.push_back(expression()); } while (match(","));
            consume(")");
        } else if (match("[")) {
            node = make(Expression::Kind::Index, token); node->operands.push_back(std::move(value));
            if (match(":")) {
                node->kind = Expression::Kind::BitExtract; node->text = "[:]";
            } else {
                node->operands.push_back(expression());
                if (match(":")) {
                    node->kind = Expression::Kind::BitExtract;
                    node->operands.push_back(expression());
                }
            }
            node->endToken = consume("]");
        } else if (match(".")) {
            auto member = name();
            node = make(Expression::Kind::Member, member, member.tokenstr); node->operands.push_back(std::move(value));
        } else if (match("++") || match("--")) {
            node = make(Expression::Kind::Update, token, token.tokenstr); node->postfix = true; node->operands.push_back(std::move(value));
        } else break;
        value = std::move(node);
    }
    return value;
}
ExprPtr Parser::primary() {
    if (peek().tokenstr == "{") return initializer();
    Token token = advance();
    if (token.type == TokenType::Integer) return make(Expression::Kind::Integer, token, token.tokenstr);
    if (token.type == TokenType::Float) return make(Expression::Kind::Float, token, token.tokenstr);
    if (token.type == TokenType::String) return make(Expression::Kind::String, token, decodeString(token));
    if (token.type == TokenType::Name) return make(Expression::Kind::Name, token, token.tokenstr);
    if (token.tokenstr == "(") { auto value = expression(); consume(")"); return value; }
    errors.add(token, "parser", "expected an expression"); throw ParseFailure{};
}
}
