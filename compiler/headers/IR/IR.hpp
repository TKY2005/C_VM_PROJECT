#ifndef TKYC_IR_HPP
#define TKYC_IR_HPP

#include<Parser/AST.hpp>
#include<ostream>

namespace tky {
enum class OptimizationLevel { O0, O1 };
struct IRCallArgument {
    Type type;
    std::string value;
};
struct IRInstruction {
    std::string result, opcode;
    Type type;
    std::vector<std::string> operands;
    Token location;
    // Structured call operands; backends must not parse the printed type/value strings.
    std::vector<IRCallArgument> callArguments = {};
    // Opaque side-effecting region, kept at its original instruction position.
    std::vector<InlineAssemblyLine> assembly = {};
};
struct IRBlock {
    std::string label;
    std::vector<IRInstruction> instructions;
    bool terminated = false;
};
struct IRFunction {
    std::string name;
    Type returnType;
    std::vector<std::pair<std::string, Type>> parameters;
    std::vector<IRBlock> blocks;
    // One binding per argument; an empty entry denotes an SSA-promoted parameter.
    std::vector<std::string> parameterLocals = {};
    Token location = {};
    FunctionMode mode = FunctionMode::Normal;
    bool entry = false;
};
struct IRData {
    uint32_t offset = 0;
    unsigned width = 1;
    std::string value; // Numeric bits or a symbolic address expression.
};
struct IRGlobal {
    std::string name;
    Type type;
    uint32_t size = 0;
    std::optional<uint32_t> address;
    std::string section;
    bool staticInitialized = false;
    std::vector<IRData> data = {};
    bool external = false, internal = false;
    bool uninitialized = false;
    bool writable = true;
};
struct IRLayout {
    std::string kind, symbol;
    std::optional<uint32_t> value;
    Token location;
    std::vector<InlineAssemblyLine> assembly = {};
    std::vector<std::string> attributes = {};
};
struct IRModule {
    std::vector<std::string> typeDefinitions;
    std::vector<IRLayout> layout;
    std::vector<IRGlobal> globals;
    std::vector<IRFunction> functions;
    std::vector<std::string> strings;
    void print(std::ostream&) const;
};
}
#endif
