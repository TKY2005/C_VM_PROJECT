#ifndef VISITORS_HPP
#define VISITORS_HPP

#include<cstdint>
#include<map>
#include<set>
#include<string>
#include<any>
#include<cstddef>
#include<limits>
#include<stdexcept>
#include "../../../shared/TkyFormat.hpp"

#include<LexicalAnalyzer/Tokenizer.hpp>
#include<ISA_encoding_info.h>

// base class for every node
class ParseObject;
class ParseResult;

// T = terminal node, NT = non-terminal node

// Expression classes
class Binary; // NT
class Unary; // NT
class Grouping; // NT

class Number; // T


class Register; // T
class Symbol; // T
class EquNode; // T
class Declaration; // T
class Special; // T
class Instruction; // NT
class DirORG; // NT
class DirSection; // T
class DirTimes; // NT
class DataNode; // NT
class ResNode; // NT
class StringNode; // T
class MemExpr; // NT

class Linkage;
class DirEntry;
class DirAlign;
struct ObjectSectionState {
    tkyo::Section section;
    uint32_t origin = 0, cursor = 0;
    bool anchored = false, explicitAttributes = false;
};
struct ObjectSymbolState {
    uint32_t section = tkyo::Absolute;
    uint8_t kind = tkyo::Notype;
};
class AsmContext {
    public:

    uint32_t program_counter = 0x00;
    uint32_t section_offset = 0x00;
    uint32_t section_begin = 0x00;
    std::string sourceFile;
    bool allowUnresolvedSymbols = false;
    bool generatedBaseSet = false;
    uint32_t generatedBaseAddress = 0;

    std::map<std::string, uint32_t> symMap;
    std::map<std::string, uint32_t> sectionAddresses;
    std::map<const ParseObject*, std::vector<uint32_t>> nodeAddresses;
    std::map<const ParseObject*, std::vector<uint32_t>> nodeLengths;
    std::vector<uint8_t> generatedBytes;
    bool objectMode = false;
    bool absoluteOutput = false;
    uint32_t currentSection = 0;
    std::vector<ObjectSectionState> objectSections;
    std::map<std::string, uint32_t> objectSectionNames;
    std::map<std::string, ObjectSymbolState> objectSymbols;
    std::map<std::string, ParseObject*> equExpressions;
    std::map<std::string, std::pair<uint32_t,uint32_t>> equLocations;
    std::set<std::string> imports, exports, referencedSections;
    std::string entrySymbol;
    std::vector<std::pair<std::string, tkyo::Relocation>> objectRelocations;
    std::map<const ParseObject*, std::vector<uint32_t>> nodeSections;
    void resetObjectLayout();
    void selectSection(const std::string&, const std::vector<std::string>& attributes = {});
    void anchorSection();

    void incProgramOffset(uint32_t val) {
        if (val > std::numeric_limits<uint32_t>::max() - program_counter) {
            throw std::runtime_error("assembled address space exceeds 32 bits");
        }
        program_counter += val;
        section_offset = program_counter - section_begin;
    }

    void setProgramOffset(uint32_t val) {
        program_counter = val;
        section_offset = program_counter - section_begin;
    }
    void updateSections() {
        section_begin = program_counter;
        section_offset = 0x00;
    }
    void setProgramOffsetAndSections(uint32_t val) {
        program_counter = val;
        updateSections();
    }
};

class NodeVisitor {
    public:
    virtual std::any visit(Linkage&, AsmContext&);
    virtual std::any visit(DirEntry&, AsmContext&);
    virtual std::any visit(DirAlign&, AsmContext&);

    virtual ~NodeVisitor() = default;

