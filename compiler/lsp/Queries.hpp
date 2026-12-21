#ifndef TKYC_LSP_QUERIES_HPP
#define TKYC_LSP_QUERIES_HPP

#include "Index.hpp"

namespace tky::lsp {
inline bool identifierPart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Only lexical exclusion is done here. Expression syntax and type resolution
// remain the compiler's responsibility, including casts, calls and subscripts.
inline bool excludedCursor(const std::string& text, size_t byte) {
    bool lineStart = true;
    for (size_t i = 0; i < text.size();) {
        size_t start = i;
        if (text[i] == '\n') { lineStart = true; ++i; continue; }
        if (lineStart && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r')) { ++i; continue; }
        bool line = false, region = false, closed = false;
        if ((lineStart && text[i] == '#') || text.compare(i, 2, "//") == 0) {
            line = region = true;
            while (i < text.size() && text[i] != '\n') ++i;
        } else if (text.compare(i, 2, "/*") == 0) {
            region = true; i += 2;
            while (i < text.size() && text.compare(i, 2, "*/") != 0) ++i;
            closed = i < text.size(); if (closed) i += 2;
        } else if (text[i] == '"' || text[i] == '\'') {
            region = true; char quote = text[i++];
            while (i < text.size() && text[i] != '\n' && text[i] != '\r') {
                if (text[i] == '\\') { i = std::min(i + 2, text.size()); continue; }
                if (text[i++] == quote) { closed = true; break; }
            }
        } else if (text.compare(i, 5, "__asm") == 0 && (i == 0 || !identifierPart(text[i - 1])) &&
                   (i + 5 == text.size() || !identifierPart(text[i + 5]))) {
            i += 5;
            while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
            bool block = i < text.size() && text[i] == '{';
            if (block) ++i;
            while (i < text.size() && (block ? text[i] != '}' : text[i] != '\n')) {
                if (text[i] == '"' || text[i] == '\'') {
                    char quote = text[i++];
                    while (i < text.size()) {
                        if (text[i] == '\\') { i = std::min(i + 2, text.size()); continue; }
                        if (text[i++] == quote) break;
                    }
                } else if (text[i] == ';' || text.compare(i, 2, "//") == 0) {
                    while (i < text.size() && text[i] != '\n') ++i;
                } else if (text.compare(i, 2, "/*") == 0) {
                    auto end = text.find("*/", i + 2); i = end == std::string::npos ? text.size() : end + 2;
                } else ++i;
            }
            closed = block && i < text.size(); if (closed) ++i;
            region = true; line = !block; start += 5;
        } else ++i;
        if (region && byte > start && (byte < i || (byte == i && (line || !closed)))) return true;
        lineStart = false;
        if (i > byte) break;
    }
    return false;
}

class Query {
    Snapshot& snapshot;
    Compilation& compilation;
    const SourceText& source;
    std::string path;
    size_t byte, scope = 0, owner = 0;
    CompilerContext context;
    const std::vector<size_t>& indices;
    size_t tokenCount = 0;
    bool contextReady = false;
    std::set<std::string> knownTypes;

    const Token& token(size_t index) const { return compilation.tokens[indices[index]]; }
    void prepareContext() {
        if (contextReady) return;
        contextReady = true;
        context.types = compilation.context.types;
        context.symbols = compilation.context.symbols;
        for (const auto& [key, id] : compilation.context.symMap) if (visible(context.symbols[id], key.first))
            context.symMap[key] = id;
        for (const auto& [key, type] : context.types) {
            (void)key;
            if (auto* structure = dynamic_cast<StructDefinition*>(type.node); structure && ancestor(structure->scope, scope)) knownTypes.insert(structure->name);
            if (auto* callback = dynamic_cast<FunctionPointerDefinition*>(type.node); callback && ancestor(callback->scope, scope)) knownTypes.insert(callback->name);
        }
    }

    bool ancestor(size_t parent, size_t child) const {
        for (;;) {
            if (parent == child) return true;
            if (!child || child >= context.scopeParents.size()) return false;
            child = context.scopeParents[child];
        }
    }
    bool visible(const Symbol& symbol, size_t bindingScope) const {
        if (!ancestor(bindingScope, scope)) return false;
        if (symbol.kind != Symbol::Kind::Local && symbol.kind != Symbol::Kind::Parameter &&
            (symbol.kind != Symbol::Kind::Data || !bindingScope)) return true;
        if (!symbol.declaration || (symbol.kind != Symbol::Kind::Data && symbol.ownerFunction != owner)) return false;
        auto binding = compilation.context.bindingTokens.find({bindingScope, symbol.name});
        const auto& location = binding == compilation.context.bindingTokens.end() ? symbol.declaration->token : binding->second;
        return snapshot.canonicalPath(location.sourceFile) == path && location.sourceOffset <= byte;
    }
    // Locate a postfix receiver/callee without interpreting its type. Balanced
    // groups are kept intact, so factory(arg) is never mistaken for just arg.
    std::optional<size_t> receiverStart(size_t end) const {
        if (!end) return {};
        size_t start = end - 1;
        const auto& last = token(start);
        if (last.tokenstr == ")" || last.tokenstr == "]") {
            const auto close = last.tokenstr;
            const std::string open = close == ")" ? "(" : "[";
            size_t depth = 1;
            while (start && depth) {
                --start;
                if (token(start).tokenstr == close) ++depth;
                if (token(start).tokenstr == open) --depth;
            }
            if (depth) return {};
            if (start && (open == "[" || token(start - 1).type == TokenType::Name ||
                          token(start - 1).tokenstr == ")" || token(start - 1).tokenstr == "]")) {
                auto base = receiverStart(start); if (!base) return {}; start = *base;
            }
        } else if (last.type != TokenType::Name && last.type != TokenType::Integer && last.type != TokenType::String) return {};
        if (start && token(start - 1).tokenstr == ".") return receiverStart(start - 1);
        return start;
    }
    ExprPtr evaluate(size_t end, std::string* spelling = nullptr) {
        auto start = receiverStart(end); if (!start) return {};
        prepareContext();
        std::vector<Token> expressionTokens;
        expressionTokens.reserve(end - *start);
        for (size_t i = *start; i < end; ++i) expressionTokens.push_back(token(i));
        if (spelling) { spelling->clear(); for (const auto& token : expressionTokens) *spelling += token.tokenstr; }
        ErrorBucket errors;
        auto expression = Parser(std::move(expressionTokens), errors).parseExpressionFragment(scope, knownTypes);
        if (!expression) return {};
        context.errors.errors.clear(); context.references.clear();
        SemanticAnalysisVisitor semantic;
        expression->accept(semantic, context);
        // Invalid calls may retain a provisional result type, but should not
        // manufacture member/signature suggestions from an invalid receiver.
        if (context.errors.hasFailed()) return {};
        return expression;
    }
    Json item(const std::string& name, const std::string& detail, int kind, const Json& replacement, int rank = 0) const {
        return {{"label", name}, {"detail", detail}, {"kind", kind}, {"sortText", std::to_string(rank) + name},
                {"textEdit", {{"range", replacement}, {"newText", name}}}};
    }
public:
    Query(Snapshot& ownerSnapshot, Compilation& input, const SourceText& text, std::string file, const Json& position)
        : snapshot(ownerSnapshot), compilation(input), source(text), path(std::move(file)), byte(source.offset(position)),
          indices(snapshot.fileTokens(input, path)) {
        context.scopeParents = compilation.context.scopeParents;
        tokenCount = size_t(std::upper_bound(indices.begin(), indices.end(), byte, [&](size_t offset, size_t index) {
            const auto& location = compilation.tokens[index];
            return offset < location.sourceOffset + location.sourceLength;
        }) - indices.begin());
        if (!indices.empty()) {
            scope = compilation.tree->tokenScopes.at(indices[std::min(tokenCount, indices.size() - 1)]);
            while (tokenCount && token(tokenCount - 1).type == TokenType::End) --tokenCount;
        }
        size_t ownerScope = 0;
        for (size_t i = 1; i < compilation.context.symbols.size(); ++i) {
            auto* function = dynamic_cast<Function*>(compilation.context.symbols[i].declaration);
            if (function && function->body && ancestor(function->body->scope, scope) && (!owner || ancestor(ownerScope, function->body->scope))) {
                owner = i; ownerScope = function->body->scope;
            }
        }
    }
    Json completion() {
        Json items = Json::array();
        auto result = [&]() { return Json{{"isIncomplete", true}, {"items", items}}; };
        if (excludedCursor(source.text, byte)) return result();
        size_t begin = byte, end = byte;
        while (begin && identifierPart(source.text[begin - 1])) --begin;
        while (end < source.text.size() && identifierPart(source.text[end])) ++end;
        auto prefix = source.text.substr(begin, byte - begin);
        const auto replacement = source.range(begin, end - begin);
        while (tokenCount && token(tokenCount - 1).sourceOffset + token(tokenCount - 1).sourceLength > begin) --tokenCount;
        auto matches = [&](const std::string& name) { return name.compare(0, prefix.size(), prefix) == 0; };
        if (tokenCount && token(tokenCount - 1).tokenstr == ".") {
            auto base = evaluate(tokenCount - 1); if (!base) return result();
            Type type = base->type;
            if (type.kind == Type::Kind::Pointer) type = *type.element;
            if (type.bitSequence) {
                for (auto& field : type.bitSequence->fields) if (matches(field->name))
                    items.push_back(item(field->name, snapshot.description(*field), 5, replacement));
                return result();
            }
            auto definition = context.types.find(type.name);
            if (type.kind != Type::Kind::Value || definition == context.types.end()) return result();
            if (auto* structure = dynamic_cast<StructDefinition*>(definition->second.node))
                for (auto& field : structure->fields) if (matches(field->name)) items.push_back(item(field->name, snapshot.description(*field), 5, replacement));
            return result();
        }
        // Walk scopes from nearest outward. The first declaration for a label
        // wins, including when an outer type is shadowed by a local variable.
        std::set<std::string> seen;
        for (size_t current = scope;; current = context.scopeParents.at(current)) {
            for (const auto& [key, id] : compilation.context.symMap) {
                const auto& symbol = compilation.context.symbols[id];
                if (symbol.name.empty() || key.first != current || !visible(symbol, current) ||
                    !seen.insert(symbol.name).second || !matches(symbol.name)) continue;
                auto detail = symbol.declaration ? snapshot.description(*symbol.declaration) : displayType(symbol.type) + " " + symbol.name;
                items.push_back(item(symbol.name, detail, symbol.kind == Symbol::Kind::Function ? 3 : 6, replacement,
                                     symbol.kind == Symbol::Kind::Local || symbol.kind == Symbol::Kind::Parameter ? 0 : 1));
            }
            for (const auto& [key, definition] : compilation.context.types) {
                (void)key;
                auto* node = definition.node;
                if (!node || node->scope != current) continue;
                std::string name; int kind = 7;
                if (auto* structure = dynamic_cast<StructDefinition*>(node)) { name = structure->name; kind = 22; }
                if (auto* callback = dynamic_cast<FunctionPointerDefinition*>(node)) name = callback->name;
                if (!name.empty() && seen.insert(name).second && matches(name)) items.push_back(item(name, snapshot.description(*node), kind, replacement, 2));
            }
            if (!current) break;
        }
        for (const auto* word : {"void", "char", "bool", "int8", "uint8", "int16", "uint16", "int32", "uint32", "float32", "int", "uint", "float",
                                 "struct", "funcptr", "bitseq", "const", "static", "extern", "private", "sizeof", "if", "else", "for", "while", "switch", "case", "default", "break", "return", "import",
                                 "__asm", "__interrupt", "__freestanding", "__entry", "ADDRESS", "SECTION", "DEFAULT", "ALIGN", "NONE"})
            if (matches(word) && seen.insert(word).second) {
                auto entry = item(word, isBuiltinType(word) ? "builtin type" : "keyword", 14, replacement, 3);
                if (std::string(word) == "sizeof") {
                    entry["detail"] = "sizeof(type) / sizeof expression -> uint32";
                    entry["documentation"] = {{"kind", "markdown"}, {"value",
                        "Target byte count as a `uint32` constant. Preserves array bounds and string terminators. "
                        "The operand is type-checked but never evaluated."}};
                }
                items.push_back(std::move(entry));
            }
        return result();
    }
    Json signatureHelp() {
        if (excludedCursor(source.text, byte)) return nullptr;
        struct Frame { std::string delimiter; size_t index, commas = 0; };
        std::vector<Frame> frames;
        for (size_t i = 0; i < tokenCount; ++i) {
            const auto& text = token(i).tokenstr;
            if (text == "(" || text == "[" || text == "{") frames.push_back({text, i, 0});
            else if (text == ")" || text == "]" || text == "}") {
                if (!frames.empty()) frames.pop_back();
            } else if (text == "," && !frames.empty() && frames.back().delimiter == "(") ++frames.back().commas;
        }
        for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame) {
            if (frame->delimiter != "(") continue;
            std::string spelling;
            auto callee = evaluate(frame->index, &spelling); if (!callee) continue;
            auto signature = context.signature(callee->type); if (!signature || signature->interrupt) continue;
            auto definition = context.types.find(callee->type.name);
            auto* function = definition == context.types.end() ? nullptr : dynamic_cast<Function*>(definition->second.node);
            std::string label = displayType(signature->result) + " " + spelling + "(";
            Json parameters = Json::array();
            for (size_t i = 0; i < signature->parameters.size(); ++i) {
                if (i) label += ", ";
                size_t start = SourceText(label).position(label.size())["character"];
                const auto& type = signature->parameterDeclarations.size() == signature->parameters.size()
                    ? signature->parameterDeclarations[i] : signature->parameters[i];
                label += displayType(type);
                if (function && i < function->parameters.size() && !function->parameters[i]->name.empty())
                    label += " " + function->parameters[i]->name;
                size_t end = SourceText(label).position(label.size())["character"];
                parameters.push_back({{"label", Json::array({start, end})}});
            }
            if (signature->variadic) {
                if (!parameters.empty()) label += ", ";
                size_t start = SourceText(label).position(label.size())["character"];
                label += "...";
                if (function && !function->parameters.empty()) label += function->parameters.back()->name;
                size_t end = SourceText(label).position(label.size())["character"];
                parameters.push_back({{"label", Json::array({start, end})}});
            }
            label += ")";
            Json information {{"label", label}, {"parameters", parameters}};
            Json help {{"signatures", Json::array()}, {"activeSignature", 0}};
            if (!parameters.empty()) {
                size_t active = std::min(frame->commas, parameters.size() - 1);
                information["activeParameter"] = active; help["activeParameter"] = active;
            }
            help["signatures"].push_back(std::move(information)); return help;
        }
        return nullptr;
    }
};
}
#endif
