#ifndef TKYC_AST_HPP
#define TKYC_AST_HPP

#include<LexicalAnalyzer/Tokenizer.hpp>
#include<any>
#include<cstdint>
#include<memory>
#include<optional>
#include<vector>

namespace tky {
enum class FunctionMode { Normal, Interrupt, Freestanding };
enum class StorageClass { Automatic, Static, Extern };
class Expression;
class Variable;
struct BitSequence;
struct Type {
    enum class Kind { Value, Pointer, Array };
    Kind kind = Kind::Value;
    bool isConst = false;
    std::string name = "void";
    std::shared_ptr<Type> element;
    std::optional<uint32_t> bound;
    // Explicit bounds needing semantic type/name resolution (not variable arrays).
    std::shared_ptr<Expression> boundExpression;
    // Declaration-local view; storage size and ordinary type identity stay intact.
    std::shared_ptr<BitSequence> bitSequence;
    static Type pointer(const Type& value);
    static Type array(const Type& value, std::optional<uint32_t> count);
    Type qualified() const;
    Type unqualified() const;
    bool constQualified() const;
    std::string str(bool qualifiers = true) const;
    bool operator==(const Type& rhs) const;
    bool operator!=(const Type& rhs) const { return !(*this == rhs); }
};
class NodeVisitor;
class CompilerContext;
class ParseObject {
    public:
    Token token;
    Token endToken; // Closing token when available; editor ranges remain source based.
    size_t scope = 0;
    bool privateLinkage = false;
    virtual ~ParseObject() = default;
    virtual std::any accept(NodeVisitor& visitor, CompilerContext& context) = 0;
};
using NodePtr = std::unique_ptr<ParseObject>;

class Expression : public ParseObject {
    public:
    enum class Kind { Integer, Float, String, Name, Unary, Binary, Assignment,
                      Call, Index, BitExtract, BitConcat, BitField, Member, Cast, Update, Initializer, CompoundLiteral, Placement, Sizeof };
    Kind kind = Kind::Integer;
    std::string text;
    Type type;
    Type sizeofType; // Used by sizeof(type); expression form uses operands[0].
    std::optional<uint32_t> sizeofBytes;
    // Logical width of a constant/range/concatenation operand, capped at 32.
    // A missing width on a range or concatenation is determined at runtime.
    std::optional<uint32_t> bitWidth;
    Variable* bitField = nullptr;
    bool addressable = false, writable = false, postfix = false;
    size_t symbol = 0;
    std::vector<std::unique_ptr<Expression>> operands;
    struct Designator {
        Token token;
        std::string member;
        std::unique_ptr<Expression> index;
    };
    std::vector<Designator> designators;
    // Semantic normalization makes aggregate children sparse and explicitly indexed.
    std::vector<uint32_t> initializerIndices;
    std::unique_ptr<Expression> initializerBase;
    bool initializerNormalized = false;
    bool initializerZero = false;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
using ExprPtr = std::unique_ptr<Expression>;

class Variable : public ParseObject {
    public:
    std::string name;
    Type type;
    ExprPtr initializer;
    ExprPtr bitSize;
    uint64_t bitOffset = 0; // From the backing object's most-significant bit.
    uint32_t bitCount = 0;
    bool parameter = false, field = false;
    StorageClass storage = StorageClass::Automatic;
    size_t symbol = 0;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
struct BitSequence {
    Token token, endToken;
    size_t scope = 0;
    std::vector<std::unique_ptr<Variable>> fields;
    uint32_t storageBytes = 0;
    bool resolved = false, resolving = false;
};
class Block : public ParseObject {
    public:
    std::vector<NodePtr> statements;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class Function : public ParseObject {
    public:
    std::string name;
    Type returnType;
    std::vector<std::unique_ptr<Variable>> parameters;
    std::unique_ptr<Block> body; // Null for a function prototype; only definitions emit code.
    size_t symbol = 0;
    FunctionMode mode = FunctionMode::Normal;
    StorageClass storage = StorageClass::Automatic;
    bool entry = false;
    // The last parameter is the named uint32* tail; signatures list only fixed types.
    bool variadic = false;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class StructDefinition : public ParseObject {
    public:
    std::string name;
    bool forward = false;
    std::vector<std::unique_ptr<Variable>> fields;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class FunctionPointerDefinition : public ParseObject {
    public:
    std::string name;
    Type returnType;
    std::vector<Type> parameters;
    bool variadic = false;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
struct InlineAssemblyPart {
    std::string text;
    std::string symbol; // Stable IR object identity; empty for literal text.
};
struct InlineAssemblyLine {
    Token location;
    std::vector<InlineAssemblyPart> parts;
    bool label = false;
    // Automatic object addresses need BP arithmetic after frame finalization.
    std::string addressRegister, addressObject;
    // Structured machine control/stack effects, independent of rendered text.
    std::string opcode, branchTarget, stackRegister;
    bool writesSP = false;
    // Exact MOV output and raw frame dependencies, recorded before rendering.
    std::string outputObject, outputRegister;
    unsigned outputBytes = 0;
    unsigned outputStorageBytes = 0;
    bool frameAccess = false;
};
class Statement : public ParseObject {
    public:
    enum class Kind { Empty, Expression, Return, Break, If, For, While, Switch, Case, Assembly };
    Kind kind = Kind::Empty;
    // For: initializer node, condition, updates, body. If: condition, body, alternative.
    // Switch: condition, cases; Case: optional value (absent for default), body.
    ExprPtr expression;
    std::vector<ExprPtr> updates;
    NodePtr initializer, body, alternative;
    std::vector<std::unique_ptr<Statement>> cases;
    std::vector<Token> assembly;
    std::vector<InlineAssemblyLine> assemblyPlan;
    bool assemblyFallsThrough = true;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class Directive : public ParseObject {
    public:
    std::string name, section;
    std::vector<std::string> attributes;
    ExprPtr expression;
    bool none = false;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class Import : public ParseObject {
    public:
    std::string path;
    Token pathToken;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
struct ParseResult {
    struct TypeReference { Token token; size_t scope; };
    std::vector<NodePtr> declarations;
    std::vector<size_t> scopeParents {0};
    std::vector<TypeReference> typeReferences;
    // Lexical scope at each consumed token, including recovered statements.
    std::vector<size_t> tokenScopes;
};
}
#endif
