#include<any>
#include<stdexcept>
#include<iostream>

#include<Parser/Parser.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<Visitors/Visitors.hpp>

std::any AssemblerPipeline::assemble(ParseResult& result, AsmContext& c)
{
    class DeclarationVisitor : public NodeVisitor {
        public:
        std::any visit(DirEntry& a, AsmContext& c) override {
            tkyo::require(c.objectMode, "entry directive is not supported in flat output");
            tkyo::require(c.entrySymbol.empty() || c.entrySymbol == a.name, "conflicting entry symbol designations");
            c.entrySymbol = a.name;
            return true;
        }
        std::any visit(Linkage& a, AsmContext& c) override {
            for (const auto& name : a.names) (a.imported ? c.imports : c.exports).insert(name);
            return true;
        }
        std::any visit(DirORG& a, AsmContext& c) override {
            if (c.objectMode) std::cerr << c.sourceFile << ':' << a.location.row+1
                << ": warning: org sets assembly-time addresses only; final placement is controlled by the linker\n";
            return true;
        }
    } declarations;
    for (auto& node : result.parsedLines) {
        if (dynamic_cast<Linkage*>(node.get()) || dynamic_cast<DirORG*>(node.get()) || dynamic_cast<DirEntry*>(node.get())) node->accept(declarations,c);
    }
    const auto providedSymbols=c.symMap;
    if (c.objectMode) for (const auto& name : c.imports) c.symMap.emplace(name,0);
    const auto absoluteSymbols=c.symMap;
    SemanticAnalysisVisitor semanticAnalysis;
    semanticAnalysis.analyze(result, c);
    if (ErrorBucket::hasFailed) {
        throw std::runtime_error("semantic analysis failed");
    }

    SymbolLengthVisitor symbolLength;
    symbolLength.calculate(result, c);
    if (c.objectMode) {
        for (const auto& symbol : absoluteSymbols) if (!c.objectSymbols.count(symbol.first))
            c.objectSymbols[symbol.first]={c.imports.count(symbol.first)&&!providedSymbols.count(symbol.first) ? tkyo::Undefined : tkyo::Absolute,tkyo::Notype};
        class LayoutExpressionVisitor : public NodeVisitor {
            void constant(ParseObject& expression, AsmContext& c) {
                RelocationExpressionVisitor evaluator;
                tkyo::require(evaluator.evaluate(expression,c).terms.empty(),"reservation/repetition/alignment requires a placement-independent constant");
            }
            public:
            std::any visit(ResNode& n, AsmContext& c) override {constant(*n.expr,c);return true;}
            std::any visit(DirAlign& n, AsmContext& c) override {constant(*n.expr,c);return true;}
            std::any visit(DirTimes& n, AsmContext& c) override {
                constant(*n.expr,c);
                if(dynamic_cast<ResNode*>(n.repeated.get())||dynamic_cast<DirAlign*>(n.repeated.get())||dynamic_cast<DirTimes*>(n.repeated.get()))n.repeated->accept(*this,c);
                return true;
            }
        } validate;
        for(auto& node:result.parsedLines) {
            auto sections=c.nodeSections.find(node.get());
            if(sections!=c.nodeSections.end()&&!sections->second.empty()) {
                c.currentSection=sections->second.front();c.section_begin=c.objectSections[c.currentSection].origin;
                c.program_counter=c.nodeAddresses.at(node.get()).front();c.section_offset=c.program_counter-c.section_begin;
            }
            if(dynamic_cast<ResNode*>(node.get())||dynamic_cast<DirAlign*>(node.get())||dynamic_cast<DirTimes*>(node.get()))node->accept(validate,c);
        }
    }
    if (ErrorBucket::hasFailed) {
        throw std::runtime_error("symbol layout failed");
    }

    CodeGenerationVisitor codeGeneration;
    std::any output = codeGeneration.generate(result, c);
    if (ErrorBucket::hasFailed) {
        throw std::runtime_error("code generation failed");
    }
    if (c.objectMode) {
        auto bytes=tkyo::encodeObject(buildObject(c));
        tkyo::decodeObject(bytes,c.sourceFile); // Enforce the same format invariants as the linker.
        return bytes;
    }
    return output;
}
