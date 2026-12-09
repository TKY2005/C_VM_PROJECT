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
class Expression;
struct Type {
    enum class Kind { Value, Pointer, Array };
    Kind kind = Kind::Value;
    bool isConst = false;
    std::string name = "void";
    std::shared_ptr<Type> element;
    std::optional<uint32_t> bound;
    // Explicit bounds needing semantic type/name resolution (not variable arrays).
    std::shared_ptr<Expression> boundExpression;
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
    virtual ~ParseObject() = default;
    virtual std::any accept(NodeVisitor& visitor, CompilerContext& context) = 0;
};
using NodePtr = std::unique_ptr<ParseObject>;

class Expression : public ParseObject {
    public:
    enum class Kind { Integer, Float, String, Name, Unary, Binary, Assignment,
                      Call, Index, BitExtract, BitConcat, Member, Cast, Update, Initializer, CompoundLiteral, Placement, Sizeof };
    Kind kind = Kind::Integer;
    std::string text;
    Type type;
    Type sizeofType; // Used by sizeof(type); expression form uses operands[0].
    std::optional<uint32_t> sizeofBytes;
    // Logical width of a constant/range/concatenation operand, capped at 32.
    // A missing width on a range or concatenation is determined at runtime.
    std::optional<uint32_t> bitWidth;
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
    bool parameter = false, field = false;
    size_t symbol = 0;
    std::any accept(NodeVisitor&, CompilerContext&) override;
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
    std::unique_ptr<Block> body;
    size_t symbol = 0;
    FunctionMode mode = FunctionMode::Normal;
    // The last parameter is the named uint32* tail; signatures list only fixed types.
    bool variadic = false;
    std::any accept(NodeVisitor&, CompilerContext&) override;
};
class StructDefinition : public ParseObject {
    public:
    std::string name;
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
