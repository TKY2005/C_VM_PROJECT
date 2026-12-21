#include<Parser/InlineAssembly.hpp>
#include<Parser/AssemblyFlow.hpp>
#include<Visitors/Visitors.hpp>
#include<algorithm>
#include<cctype>
#include<map>
#include<set>
#include<sstream>
#include<stdexcept>

namespace tky {
namespace {
std::string lower(std::string s) {
    for (auto& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
bool first(char ch) { return std::isalpha(static_cast<unsigned char>(ch)) || ch == '_'; }
bool rest(char ch) { return first(ch) || std::isdigit(static_cast<unsigned char>(ch)); }
const std::set<std::string> registers {
    "al","ah","ax","eax","bl","bh","bx","ebx","cl","ch","cx","ecx",
    "dl","dh","dx","edx","el","eh","ex","eex","fl","fh","fx","efx",
    "bp","sp","si","di","pc","cs","ds","ss"
};
// TKY arities, matching the production assembler.
const std::map<std::string, unsigned>& instructions() {
    static const auto table = [] {
        std::map<std::string, unsigned> result;
        const char* groups[] = {
            "ext nop outs ret end outsw lenw clc clo clz cln cli slc slo slz sln sli iret hlt dbg clrf clp slp pshall popall smode amode",
            "out sqrt cti inc dec len str inps push pop call cale calne cal calle calg calge calb jmp je jne jl jle jg jge jb not nor loop int outc jc jo jnc jno calc calo calnc calno ja jae jbe cala calae calbe livt excep ctf getf jp jnp calp calnp pcreq",
            "set mov add sub mul div pow rnd la inp and or xor nand cmp shl shr outp rem movsx fadd fsub fmul fdiv fmod fcmp"
        };
        for (unsigned n = 0; n < 3; ++n) {
            std::istringstream words(groups[n]); std::string word;
            while (words >> word) result[word] = n;
        }
        return result;
    }();
    return table;
}
struct Failure : std::runtime_error { using std::runtime_error::runtime_error; };
struct Word { std::string text; Token location; };
using Words = std::vector<Word>;
Words lex(const Token& line) {
    Words words;
    for (size_t i = 0; i < line.tokenstr.size();) {
        if (std::isspace(static_cast<unsigned char>(line.tokenstr[i]))) { ++i; continue; }
        if (line.tokenstr[i] == ';') break;
        size_t start = i++;
        if (line.tokenstr[start] == '\'' && i + 1 < line.tokenstr.size() && line.tokenstr[i + 1] == '\'') {
            auto token = line; token.column += int(start);
            token.tokenstr = std::to_string(static_cast<unsigned char>(line.tokenstr[i]));
            words.push_back({token.tokenstr, token}); i += 2; continue;
        }
        if (line.tokenstr[start] == '$') { if (i < line.tokenstr.size() && line.tokenstr[i] == '$') ++i; }
        else if (rest(line.tokenstr[start])) while (i < line.tokenstr.size() && rest(line.tokenstr[i])) ++i;
        else if (std::string("[],.:()+-*/%&|^~!<>=").find(line.tokenstr[start]) == std::string::npos)
            throw Failure("unsupported character in inline assembly");
        else if (i < line.tokenstr.size() && std::string("<>&|=").find(line.tokenstr[start]) != std::string::npos &&
                 (line.tokenstr[i] == line.tokenstr[start] || line.tokenstr[i] == '=')) ++i;
        auto token = line; token.column += int(start); token.tokenstr = line.tokenstr.substr(start, i - start);
        words.push_back({token.tokenstr, token});
    }
    return words;
}
std::string number(std::string text) {
    size_t used = 0;
    try {
        auto value = std::stoull(text, &used, 10);
        if (used == text.size() && value <= UINT32_MAX) return std::to_string(value);
    } catch (const std::exception&) {}
    throw Failure("invalid 32-bit assembly integer literal");
}
unsigned regWidth(const std::string& name) {
    if (name.size() == 2 && name[1] == 'x') return 2;
    if (name.size() == 2 && (name[1] == 'l' || name[1] == 'h')) return 1;
    return 4;
}
struct Operand {
    std::vector<InlineAssemblyPart> parts;
    bool memory = false, reg = false;
    bool readOnly = false;
    unsigned width = 0;
    std::string registerName, object, automaticAddress;
};
struct Analyzer {
    Statement& node;
    size_t function;
    CompilerContext& c;
    std::set<std::string> labels;
    FunctionMode mode() const {
        if (!function) return FunctionMode::Normal;
        return static_cast<Function*>(c.symbols.at(function).declaration)->mode;
    }
    [[noreturn]] void fail(const std::string& message) const { throw Failure(message); }
    size_t symbol(const std::string& name) const {
        const auto id = c.lookup(node.scope, name);
        if (!id) fail("undefined inline assembly name: " + name);
        auto& s = c.symbols[id];
        s.referenced = true;
        if ((s.kind == Symbol::Kind::Local || s.kind == Symbol::Kind::Parameter) && s.ownerFunction != function)
            fail("nested function cannot capture enclosing local: " + name);
        return id;
    }
    unsigned width(Type t, const Token& token) const {
        while (t.kind == Type::Kind::Array) t = *t.element;
        const auto bytes = c.sizeOf(t, token);
        return c.scalar(t) && (bytes == 1 || bytes == 2 || bytes == 4) ? bytes : 0;
    }
    Operand operand(Words words, bool target, bool loadAddress = false) {
        Operand result;
        if (words.empty()) fail("empty inline assembly operand");
        unsigned explicitWidth = 0;
        const auto size = lower(words.front().text);
        if (size == "byte" || size == "word" || size == "dword") {
            explicitWidth = size == "byte" ? 1 : size == "word" ? 2 : 4;
            words.erase(words.begin());
        }
        if (words.empty()) fail("expected an operand after assembly qualifier");
        const bool addressOf = words.front().text == "&";
        if (addressOf) {
            words.erase(words.begin());
            if (explicitWidth || words.size() != 1 || !first(words[0].text[0]) || registers.count(lower(words[0].text)))
                fail("address-of requires one C object, function or assembly label name");
        }
        bool bracket = words.front().text == "[";
        if (bracket) {
            if (words.back().text != "]") fail("unclosed inline assembly memory operand");
            words.erase(words.begin()); words.pop_back(); result.memory = true;
        }
        if (words.empty()) fail("empty inline assembly address");
        if (!bracket && words.size() == 1 && registers.count(lower(words[0].text))) {
            if (explicitWidth) fail("size qualifier requires a memory operand");
            result.reg = true; result.registerName = lower(words[0].text); result.width = regWidth(result.registerName);
            result.parts.push_back({result.registerName, ""}); return result;
        }
        // A bare data name denotes its storage, not a textual value substitution.
        if (!bracket && first(words[0].text[0]) && !registers.count(lower(words[0].text)) &&
            !labels.count(words[0].text) && words[0].text != "__frame_bytes") {
            const auto& s = c.symbols[symbol(words[0].text)];
            if (s.kind != Symbol::Kind::Function && s.kind != Symbol::Kind::Section &&
                !loadAddress && !addressOf) result.memory = true;
        }
        if (explicitWidth && !bracket) fail("TKY sized memory syntax is byte[...], word[...] or dword[...]");
        bool expectValue = true; int depth = 0; unsigned objects = 0;
        for (size_t i = 0; i < words.size(); ++i) {
            const auto& word = words[i]; const auto text = lower(word.text);
            if (first(word.text[0])) {
                if (!expectValue) fail("expected an operator in assembly operand");
                if (word.text == "__frame_bytes") {
                    if (!function || mode() != FunctionMode::Freestanding || addressOf)
                        fail("__frame_bytes is an assembly constant available only in __freestanding functions");
                    result.parts.push_back({"$frame_bytes", ""});
                } else if (registers.count(text)) {
                    if (!result.memory) fail("register expressions require brackets");
                    result.parts.push_back({text, ""});
                } else if (labels.count(word.text)) {
                    result.parts.push_back({"$label:" + word.text, ""});
                } else {
                    const auto& s = c.symbols[symbol(word.text)];
                    if (target && !result.memory && s.kind != Symbol::Kind::Function && s.kind != Symbol::Kind::Section)
                        fail("direct branch target must be an assembly label or function");
                    if (++objects > 1) fail("an assembly address may reference only one C object");
                    result.object = s.irName;
                    if (result.memory && s.type.constQualified()) result.readOnly = true;
                    if (!result.memory && (loadAddress || addressOf) &&
                        (s.kind == Symbol::Kind::Local || s.kind == Symbol::Kind::Parameter)) {
                        if (words.size() != 1) fail("automatic object address requires one name");
                        result.automaticAddress = s.irName;
                    }
                    result.parts.push_back({"", s.irName});
                    if (result.memory && s.kind != Symbol::Kind::Function && s.kind != Symbol::Kind::Section)
                        result.width = width(s.type, word.location);
                }
                expectValue = false;
            } else if (word.text == "$" || word.text == "$$") {
                if (!expectValue) fail("expected an operator in assembly operand");
                result.parts.push_back({word.text, ""}); expectValue = false;
            } else if (std::isdigit(static_cast<unsigned char>(word.text[0]))) {
                if (!expectValue) fail("expected an operator in assembly operand");
                result.parts.push_back({number(word.text), ""}); expectValue = false;
            } else if (word.text == "(") {
                if (!expectValue) fail("expected an operator before '('");
                ++depth; result.parts.push_back({"(", ""});
            } else if (word.text == ")") {
                if (expectValue || --depth < 0) fail("unbalanced assembly expression");
                result.parts.push_back({")", ""});
            } else {
                static const std::set<std::string> binary {"+","-","*","/","%","&","|","^","<<",">>","==","!=","<","<=",">",">=","&&","||"};
                if (expectValue ? (word.text != "+" && word.text != "-" && word.text != "~" && word.text != "!") : !binary.count(word.text))
                    fail("invalid inline assembly expression");
                result.parts.push_back({" " + word.text + " ", ""}); expectValue = true;
            }
        }
        if (expectValue || depth) fail("incomplete inline assembly expression");
        if (result.memory) {
            if (!explicitWidth && !result.width && objects) fail("aggregate operands require byte[...], word[...] or dword[...]");
            result.width = explicitWidth ? explicitWidth : result.width ? result.width : 4;
            result.parts.insert(result.parts.begin(), {result.width == 1 ? "byte[" : result.width == 2 ? "word[" : "dword[", ""});
            result.parts.push_back({"]", ""});
        } else if (addressOf && result.automaticAddress.empty()) {
            // Native MOV dereferences direct symbols; encode &name as an
            // immediate address expression so the VM does not load its contents.
            result.parts.insert(result.parts.begin(), {"(", ""});
            result.parts.push_back({" + 0)", ""});
        }
        return result;
    }
    void run() {
        std::vector<Words> lines;
        for (const auto& line : node.assembly) {
            try {
                auto words = lex(line);
                // MSVC permits __asm to separate instructions on the same line.
                Words segment;
                for (const auto& word : words) {
                    if (word.text == "__asm") {
                        if (!segment.empty()) { lines.push_back(std::move(segment)); segment.clear(); }
                    } else segment.push_back(word);
                }
                if (!segment.empty()) lines.push_back(std::move(segment));
            } catch (const Failure& e) { c.errors.add(line, "inline assembly", e.what()); }
        }
        for (const auto& words : lines) if (words.size() == 2 && words[0].text == ".") {
            const auto name = words[1].text;
            if (!first(name[0]) || name == "__frame_bytes" || registers.count(lower(name)) || !labels.insert(name).second)
                c.errors.add(words[0].location, "inline assembly", "invalid or duplicate inline assembly label: " + name);
        }
        for (auto words : lines) {
            if (words.empty()) continue;
            Token location = words.front().location;
            try {
                if (words[0].text == ".") {
                    if (words.size() != 2 || !labels.count(words[1].text)) fail("TKY labels use .name on a separate line");
                    InlineAssemblyLine line; line.location = location; line.label = true;
                    line.parts.push_back({"$label:" + words[1].text, ""}); node.assemblyPlan.push_back(std::move(line));
                    continue;
                }
                auto op = lower(words.front().text); words.erase(words.begin());
                const auto info = instructions().find(op);
                if (info == instructions().end()) fail("unknown TKY inline assembly instruction: " + op);
                if (function && mode() != FunctionMode::Freestanding && (op == "ret" || op == "iret"))
                    fail("inline assembly must fall through; use a C return statement");
                std::vector<Words> args;
                if (!words.empty()) args.emplace_back();
                for (const auto& word : words) {
                    if (word.text == ",") args.emplace_back(); else args.back().push_back(word);
                }
                if (args.size() != info->second) fail(op + " expects " + std::to_string(info->second) + " operand(s)");
                bool branch = !op.empty() && (op[0] == 'j' || op.find("cal") == 0 || op == "loop");
                std::vector<Operand> operands;
                for (size_t i = 0; i < args.size(); ++i) operands.push_back(operand(std::move(args[i]), branch, op == "la" && i == 1));
                if (op.find("cal") == 0 && !operands.empty() && !operands[0].object.empty()) {
                    for (const auto& symbol : c.symbols)
                        if (symbol.irName == operands[0].object && symbol.signature && symbol.signature->interrupt && !operands[0].memory)
                            fail("interrupt entry cannot be called as a function; use the interrupt instruction");
                }
                const bool writes = (operands.size() == 2 && op != "cmp" && op != "fcmp" && op != "outp") ||
                    op == "pop" || op == "inc" || op == "dec" || op == "not" || op == "nor" || op == "sqrt" ||
                    op == "cti" || op == "ctf" || op == "getf" || op == "pcreq";
                if (writes && !operands.empty() && operands[0].readOnly) fail("assembly destination is const-qualified");
                if (op == "pcreq" && !operands[0].reg && !operands[0].memory)
                    fail("pcreq requires a writable register or memory operand");
                if (operands.size() == 2 && operands[0].memory && operands[1].memory) fail("an instruction can contain at most one memory operand");
                if (operands.size() == 2 && !operands[0].reg && !operands[0].memory) fail("assembly destination must be a register or memory");
                if (operands.size() == 2 && operands[1].width > operands[0].width) fail("source operand cannot be larger than destination");
                if (op == "movsx" && (!operands[0].width || !operands[1].width || operands[1].width >= operands[0].width))
                    fail("movsx requires an explicitly sized byte-to-word/dword or word-to-dword widening");
                if ((op == "ctf" || op == "cti" || op == "getf") &&
                    (operands[0].width != 4 || (!operands[0].reg && !operands[0].memory) || (op == "getf" && !operands[0].reg)))
                    fail(op + " requires a writable 32-bit operand");
                if ((op == "fadd" || op == "fsub" || op == "fmul" || op == "fdiv" || op == "fmod" || op == "fcmp") &&
                    (operands[0].width != 4 || (operands[1].width && operands[1].width != 4)))
                    fail("floating-point instructions require 32-bit operands");
                InlineAssemblyLine line; line.location = location; line.opcode = op;
                for (const auto& value : operands) for (const auto& part : value.parts)
                    if (part.text == "bp" || part.text == "sp") line.frameAccess = true;
                if (op == "mov" && operands.size() == 2 && operands[0].memory && operands[1].reg &&
                    operands[0].parts.size() == 3 && !operands[0].parts[1].symbol.empty()) {
                    line.outputObject = operands[0].parts[1].symbol;
                    line.outputRegister = operands[1].registerName;
                    line.outputBytes = operands[1].width;
                    line.outputStorageBytes = operands[0].width;
                }
                if (!operands.empty()) {
                    line.writesSP = writes && operands[0].registerName == "sp";
                    if (op == "push" || op == "pop") line.stackRegister = operands[0].registerName;
                    if (operands[0].parts.size() == 1 && operands[0].parts[0].text.find("$label:") == 0)
                        line.branchTarget = operands[0].parts[0].text.substr(7);
                }
                const auto automatic = std::find_if(operands.begin(), operands.end(), [](const auto& value) {
                    return !value.automaticAddress.empty();
                });
                if (automatic != operands.end()) {
                    static const std::set<std::string> working {"eax","ebx","ecx","edx","eex","efx","si","di"};
                    if (operands.size() != 2 || automatic != operands.begin() + 1 ||
                        (op != "mov" && op != "set" && op != "la") || !operands[0].reg ||
                        !working.count(operands[0].registerName))
                        fail("automatic object addresses require mov/la to a 32-bit working register");
                    line.addressRegister = operands[0].registerName;
                    line.addressObject = automatic->automaticAddress;
                    node.assemblyPlan.push_back(std::move(line)); continue;
                }
                line.parts.push_back({op + (operands.empty() ? "" : " "), ""});
                for (size_t i = 0; i < operands.size(); ++i) {
                    if (i) line.parts.push_back({", ", ""});
                    line.parts.insert(line.parts.end(), operands[i].parts.begin(), operands[i].parts.end());
                }
                node.assemblyPlan.push_back(std::move(line));
            } catch (const Failure& e) { c.errors.add(location, "inline assembly", e.what()); }
        }
    }
};
}
void analyzeInlineAssembly(Statement& node, size_t function, CompilerContext& c) {
    node.assemblyPlan.clear();
    Analyzer{node, function, c, {}}.run();
    node.assemblyFallsThrough = true;
    if (function && static_cast<Function*>(c.symbols.at(function).declaration)->mode == FunctionMode::Freestanding)
        node.assemblyFallsThrough = assemblyFallsThrough(node.assemblyPlan);
}
}
