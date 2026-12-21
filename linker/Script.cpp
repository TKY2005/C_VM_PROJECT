#include "Script.hpp"
#include<cctype>
#include<map>

namespace tkyl {
int64_t Visitor::visit(Expr&) { throw std::runtime_error("expression visited by a non-expression pass"); }
int64_t Visitor::visit(Setting&) { return 0; }
int64_t Visitor::visit(OutputSection&) { return 0; }
int64_t Visitor::visit(Cursor&) { return 0; }
int64_t Visitor::visit(Others&) { return 0; }
int64_t Visitor::visit(SymbolDefinition&) { return 0; }
int64_t Visitor::visit(Assertion&) { return 0; }
namespace {
struct Token { std::string text; size_t row, column; bool quoted = false; };
class Parser {
    std::vector<Token> tokens;
    size_t position = 0;
    Script script;
    const Token& peek() const { return tokens.at(position); }
    Token take() { const auto t=peek(); if (!t.text.empty()) ++position; return t; }
    bool match(const std::string& text) { if (peek().text!=text || peek().quoted) return false; take(); return true; }
    [[noreturn]] void fail(const std::string& message) const {
        throw std::runtime_error(script.path+":"+std::to_string(peek().row)+":"+std::to_string(peek().column)+": "+message);
    }
    void expect(const std::string& text) { if (!match(text)) fail("expected '"+text+"'"); }
    Token name() {
        auto t=peek(); if (t.quoted || t.text.empty() || !(std::isalpha(uint8_t(t.text[0])) || t.text[0]=='_' || t.text[0]=='.')) fail("expected a name");
        return take();
    }
    template<class T> std::unique_ptr<T> node(const Token& token) {
        auto result=std::make_unique<T>(); result->row=token.row; result->column=token.column; return result;
    }
    ExprPtr primary() {
        auto token=take(); auto result=node<Expr>(token);
        if (token.text.empty()) fail("expected expression");
        if (token.text=="(") { result=expression(); expect(")"); return result; }
        if (token.text=="+" || token.text=="-" || token.text=="~" || token.text=="!") {
            result->kind=Expr::Unary; result->text=token.text; result->children.push_back(primary()); return result;
        }
        if (std::isdigit(uint8_t(token.text[0]))) {
            size_t parsed=0; int base=10; std::string digits=token.text;
            if (digits.size()>2 && digits[0]=='0' && (digits[1]=='x'||digits[1]=='X'||digits[1]=='b'||digits[1]=='B')) {
                base=digits[1]=='x'||digits[1]=='X'?16:2; digits=digits.substr(2);
            }
            try { result->number=std::stoll(digits,&parsed,base); } catch (...) { fail("invalid integer literal"); }
            if (parsed!=digits.size() || result->number>UINT32_MAX) fail("integer literal exceeds 32 bits");
            return result;
        }
        if (token.quoted || !(std::isalpha(uint8_t(token.text[0])) || token.text[0]=='_' || token.text[0]=='.')) fail("expected expression");
        result->kind=Expr::Name; result->text=token.text;
        if (match("(")) {
            result->kind=Expr::Call;
            if (peek().text!=")") do { result->children.push_back(expression()); } while (match(","));
            expect(")");
        }
        return result;
    }
    ExprPtr expression(int minimum=0) {
        static const std::map<std::string,int> precedence{{"@",0},{"||",1},{"&&",2},{"|",3},{"^",4},{"&",5},{"==",6},{"!=",6},{"<",7},{"<=",7},{">",7},{">=",7},{"<<",8},{">>",8},{"+",9},{"-",9},{"*",10},{"/",10},{"%",10}};
        auto result=primary();
        while (true) {
            auto p=precedence.find(peek().text); if (p==precedence.end() || p->second<minimum) break;
            auto op=take(); auto combined=node<Expr>(op); combined->kind=Expr::Binary; combined->text=op.text;
            combined->children.push_back(std::move(result)); combined->children.push_back(expression(p->second+1)); result=std::move(combined);
        }
        return result;
    }
    void assertion() {
        auto result=node<Assertion>(take()); expect("("); result->expression=expression(); expect(",");
        if (!peek().quoted) fail("expected assertion message");
        result->message=take().text; expect(")"); expect(";"); script.nodes.push_back(std::move(result));
    }
    void cursor() {
        auto result=node<Cursor>(take()); expect("="); result->expression=expression(); expect(";"); script.nodes.push_back(std::move(result));
    }
    void output() {
        auto token=name(); if (token.text[0]!='.' || token.text==".") fail("output section names must start with '.'");
        auto result=node<OutputSection>(token); result->name=token.text;
        while (peek().text=="at" || peek().text=="align") {
            const auto attribute=take().text; expect("("); auto value=expression(); expect(")");
            auto& slot=attribute=="at"?result->address:result->alignment;
            if (slot) fail("duplicate section attribute");
            slot=std::move(value);
        }
        if (match("{")) {
            while (!match("}")) {
                if (peek().text.empty()) fail("unterminated output section");
                Selector selector; auto file=take();
                if (!file.quoted && file.text!="*") fail("input selectors require a quoted filename or '*'");
                selector.file=file.text; expect("(");
                do {
                    std::string pattern;
                    while (!peek().text.empty() && peek().text!="," && peek().text!=")") {
                        if (peek().text==";" || peek().text=="}") fail("unterminated section selector");
                        pattern+=take().text;
                    }
                    if (pattern.empty()) fail("empty section pattern");
                    selector.sections.push_back(std::move(pattern));
                } while (match(","));
                expect(")"); expect(";"); result->selectors.push_back(std::move(selector));
            }
            match(";");
        } else expect(";");
        if (result->selectors.empty()) result->selectors.push_back({"*",{result->name}});
        script.nodes.push_back(std::move(result));
    }
    void tokenize(const std::string& source) {
        size_t i=0,row=1,column=1;
        auto advance=[&](){if(source[i++]=='\n'){++row;column=1;}else ++column;};
        while(i<source.size()) {
            if(std::isspace(uint8_t(source[i]))){advance();continue;}
            if(source.compare(i,2,"//")==0){while(i<source.size()&&source[i]!='\n')advance();continue;}
            if(source.compare(i,2,"/*")==0){advance();advance();while(i<source.size()&&source.compare(i,2,"*/")!=0)advance(); if(i==source.size())throw std::runtime_error(script.path+": unterminated comment");advance();advance();continue;}
            Token token{"",row,column,false}; char ch=source[i];
            if(ch=='"') {
                token.quoted=true;advance(); bool closed=false;
                while(i<source.size()) { if(source[i]=='"'){advance();closed=true;break;}
                    if(source[i]=='\\'){advance();
        if(i==source.size())break;
                        char e=source[i];token.text+=e=='n'?'\n':e=='t'?'\t':e;advance();}
                    else {token.text+=source[i];advance();}
                }
                if(!closed)throw std::runtime_error(script.path+": unterminated string");
            } else if(std::isalnum(uint8_t(ch))||ch=='_'||ch=='.') {
                while(i<source.size()&&(std::isalnum(uint8_t(source[i]))||source[i]=='_'||source[i]=='.')){token.text+=source[i];advance();}
            } else {
                const auto pair=source.substr(i,2);
                if(pair=="<<"||pair==">>"||pair=="<="||pair==">="||pair=="=="||pair=="!="||pair=="&&"||pair=="||"){token.text=pair;advance();advance();}
                else {token.text=ch;advance();}
            }
            tokens.push_back(std::move(token));
        }
        tokens.push_back({"",row,column,false});
    }
public:
    Parser(const std::string& source,const std::string& path){script.path=path;tokenize(source);}
    Script parse() {
        std::set<std::string> settings, symbols;
        while(!peek().text.empty()) {
            if(peek().text=="assert"){assertion();continue;}
            if(peek().text=="."){cursor();continue;}
            if(match("sections")) {
                if(script.hasSections)fail("duplicate sections block");
                script.hasSections=true;expect("{");
                while(!match("}")) {
                    if(peek().text.empty())fail("unterminated sections block");
                    if(peek().text==".")cursor();
                    else if(peek().text=="assert")assertion();
                    else if(peek().text=="others") {auto n=node<Others>(take());expect(";");script.nodes.push_back(std::move(n));}
                    else output();
                }
                continue;
            }
            if(match("symbols")) {
                expect("{");while(!match("}")) {
                    auto token=name();
        if(!symbols.insert(token.text).second)fail("duplicate linker symbol");
                    auto definition=node<SymbolDefinition>(token);definition->name=token.text;expect("=");definition->expression=expression();expect(";");script.nodes.push_back(std::move(definition));
                }continue;
            }
            auto token=name();
        if(token.text!="base"&&token.text!="entry")fail("unknown setting: "+token.text);
            if(!settings.insert(token.text).second)fail("duplicate setting: "+token.text);
            auto setting=node<Setting>(token);setting->name=token.text;expect("=");setting->expression=expression();expect(";");script.nodes.push_back(std::move(setting));
        }
        return std::move(script);
    }
};
}
Script parseScript(const std::string& source,const std::string& path){return Parser(source,path).parse();}
Script defaultScript(){return parseScript("sections { .code; .data; .rodata; others; .bss; }","<defaults>");}
}
