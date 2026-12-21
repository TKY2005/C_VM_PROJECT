#include<any>
#include<stdexcept>
#include<string>
#include<vector>

#include<ArchInfo.hpp>
#include<ErrorHandler/ErrorHandler.hpp>
#include<ISA_encoding_info.h>
#include<Parser/Parser.hpp>
#include<Parser/Unicode.hpp>
#include<Visitors/Visitors.hpp>

namespace {
int expectedOperandCount(uint8_t opcode)
{
    switch (opcode) {
        case INS_EXT:
        case INS_NOP:
        case INS_OUTS:
        case INS_RET:
        case INS_END:
        case INS_OUTSW:
        case INS_LENW:
        case INS_CLC:
        case INS_CLO:
        case INS_CLZ:
        case INS_CLN:
        case INS_CLI:
        case INS_SLC:
        case INS_SLO:
        case INS_SLZ:
        case INS_SLN:
        case INS_SLI:
        case INS_IRET:
        case INS_HLT:
        case INS_DBG:
        case INS_CLRF:
        case INS_CLP:
        case INS_SLP:
        case INS_PSHALL:
        case INS_POPALL:
        case INS_SMODE:
        case INS_AMODE:
            return 0;

        case INS_OUT:
        case INS_SQRT:
        case INS_CTI:
        case INS_INC:
        case INS_DEC:
        case INS_LEN:
        case INS_STR:
        case INS_INPS:
        case INS_PUSH:
        case INS_POP:
        case INS_CALL:
        case INS_CALE:
        case INS_CALNE:
        case INS_CAL:
        case INS_CALLE:
        case INS_CALG:
        case INS_CALGE:
        case INS_CALB:
        case INS_JMP:
        case INS_JE:
        case INS_JNE:
        case INS_JL:
        case INS_JLE:
        case INS_JG:
        case INS_JGE:
        case INS_JB:
        case INS_NOT:
        case INS_NOR:
        case INS_LOOP:
        case INS_INT:
        case INS_OUTC:
        case INS_JC:
        case INS_JO:
        case INS_JNC:
        case INS_JNO:
        case INS_CALC:
        case INS_CALO:
        case INS_CALNC:
        case INS_CALNO:
        case INS_JA:
        case INS_JAE:
        case INS_JBE:
        case INS_CALA:
        case INS_CALAE:
        case INS_CALBE:
        case INS_LIVT:
        case INS_EXCEP:
        case INS_CTF:
        case INS_GETF:
        case INS_JP:
        case INS_JNP:
        case INS_CALP:
        case INS_CALNP:
        case INS_PCREQ:
            return 1;

        case INS_SET:
        case INS_ADD:
        case INS_SUB:
        case INS_MUL:
        case INS_DIV:
        case INS_POW:
        case INS_RND:
        case INS_LA:
        case INS_INP:
        case INS_AND:
        case INS_OR:
        case INS_XOR:
        case INS_NAND:
        case INS_CMP:
        case INS_SHL:
        case INS_SHR:
        case INS_OUTP:
        case INS_REM:
        case INS_MOVSX:
        case INS_FADD:
        case INS_FSUB:
        case INS_FMUL:
        case INS_FDIV:
        case INS_FMOD:
        case INS_FCMP:
            return 2;
        default:
            throw std::runtime_error("instruction opcode has no declared operand count");
    }
}
}

std::any SemanticAnalysisVisitor::analyze(ParseResult& result, AsmContext& c)
{
    for (const auto& node : result.parsedLines) {
        if (!node) throw std::runtime_error("parser produced an empty node");
        try {
            node->accept(*this, c);
        }
        catch (const std::exception& error) {
            if (!ErrorBucket::hasErrorAt(c.sourceFile, node->location.row)) {
                ErrorBucket::addError({}, node->location, c.sourceFile, error.what(), node->sourceLine);
            }
        }
    }
    return !ErrorBucket::hasFailed;
}

