#ifndef TKY_LINKER_SCRIPT_HPP
#define TKY_LINKER_SCRIPT_HPP
#include "../shared/TkyFormat.hpp"
#include<memory>
#include<optional>

namespace tkyl {
struct Expr;
struct Setting;
struct OutputSection;
struct Cursor;
struct Others;
struct SymbolDefinition;
struct Assertion;
struct Visitor {
    virtual ~Visitor() = default;
    virtual int64_t visit(Expr&);
    virtual int64_t visit(Setting&);
    virtual int64_t visit(OutputSection&);
    virtual int64_t visit(Cursor&);
    virtual int64_t visit(Others&);
    virtual int64_t visit(SymbolDefinition&);
    virtual int64_t visit(Assertion&);
};
struct Node {
    size_t row = 1, column = 1;
    virtual ~Node() = default;
    virtual int64_t accept(Visitor&) = 0;
};
using NodePtr = std::unique_ptr<Node>;
struct Expr : Node {
    enum Kind { Number, Name, Unary, Binary, Call } kind = Number;
    std::string text;
    int64_t number = 0;
    std::vector<std::unique_ptr<Expr>> children;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
using ExprPtr = std::unique_ptr<Expr>;
struct Setting : Node {
    std::string name;
    ExprPtr expression;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
struct Selector { std::string file; std::vector<std::string> sections; };
struct OutputSection : Node {
    std::string name;
    ExprPtr address, alignment;
    std::vector<Selector> selectors;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
struct Cursor : Node {
    ExprPtr expression;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
struct Others : Node { int64_t accept(Visitor& v) override { return v.visit(*this); } };
struct SymbolDefinition : Node {
    std::string name;
    ExprPtr expression;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
struct Assertion : Node {
    ExprPtr expression;
    std::string message;
    int64_t accept(Visitor& v) override { return v.visit(*this); }
};
struct Script {
    std::string path;
    std::vector<NodePtr> nodes;
    bool hasSections = false;
};
Script parseScript(const std::string& source, const std::string& path);
Script defaultScript();
}
#endif
