#ifndef TKYC_LSP_INDEX_HPP
#define TKYC_LSP_INDEX_HPP

#include <Compiler.hpp>
#include "SourceText.hpp"
#include <set>

namespace tky::lsp {
inline std::string displayType(const Type& type) {
    const auto text = type.str();
    std::string result;
    for (size_t i = 0; i < text.size();) {
        size_t end = i;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
        if (end > i && text.compare(end, 2, "::") == 0) i = end + 2;
        else result += text[i++];
    }
    return result;
}
inline std::string describe(ParseObject& node) {
    if (auto* v = dynamic_cast<Variable*>(&node)) return
        std::string(v->privateLinkage ? "private " : "") +
        std::string(v->storage == StorageClass::Static ? "static " : v->storage == StorageClass::Extern ? "extern " : "") +
        displayType(v->type) + " " + v->name + (v->bitCount ? " : " + std::to_string(v->bitCount) + " bits" : "");
    if (auto* f = dynamic_cast<Function*>(&node)) {
        std::string text = f->entry ? "__entry " : f->mode == FunctionMode::Interrupt ? "__interrupt " :
                           f->mode == FunctionMode::Freestanding ? "__freestanding " : "";
        if (f->privateLinkage) text = "private " + text;
        if (f->storage == StorageClass::Extern) text = "extern " + text;
        text += displayType(f->returnType) + " " + f->name + "(";
        for (size_t i = 0; i < f->parameters.size(); ++i)
            text += (i ? ", " : "") + (f->variadic && i + 1 == f->parameters.size()
                ? "..." + f->parameters[i]->name : describe(*f->parameters[i]));
        return text + ")";
    }
    if (auto* s = dynamic_cast<StructDefinition*>(&node)) return "struct " + s->name;
    if (auto* f = dynamic_cast<FunctionPointerDefinition*>(&node)) {
        std::string text = "funcptr " + f->name + " -> " + displayType(f->returnType) + "(";
        for (size_t i = 0; i < f->parameters.size(); ++i) text += (i ? ", " : "") + displayType(f->parameters[i]);
        if (f->variadic) text += (f->parameters.empty() ? "" : ", ") + std::string("...");
        return text + ");";
    }
    return "";
}
struct Occurrence { Token token, target; std::string detail; int priority = 0; };
struct Snapshot {
    std::unique_ptr<Compilation> compilation;
    std::unique_ptr<Compilation> queryCompilation;
    std::vector<SourceInput> inputs;
    std::map<std::string, SourceText> sources;
    std::set<std::string> dependencies;
    std::map<std::string, Json> diagnostics;
    std::map<std::string, std::vector<Occurrence>> occurrences;
    std::map<std::string, std::vector<size_t>> occurrenceEnds;
    std::map<std::string, Json> outlines;
    mutable std::map<std::string, std::string> canonicalPaths;
    std::map<ParseObject*, std::string> descriptions;
    std::map<std::pair<std::string, size_t>, uint32_t> sizeofResults;
    std::set<Expression*> indexedExpressions;
    Compilation* tokenCompilation = nullptr;
    std::map<std::string, std::vector<size_t>> tokensByFile;

    const std::string& canonicalPath(const std::string& path) const {
        auto [found, inserted] = canonicalPaths.try_emplace(path);
        if (inserted && !path.empty()) found->second = pathKey(path);
        return found->second;
    }
    const std::string& description(ParseObject& declaration) {
        auto [found, inserted] = descriptions.try_emplace(&declaration);
        if (inserted) found->second = describe(declaration);
        return found->second;
    }
    const std::vector<size_t>& fileTokens(Compilation& input, const std::string& path) {
        if (tokenCompilation != &input) {
            tokensByFile.clear(); tokenCompilation = &input;
            for (size_t i = 0; i < input.tokens.size(); ++i)
                tokensByFile[canonicalPath(input.tokens[i].sourceFile)].push_back(i);
        }
        return tokensByFile[path];
    }

    Compilation& forQueries() {
        // Recovery only changes frontend behavior when parsing/loading failed.
        // Reuse semantic results (including semantic diagnostics) otherwise.
        if (std::all_of(compilation->context.errors.errors.begin(), compilation->context.errors.errors.end(),
            [](const auto& error) { return error.stage == "semantic" || error.stage == "layout"; })) return *compilation;
        if (!queryCompilation) {
            auto loader = [&](const std::string& path) -> std::optional<std::string> {
                auto found = sources.find(pathKey(path));
                return found == sources.end() ? std::optional<std::string>{} : found->second.text;
            };
            queryCompilation = std::make_unique<Compilation>(Compiler{}.compileSources(inputs, loader, CompilationMode::Query));
        }
        return *queryCompilation;
    }