std::any SemanticAnalysisVisitor::visit(Binary& a, AsmContext& c)
{
    exprAnalyzer.analyze(a, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(Unary& a, AsmContext& c)
{
    exprAnalyzer.analyze(a, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(Grouping& a, AsmContext& c)
{
    exprAnalyzer.analyze(a, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(Number& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(Special& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(StringNode& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(Symbol& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(DataNode& a, AsmContext& c)
{
    if (a.size != 1 && a.size != 2 && a.size != 4) {
        throw std::runtime_error("data declaration has an unsupported element size");
    }

    for (const auto& value : a.data) {
        if (!value) throw std::runtime_error("data declaration contains an empty value");
        if (StringNode* string = dynamic_cast<StringNode*>(value.get())) {
            const std::string& text = string->str;
            const uint64_t maximum = a.size == 1 ? 0xffu :
                                     a.size == 2 ? 0xffffu : 0xffffffffu;
            std::vector<uint32_t> characters;
            try {
                characters = decodeUtf8(text);
            }
            catch (...) {
                a.location = string->location;
                throw;
            }
            for (uint32_t character : characters) {
                if (character > maximum) {
                    a.location = string->location;
                    throw std::runtime_error(
                        "string character does not fit in the declared element width"
                    );
                }
            }
        }
        else {
            exprAnalyzer.analyze(*value, c);
        }
    }
    return true;
}

std::any SemanticAnalysisVisitor::visit(ResNode& a, AsmContext& c)
{
    if (a.size != 1 && a.size != 2 && a.size != 4) {
        throw std::runtime_error("reserve declaration has an unsupported element size");
    }
    if (!a.expr) throw std::runtime_error("reserve declaration has no length expression");
    exprAnalyzer.analyze(*a.expr, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(DirSection& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(DirORG& a, AsmContext& c)
{
    if (!a.expr) throw std::runtime_error("org directive has no address expression");
    exprAnalyzer.analyze(*a.expr, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(DirTimes& a, AsmContext& c)
{
    if (!a.expr || !a.repeated) {
        throw std::runtime_error("times directive requires a count and a repeated statement");
    }
    exprAnalyzer.analyze(*a.expr, c);
    a.repeated->accept(*this, c);
    return true;
}

int SemanticAnalysisVisitor::operandSize(ParseObject& a)
{
    if (Register* reg = dynamic_cast<Register*>(&a)) {
        if (reg->size == SubType::REG8) return 1;
        if (reg->size == SubType::REG16) return 2;
        if (reg->size == SubType::REG32) return 4;
    }
    if (MemExpr* memory = dynamic_cast<MemExpr*>(&a)) return memory->size;
    return 0;
}

std::any SemanticAnalysisVisitor::visit(Instruction& a, AsmContext& c)
{
    const int expectedCount = expectedOperandCount(a.opcode);
    if (a.operands.size() != static_cast<size_t>(expectedCount)) {
        throw std::runtime_error(
            "instruction opcode " + std::to_string(a.opcode) + " expects " +
            std::to_string(expectedCount) + " operand(s), got " +
            std::to_string(a.operands.size())
        );
    }

    size_t memoryCount = 0;
    size_t symbolCount = 0;
    size_t expressionCount = 0;
    for (size_t i = 0; i < a.operands.size(); ++i) {
        const auto& operand = a.operands[i];
        if (!operand) throw std::runtime_error("instruction contains an empty operand");
        if (dynamic_cast<MemExpr*>(operand.get())) {
            ++memoryCount;
            try {
                operand->accept(*this, c);
            }
            catch (...) {
                a.location = dynamic_cast<MemExpr*>(operand.get())->location;
                throw;
            }
        }
        else if (dynamic_cast<Register*>(operand.get())) {
            continue;
        }
        else if (dynamic_cast<Symbol*>(operand.get())) {
            if (a.operands.size() == 2 && i == 0) {
                a.location = operand->location;
                throw std::runtime_error(
                    "a direct symbol cannot be an instruction destination; use a sized memory operand"
                );
            }
            ++symbolCount;
        }
        else if (dynamic_cast<StringNode*>(operand.get())) {
            a.location = operand->location;
            throw std::runtime_error("strings are not valid instruction operands");
        }
        else {
            ++expressionCount;
            try {
                exprAnalyzer.analyze(*operand, c);
            }
            catch (...) {
                a.location = operand->location;
                throw;
            }
        }
    }

    if (memoryCount > 1) {
        throw std::runtime_error("an instruction can contain at most one memory operand");
    }
    if (symbolCount > 1) {
        throw std::runtime_error("an instruction can contain at most one direct symbol operand");
    }
    if (expressionCount > 1) {
        if (!a.operands.empty()) a.location = a.operands.back()->location;
        throw std::runtime_error("the instruction encoding supports at most one immediate expression");
    }
    if (a.opcode == INS_CTI || a.opcode == INS_CTF) {
        if (operandSize(*a.operands[0]) != 4) {
            a.location = a.operands[0]->location;
            throw std::runtime_error("cti/ctf requires a writable 32-bit register or dword memory operand");
        }
    }
    if (a.opcode == INS_PCREQ && !dynamic_cast<Register*>(a.operands[0].get()) &&
        !dynamic_cast<MemExpr*>(a.operands[0].get())) {
        throw std::runtime_error("pcreq requires a writable register or memory operand");
    }
    if (a.opcode == INS_GETF) {
        if (!dynamic_cast<Register*>(a.operands[0].get()) || operandSize(*a.operands[0]) != 4) {
            throw std::runtime_error("getf requires a 32-bit register destination");
        }
    }
    if (a.opcode >= INS_FADD && a.opcode <= INS_FCMP) {
        const int destinationSize = operandSize(*a.operands[0]);
        const int sourceSize = operandSize(*a.operands[1]);
        if (destinationSize != 4 || (sourceSize != 0 && sourceSize != 4)) {
            throw std::runtime_error("floating-point instructions require a 32-bit register/memory first operand and 32-bit source operands");
        }
    }
    if (a.opcode == INS_MOVSX) {
        const int destinationSize = operandSize(*a.operands[0]);
        const int sourceSize = operandSize(*a.operands[1]);
        if ((sourceSize != 1 && sourceSize != 2) || destinationSize <= sourceSize) {
            throw std::runtime_error("movsx requires byte-to-word/dword or word-to-dword widening with explicit operand sizes");
        }
    }
    if (a.operands.size() == 2) {
        int destinationSize = operandSize(*a.operands[0]);
        int sourceSize = operandSize(*a.operands[1]);
        if (destinationSize != 0 && sourceSize != 0 && sourceSize > destinationSize) {
            a.location = a.operands[1]->location;
            throw std::runtime_error("source operand cannot be larger than the destination operand");
        }
    }
    return true;
}

bool SemanticAnalysisVisitor::containsRegister(ParseObject& a)
{
    if (dynamic_cast<Register*>(&a)) return true;
    if (Binary* binary = dynamic_cast<Binary*>(&a)) {
        return containsRegister(*binary->left) || containsRegister(*binary->right);
    }
    if (Unary* unary = dynamic_cast<Unary*>(&a)) return containsRegister(*unary->right);
    if (Grouping* grouping = dynamic_cast<Grouping*>(&a)) return containsRegister(*grouping->expr);
    return false;
}

void SemanticAnalysisVisitor::collectMemoryTerms(ParseObject& node, int sign, MemExpr& memory, AsmContext& c)
{
    if (Grouping* grouping = dynamic_cast<Grouping*>(&node)) {
        collectMemoryTerms(*grouping->expr, sign, memory, c);
        return;
    }

    if (Binary* binary = dynamic_cast<Binary*>(&node)) {
        if (binary->oper.subtype == SubType::OPER_ADD) {
            collectMemoryTerms(*binary->left, sign, memory, c);
            collectMemoryTerms(*binary->right, sign, memory, c);
            return;
        }
        if (binary->oper.subtype == SubType::OPER_SUB) {
            collectMemoryTerms(*binary->left, sign, memory, c);
            collectMemoryTerms(*binary->right, -sign, memory, c);
            return;
        }

        if (binary->oper.subtype == SubType::OPER_MUL &&
            (containsRegister(*binary->left) || containsRegister(*binary->right))) {
            Register* reg = dynamic_cast<Register*>(binary->left.get());
            Number* scaleValue = dynamic_cast<Number*>(binary->right.get());
            if (!reg) {
                reg = dynamic_cast<Register*>(binary->right.get());
                scaleValue = dynamic_cast<Number*>(binary->left.get());
            }
            if (!reg || !scaleValue || sign < 0) {
                throw std::runtime_error("memory index must be multiplied by a scale of 1, 2, or 4");
            }
            if (scaleValue->value != 1 && scaleValue->value != 2 && scaleValue->value != 4) {
                throw std::runtime_error("memory index scale must be 1, 2, or 4");
            }
            const bool isBase = ArchInfo::base_select_map.find(reg->name) != ArchInfo::base_select_map.end();
            const bool isIndex = ArchInfo::index_select_map.find(reg->name) != ArchInfo::index_select_map.end();
            if (!isBase && !isIndex) {
                throw std::runtime_error("register cannot be used in a memory expression");
            }
            if (memory.scaleSpecified) {
                throw std::runtime_error("memory expression has more than one scale");
            }
            if (isBase) {
                if (memory.baseReg) {
                    memory.location = reg->location;
                    throw std::runtime_error("memory expression has more than one base register");
                }
                memory.baseReg = std::make_unique<Register>(*reg);
            }
            else {
                if (memory.indexReg) {
                    memory.location = reg->location;
                    throw std::runtime_error("memory expression has more than one index register");
                }
                memory.indexReg = std::make_unique<Register>(*reg);
            }
            memory.scale = static_cast<uint8_t>(scaleValue->value);
            memory.scaleSpecified = true;
            return;
        }
    }

    if (Register* reg = dynamic_cast<Register*>(&node)) {
        if (sign < 0) throw std::runtime_error("registers cannot be subtracted in a memory expression");
        if (ArchInfo::base_select_map.find(reg->name) != ArchInfo::base_select_map.end()) {
            if (memory.baseReg) {
                memory.location = reg->location;
                throw std::runtime_error("memory expression has more than one base register");
            }
            memory.baseReg = std::make_unique<Register>(*reg);
            return;
        }
        if (ArchInfo::index_select_map.find(reg->name) != ArchInfo::index_select_map.end()) {
            if (memory.indexReg) {
                memory.location = reg->location;
                throw std::runtime_error("memory expression has more than one index register");
            }
            memory.indexReg = std::make_unique<Register>(*reg);
            return;
        }
        throw std::runtime_error("register is not allowed in a memory expression");
    }

    if (containsRegister(node)) {
        throw std::runtime_error("registers in memory expressions must be base or index terms");
    }
    memory.displacementEnabled = true;
    exprAnalyzer.analyze(node, c);
}

std::any SemanticAnalysisVisitor::visit(MemExpr& a, AsmContext& c)
{
    if (!a.memexpr) throw std::runtime_error("memory operand has no address expression");
    if (a.size != 1 && a.size != 2 && a.size != 4) {
        throw std::runtime_error("memory operand has an unsupported size");
    }
    a.baseReg.reset();
    a.indexReg.reset();
    a.scale = 1;
    a.scaleSpecified = false;
    a.displacementEnabled = false;
    collectMemoryTerms(*a.memexpr, 1, a, c);
    return true;
}

std::any SemanticAnalysisVisitor::visit(Register& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(Declaration& a, AsmContext& c)
{
    return true;
}

std::any SemanticAnalysisVisitor::visit(EquNode& a, AsmContext& c)
{
    if (!a.expr) throw std::runtime_error("equ directive has no value expression");
    exprAnalyzer.analyze(*a.expr, c);
    return true;
}