    virtual std::any visit(Binary& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Unary& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Grouping& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Number& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Special& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(StringNode& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Symbol& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(DataNode& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(ResNode& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(DirSection& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(DirORG& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(DirTimes& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Instruction& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(MemExpr& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Register& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(Declaration& a, AsmContext& c) {undefinedNode();};
    virtual std::any visit(EquNode& a, AsmContext& c) {undefinedNode();};

    protected:
    [[noreturn]] void undefinedNode();

};

class PrintVisitor : public NodeVisitor {
    public:

    int indentLevel = 0;

    std::any traverse(ParseObject& a, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;
    std::any visit(DataNode& a, AsmContext& c) override;
    std::any visit(ResNode& a, AsmContext& c) override;
    std::any visit(DirSection& a, AsmContext& c) override;
    std::any visit(DirORG& a, AsmContext& c) override;
    std::any visit(DirTimes& a, AsmContext& c) override;
    std::any visit(Instruction& a, AsmContext& c) override;
    std::any visit(MemExpr& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;
    std::any visit(Declaration& a, AsmContext& c) override;
    std::any visit(EquNode& a, AsmContext& c) override;

};

class ExpressionVisitor : public NodeVisitor {
    public:

    virtual std::any visit(Binary& a, AsmContext& c) = 0;
    virtual std::any visit(Unary& a, AsmContext& c) = 0;
    virtual std::any visit(Grouping& a, AsmContext& c) = 0;
    virtual std::any visit(Number& a, AsmContext& c) = 0;
    virtual std::any visit(Special& a, AsmContext& c) = 0;
    virtual std::any visit(Symbol& a, AsmContext& c) = 0;

    virtual std::any visit(StringNode& a, AsmContext& c) = 0;
};

class ExpressionAnalyzerVisitor : public ExpressionVisitor {

    public:
    std::any analyze(ParseObject& a, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;
    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;

};

class ExpressionEvalVisitor : public ExpressionVisitor {
    public:

    std::any eval(ParseObject& a, AsmContext& c);
    std::any evalMemory(ParseObject& a, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;

    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;

    private:
    bool evaluatingMemory = false;
};

class SemanticAnalysisVisitor : public NodeVisitor {
    public:
    std::any analyze(ParseResult& result, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;
    std::any visit(DataNode& a, AsmContext& c) override;
    std::any visit(ResNode& a, AsmContext& c) override;
    std::any visit(DirSection& a, AsmContext& c) override;
    std::any visit(DirORG& a, AsmContext& c) override;
    std::any visit(DirTimes& a, AsmContext& c) override;
    std::any visit(Instruction& a, AsmContext& c) override;
    std::any visit(MemExpr& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;
    std::any visit(Declaration& a, AsmContext& c) override;
    std::any visit(EquNode& a, AsmContext& c) override;

    private:
    ExpressionAnalyzerVisitor exprAnalyzer;

    void collectMemoryTerms(ParseObject& a, int sign, MemExpr& memory, AsmContext& c);
    bool containsRegister(ParseObject& a);
    int operandSize(ParseObject& a);
};

class SymbolLengthVisitor : public NodeVisitor {
    public:
    std::any visit(DirAlign&, AsmContext&) override;
    std::any calculate(ParseResult& result, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;
    std::any visit(DataNode& a, AsmContext& c) override;
    std::any visit(ResNode& a, AsmContext& c) override;
    std::any visit(DirSection& a, AsmContext& c) override;
    std::any visit(DirORG& a, AsmContext& c) override;
    std::any visit(DirTimes& a, AsmContext& c) override;
    std::any visit(Instruction& a, AsmContext& c) override;
    std::any visit(MemExpr& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;
    std::any visit(Declaration& a, AsmContext& c) override;
    std::any visit(EquNode& a, AsmContext& c) override;

    private:
    ExpressionEvalVisitor evaluator;
    std::set<std::string> definedSymbols;

    void layout(ParseObject& a, AsmContext& c);
    void record(ParseObject& a, AsmContext& c, uint32_t address, uint32_t length);
    void defineSymbol(const std::string& name, uint32_t value, AsmContext& c, bool allocated = true);
    uint32_t instructionLength(Instruction& a, AsmContext& c);
    uint32_t currentValue(ParseObject& a, AsmContext& c);
};

class CodeGenerationVisitor : public NodeVisitor {
    public:
    std::any visit(DirAlign&, AsmContext&) override;
    std::any generate(ParseResult& result, AsmContext& c);

    std::any visit(Binary& a, AsmContext& c) override;
    std::any visit(Unary& a, AsmContext& c) override;
    std::any visit(Grouping& a, AsmContext& c) override;
    std::any visit(Number& a, AsmContext& c) override;
    std::any visit(Special& a, AsmContext& c) override;
    std::any visit(StringNode& a, AsmContext& c) override;
    std::any visit(Symbol& a, AsmContext& c) override;
    std::any visit(DataNode& a, AsmContext& c) override;
    std::any visit(ResNode& a, AsmContext& c) override;
    std::any visit(DirSection& a, AsmContext& c) override;
    std::any visit(DirORG& a, AsmContext& c) override;
    std::any visit(DirTimes& a, AsmContext& c) override;
    std::any visit(Instruction& a, AsmContext& c) override;
    std::any visit(MemExpr& a, AsmContext& c) override;
    std::any visit(Register& a, AsmContext& c) override;
    std::any visit(Declaration& a, AsmContext& c) override;
    std::any visit(EquNode& a, AsmContext& c) override;

    private:
    ExpressionEvalVisitor evaluator;
    std::map<const ParseObject*, size_t> addressIndices;
    std::map<uint32_t, uint64_t> outputRanges; // Nonempty, disjoint emitted intervals.
    std::map<uint32_t, std::map<uint32_t, uint64_t>> sectionRanges;

    uint32_t nextAddress(ParseObject& a, AsmContext& c);
    uint32_t nextLength(ParseObject& a, AsmContext& c);
    void emitByte(uint32_t& address, uint8_t value, AsmContext& c);
    void emitValue(uint32_t& address, uint32_t value, uint8_t size, AsmContext& c);
    void ensureOutputRange(uint32_t address, uint32_t length, AsmContext& c);
    uint8_t valueSize(uint8_t operandType);
};

struct SymbolicValue {
    uint32_t value = 0;
    std::map<std::string, int64_t> terms;
};
class RelocationExpressionVisitor : public ExpressionVisitor {
    public:
    SymbolicValue evaluate(ParseObject&, AsmContext&);
    std::any visit(Binary&, AsmContext&) override;
    std::any visit(Unary&, AsmContext&) override;
    std::any visit(Grouping&, AsmContext&) override;
    std::any visit(Number&, AsmContext&) override;
    std::any visit(Special&, AsmContext&) override;
    std::any visit(Symbol&, AsmContext&) override;
    std::any visit(StringNode&, AsmContext&) override;
    std::any visit(Register&, AsmContext&) override;
    private:
    std::set<std::string> active;
    void simplify(SymbolicValue&, AsmContext&);
};
void recordObjectValue(ParseObject&, uint32_t address, uint8_t width, AsmContext&);
tkyo::ObjectFile buildObject(AsmContext&);
class AssemblerPipeline {
    public:
    std::any assemble(ParseResult& result, AsmContext& c);
};

#endif
