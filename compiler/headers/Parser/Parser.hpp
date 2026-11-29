#ifndef TKYC_PARSER_HPP
#define TKYC_PARSER_HPP

#include<Parser/AST.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<set>

namespace tky {
class Parser {
    public:
    Parser(std::vector<Token> tokens, ErrorBucket& errors, bool incomplete = false);
    std::unique_ptr<ParseResult> parse();
    // Editor queries use the same expression grammar, in an existing scope.
    ExprPtr parseExpressionFragment(size_t scope, const std::set<std::string>& knownTypes);
    private:
    std::vector<Token> tokens;
    ErrorBucket& errors;
    size_t current = 0;
    bool incomplete = false;
    std::unique_ptr<ParseResult> result;
    std::vector<size_t> scopeStack {0};
    std::vector<std::set<std::string>> typeNames;
    const Token& peek(size_t offset = 0) const;
    Token advance();
    bool match(const std::string& text);
    Token consume(const std::string& text);
    Token name();
    [[noreturn]] void fail(const std::string& message);
    void synchronize(size_t start);
    void enterScope();
    void leaveScope();
    void collectTypeNames();
    bool startsType() const;
    Type type(bool signature = false);
    std::vector<NodePtr> declaration(bool global = false);
    std::vector<std::unique_ptr<Variable>> variables(Type type, Token name, bool terminator = true);
    std::unique_ptr<Variable> variable(Type type, Token name, bool terminator = true);
    std::unique_ptr<Block> block(bool newScope = true);
    NodePtr statement();
    ExprPtr initializer();
    ExprPtr expression(int minimum = 1);
    ExprPtr unary();
    ExprPtr postfix(ExprPtr value = {});
    ExprPtr primary();
    ExprPtr make(Expression::Kind kind, Token token, std::string text = "");
};
}
#endif
