#ifndef TKYC_VISITORS_HPP
#define TKYC_VISITORS_HPP

#include<Parser/AST.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<IR/IR.hpp>
#include<Backend/FrameLayout.hpp>
#include<map>
#include<set>
#include<utility>

namespace tky {
struct Signature {
    Type result;
    std::vector<Type> parameters; // ABI types; array parameters decay to pointers.
    std::vector<Type> parameterDeclarations = {}; // Original array bounds for contextual initializers.
    bool interrupt = false;
    bool variadic = false;
};
struct TypeDefinition {
    ParseObject* node = nullptr;
    std::optional<Signature> signature;
    std::map<std::string, std::pair<Type, uint32_t>> fields;
    uint32_t size = 0;
    bool resolving = false, resolved = false;
};
struct Symbol {
    enum class Kind { Data, Function, Parameter, Local, Section };
    Kind kind = Kind::Data;
    std::string name, irName, section, assemblyName;
    size_t scope = 0, ownerFunction = 0;
    Type type;
    std::optional<Signature> signature;
    std::optional<uint32_t> address;
    uint32_t size = 0, offset = 0;
    bool referenced = false;
    bool privateLinkage = false;
    StorageClass storage = StorageClass::Automatic;
    ParseObject* declaration = nullptr;
};
class CompilerContext {
    public:
    ErrorBucket errors;
    std::vector<size_t> scopeParents {0};
    std::map<std::string, TypeDefinition> types;
    std::vector<Symbol> symbols {Symbol{}}; // ID zero is the unresolved sentinel.
    std::map<std::pair<size_t, std::string>, size_t> symMap;
    std::map<std::pair<size_t, std::string>, Token> bindingTokens;
    // Imported names share linkage without leaking a block declaration's visibility.
    std::map<std::string, size_t> externalVariables;
    // Record before initializer normalization can discard source expressions.
    struct ResolvedReference { Token token; ParseObject* declaration; };
    std::vector<ResolvedReference> references;
    IRModule ir;
    OptimizationLevel optimization = OptimizationLevel::O0;
    bool objectOutput = false;
    size_t entryFunction = 0;
    std::map<std::string, FrameLayout> frames;
    std::string typeKey(size_t scope, const std::string& name) const;
    Type resolve(Type type, size_t scope, const Token& token);
    Type resolveObjectType(Type type, const Expression* initializer, size_t scope, const Token& token);
    Type resolveSymbolType(size_t symbol, const Token& token);
    std::set<const Expression*> resolvingBounds;
    std::set<size_t> resolvingSymbolTypes;
    uint32_t sizeOf(const Type& type, const Token& token);
    void layoutType(const std::string& key, const Token& token);
    size_t lookup(size_t scope, const std::string& name) const;
    size_t define(Symbol symbol, const Token& token);
    size_t declareVariable(Variable& node, size_t ownerFunction = 0);
    void validateDefinitions();
    std::optional<int64_t> constant(Expression& expression);
    std::optional<Signature> signature(const Type& type) const;
    bool numeric(const Type&) const;
    bool integer(const Type&) const;
    bool scalar(const Type&) const;
    bool compatible(const Type& target, const Type& value) const;
    bool containsConst(const Type&) const;
};

#define TKYC_NODES(X) X(Expression) X(Variable) X(Block) X(Function) X(StructDefinition) \
    X(FunctionPointerDefinition) X(Statement) X(Directive) X(Import)
class NodeVisitor {
    public:
    virtual ~NodeVisitor() = default;
    #define TKYC_VISIT(T) virtual std::any visit(T&, CompilerContext&);
    TKYC_NODES(TKYC_VISIT)
    #undef TKYC_VISIT
};
class SemanticAnalysisVisitor : public NodeVisitor {
    public:
    void analyze(ParseResult&, CompilerContext&);
    #define TKYC_VISIT(T) std::any visit(T&, CompilerContext&) override;
    TKYC_NODES(TKYC_VISIT)
    #undef TKYC_VISIT
    private:
    Function* function = nullptr;
    unsigned breakDepth = 0;
    bool fieldDefault = false;
    bool unevaluated = false;
    void collect(std::vector<NodePtr>&, CompilerContext&);
    void collectNode(ParseObject&, CompilerContext&);
    void checkInitializer(Expression&, const Type&, CompilerContext&, bool checked = false);
    void inlineArray(Expression&, const Type&, CompilerContext&);
    void condition(Expression&, CompilerContext&);
};
class SymbolCollectorVisitor : public NodeVisitor {
    public:
    void collect(ParseResult&, CompilerContext&);
    std::any visit(Variable&, CompilerContext&) override;
    std::any visit(Function&, CompilerContext&) override;
    std::any visit(Block&, CompilerContext&) override;
    std::any visit(Statement&, CompilerContext&) override;
    std::any visit(Directive&, CompilerContext&) override;
    private:
    std::optional<uint32_t> counter = 0;
    uint32_t alignment = 1, localOffset = 0;
    std::string section;
    bool inFunction = false, finalPass = false, alignmentPending = false;
    bool hasCode = false;
    void align(const Token&, CompilerContext&);
};
class IRGeneratorVisitor : public NodeVisitor {
    public:
    void generate(ParseResult&, CompilerContext&);
    std::any visit(Expression&, CompilerContext&) override;
    std::any visit(Variable&, CompilerContext&) override;
    std::any visit(Function&, CompilerContext&) override;
    std::any visit(Block&, CompilerContext&) override;
    std::any visit(Statement&, CompilerContext&) override;
    private:
    IRFunction* function = nullptr;
    size_t blockIndex = 0, nextValue = 0, nextLabel = 0;
    bool staticInitializer = false;
    std::vector<std::string> breakTargets;
    std::string emit(const std::string&, const Type&, std::vector<std::string>, const Token&, bool value = true);
    std::string label();
    void start(const std::string&);
    void jump(const std::string&, const Token&);
    void branch(const std::string&, const std::string&, const std::string&, const Token&);
    std::string value(Expression&, CompilerContext&);
    std::string address(Expression&, CompilerContext&);
    struct BitTarget {
        std::string pointer, low, mask, positionedMask;
        Type type;
        bool fullWidth = false;
    };
    BitTarget bitTarget(Expression&, CompilerContext&);
    std::string bitConvert(std::string, const Type&, const Type&, const Token&);
    using BitValue = std::pair<std::string, std::string>; // Value and logical width.
    BitValue bitExtraction(Expression&, CompilerContext&, bool raw = false);
    BitValue concatOperand(Expression&, CompilerContext&, bool widthNeeded);
    BitValue concatenate(Expression&, CompilerContext&, bool widthNeeded);
    std::string extractBits(const BitTarget&, std::string, const Token&);
    std::string storeBits(const BitTarget&, std::string, const Token&, std::string current = {});
    std::string literal(Expression&, CompilerContext&);
    std::string convert(std::string, const Type&, const Type&, const Token&);
    std::string allocate(const Type&, uint32_t, const Token&);
    struct PackedTarget {
        std::string pointer;
        Type backing, field;
        uint64_t offset = 0;
        uint32_t count = 0, bytes = 0;
        bool primitive = false;
    };
    PackedTarget packedTarget(Expression&, CompilerContext&);
    std::string readPacked(const PackedTarget&, const Token&);
    std::string writePacked(const PackedTarget&, std::string, const Token&);
    void initialize(const std::string&, const Type&, Expression&, CompilerContext&);
    void defaults(const std::string&, const Type&, const Token&, CompilerContext&, uint32_t begin = 0,
                  std::optional<uint32_t> end = {});
};
class CompilerPipeline {
    public:
    void run(ParseResult&, CompilerContext&, bool generateCode = true);
};
}
#endif