    Json range(const Token& token) const {
        auto file = sources.find(canonicalPath(token.sourceFile));
        return file == sources.end() ? SourceText{}.range(0, 0) : file->second.range(token.sourceOffset, token.sourceLength);
    }
    void add(const Token& use, ParseObject& declaration) {
        occurrences[canonicalPath(use.sourceFile)].push_back({use, declaration.token, description(declaration)});
    }
    void indexType(const Type& type) {
        if (type.bitSequence) for (const auto& field : type.bitSequence->fields) if (field->bitSize) indexExpression(*field->bitSize);
        if (type.boundExpression) indexExpression(*type.boundExpression);
        if (type.element) indexType(*type.element);
    }
    void indexExpression(Expression& expression) {
        if (!indexedExpressions.insert(&expression).second) return;
        if ((expression.kind == Expression::Kind::Binary && expression.text == "**") ||
            (expression.kind == Expression::Kind::Assignment && expression.text == "**=") ||
            (expression.kind == Expression::Kind::Unary && expression.text == "$")) {
            std::string detail = expression.text == "$"
                ? "uint32 $value\nUnsigned integer square root (sqrt instruction); truncates toward zero.\nBinds like other unary operators."
                : expression.text == "**="
                ? "target **= exponent\nUnsigned integer exponentiation (pow instruction), converted back to the target type.\nThe target is evaluated once."
                : "uint32 base ** exponent\nUnsigned integer exponentiation (pow instruction).\nRight-associative; binds tighter than multiplication, looser than unary operators.";
            detail += "\nInteger operands are converted to uint32; floating-point operands require an explicit integer cast.";
            occurrences[canonicalPath(expression.token.sourceFile)].push_back({expression.token, {}, std::move(detail), 1});
        }
        if (expression.kind == Expression::Kind::BitExtract) {
            auto token = expression.token;
            if (expression.endToken.sourceFile == token.sourceFile && expression.endToken.sourceOffset >= token.sourceOffset)
                token.sourceLength = expression.endToken.sourceOffset + expression.endToken.sourceLength - token.sourceOffset;
            std::string detail = "n[low : high]\nn[:] selects all bits of the primitive.\nExtract inclusive bits; bounds must satisfy 0 <= low <= high < source width.\nAssignment replaces only selected bits and truncates the value to the range width.\nWritable primitive objects support =, compound assignments, ++ and --; ranges have no address.";
            if (compilation->succeeded()) detail = displayType(expression.type) + " " + detail;
            occurrences[canonicalPath(token.sourceFile)].push_back({token, {}, std::move(detail), 1});
        }
        if (expression.kind == Expression::Kind::BitConcat) {
            std::string detail = "uint32 left @ right\nConcatenate high-to-low; retain the low 32 bits.\nVariables require bit ranges; integer constants use their minimum width (zero uses one bit).\nOperands evaluate once, left to right. Binds tighter than shifts, looser than addition.";
            occurrences[canonicalPath(expression.token.sourceFile)].push_back({expression.token, {}, std::move(detail), 1});
        }
        if (expression.kind == Expression::Kind::Sizeof && expression.sizeofBytes && compilation->succeeded())
            sizeofResults[{expression.token.sourceFile, expression.token.sourceOffset}] = *expression.sizeofBytes;
        indexType(expression.type); indexType(expression.sizeofType);
        for (auto& operand : expression.operands) indexExpression(*operand);
        for (auto& designator : expression.designators) if (designator.index) indexExpression(*designator.index);
        if (expression.initializerBase) indexExpression(*expression.initializerBase);
    }
    // Return document symbols for this node; unnamed scopes are flattened.
    Json walk(ParseObject& node) {
        Json children = Json::array();
        auto append = [&](ParseObject& child) { for (auto& entry : walk(child)) children.push_back(std::move(entry)); };
        std::string name; int kind = 13;
        if (auto* v = dynamic_cast<Variable*>(&node)) {
            indexType(v->type);
            if (v->type.bitSequence) {
                const auto& sequence = *v->type.bitSequence;
                occurrences[canonicalPath(sequence.token.sourceFile)].push_back({sequence.token, {},
                    "bitseq: per-variable packed view\nFirst field highest; unused bits at the bottom.\nNo initializer or additional storage; backing size " + std::to_string(sequence.storageBytes) + " bytes.", 1});
                for (auto& field : sequence.fields) append(*field);
            }
            if (v->initializer) indexExpression(*v->initializer);
            name = v->name; kind = v->field ? 8 : 13;
        } else if (auto* f = dynamic_cast<Function*>(&node)) {
            indexType(f->returnType);
            name = f->name; kind = 12;
            for (auto& parameter : f->parameters) append(*parameter);
            if (f->body) append(*f->body);
        } else if (auto* s = dynamic_cast<StructDefinition*>(&node)) {
            name = s->name; kind = 23;
            for (auto& field : s->fields) append(*field);
        } else if (auto* f = dynamic_cast<FunctionPointerDefinition*>(&node)) {
            name = f->name; kind = 12; indexType(f->returnType);
            for (const auto& type : f->parameters) indexType(type);
        } else if (auto* b = dynamic_cast<Block*>(&node)) {
            for (auto& statement : b->statements) append(*statement);
        } else if (auto* s = dynamic_cast<Statement*>(&node)) {
            if (s->expression) indexExpression(*s->expression);
            for (auto& update : s->updates) indexExpression(*update);
            if (s->initializer) append(*s->initializer);
            if (s->body) append(*s->body);
            if (s->alternative) append(*s->alternative);
            for (auto& clause : s->cases) append(*clause);
        } else if (auto* d = dynamic_cast<Directive*>(&node)) {
            if (d->expression) indexExpression(*d->expression);
        } else if (auto* i = dynamic_cast<Import*>(&node)) {
            auto target = pathKey((std::filesystem::u8path(node.token.sourceFile).parent_path() /
                                   std::filesystem::u8path(i->path)).generic_u8string());
            if (sources.count(target)) {
                Token location; location.sourceFile = target;
                occurrences[canonicalPath(i->pathToken.sourceFile)].push_back({i->pathToken, location, "import \"" + i->path + "\""});
            }
        }
        if (name.empty()) return children;
        ParseObject* target = &node;
        if (auto* function = dynamic_cast<Function*>(&node); function && function->symbol)
            target = compilation->context.symbols.at(function->symbol).declaration;
        add(node.token, *target);
        auto selection = range(node.token);
        auto full = selection;
        if (!node.endToken.sourceFile.empty()) full["end"] = range(node.endToken)["end"];
        // Recovery can leave a declaration without its closing token.
        for (auto& child : children) {
            auto end = child["range"]["end"];
            if (std::make_pair(end["line"].get<size_t>(), end["character"].get<size_t>()) >
                std::make_pair(full["end"]["line"].get<size_t>(), full["end"]["character"].get<size_t>())) full["end"] = end;
        }
        return Json::array({{{"name", name}, {"detail", description(node)}, {"kind", kind},
                             {"range", full}, {"selectionRange", selection}, {"children", children}}});
    }
    void buildIndex() {
        for (const auto& reference : compilation->context.references) add(reference.token, *reference.declaration);
        for (auto& node : compilation->tree->declarations) {
            auto key = canonicalPath(node->token.sourceFile);
            if (!outlines.count(key)) outlines[key] = Json::array();
            for (auto& symbol : walk(*node)) outlines[key].push_back(std::move(symbol));
        }
        for (auto& reference : compilation->tree->typeReferences) {
            auto& c = compilation->context;
            auto type = c.types.find(c.typeKey(reference.scope, reference.token.tokenstr));
            if (type != c.types.end() && type->second.node) add(reference.token, *type->second.node);
        }
        for (const auto& [key, type] : compilation->context.types) {
            (void)key;
            if (type.signature) for (const auto& parameter : type.signature->parameterDeclarations) indexType(parameter);
        }
        for (const auto& token : compilation->tokens) if (token.type == TokenType::Keyword && token.tokenstr == "sizeof") {
            auto result = sizeofResults.find({token.sourceFile, token.sourceOffset});
            std::string detail = "uint32 sizeof(type)\nuint32 sizeof expression\nOperand is type-checked but never evaluated.";
            if (result != sizeofResults.end()) detail = "uint32 sizeof = " + std::to_string(result->second) +
                (result->second == 1 ? " byte" : " bytes");
            occurrences[canonicalPath(token.sourceFile)].push_back({token, {}, std::move(detail), 1});
        }
        for (auto& [path, entries] : occurrences) {
            std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                return a.token.sourceOffset < b.token.sourceOffset;
            });
            auto& ends = occurrenceEnds[path]; size_t end = 0;
            for (const auto& use : entries) {
                end = std::max(end, use.token.sourceOffset + use.token.sourceLength); ends.push_back(end);
            }
        }
        indexedExpressions.clear(); sizeofResults.clear();
    }
    const Occurrence* at(const std::string& path, const Json& position) const {
        auto source = sources.find(path); if (source == sources.end()) return nullptr;
        size_t byte = source->second.offset(position);
        auto file = occurrences.find(path); if (file == occurrences.end()) return nullptr;
        const auto& entries = file->second;
        const auto& ends = occurrenceEnds.at(path);
        size_t index = size_t(std::upper_bound(entries.begin(), entries.end(), byte, [](size_t offset, const auto& use) {
            return offset < use.token.sourceOffset;
        }) - entries.begin());
        const Occurrence* best = nullptr;
        while (index) {
            --index;
            if (ends[index] <= byte) break;
            const auto& use = entries[index];
            if (byte < use.token.sourceOffset + use.token.sourceLength &&
                (!best || use.token.sourceLength < best->token.sourceLength ||
                 (use.token.sourceLength == best->token.sourceLength && use.priority >= best->priority))) best = &use;
        }
        return best;
    }
};
}
#endif
