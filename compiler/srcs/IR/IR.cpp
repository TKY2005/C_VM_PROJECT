#include<IR/IR.hpp>
#include<iomanip>

namespace tky {
namespace {
void printAssembly(std::ostream& out, const std::vector<InlineAssemblyLine>& assembly) {
    for (const auto& line : assembly) {
        out << (line.label ? "    ." : "    ");
        if (!line.addressObject.empty()) out << "la " << line.addressRegister << ", " << line.addressObject;
        for (const auto& part : line.parts) out << (part.symbol.empty() ?
            part.text.find("$label:") == 0 ? part.text.substr(7) : part.text == "$frame_bytes" ? "__frame_bytes" : part.text : part.symbol);
        out << '\n';
    }
}
}
void IRModule::print(std::ostream& out) const {
    out << "; TKY IR v1 - frontend IR, 32-bit pointers, big-endian target\n";
    for (const auto& type : typeDefinitions) out << type << '\n';
    for (const auto& event : layout) {
        out << "layout " << event.kind << ' ' << std::quoted(event.symbol);
        if (event.value) out << ' ' << *event.value;
        for (const auto& attribute : event.attributes) out << ", " << attribute;
        out << '\n';
        printAssembly(out, event.assembly);
    }
    for (size_t i = 0; i < strings.size(); ++i) {
        out << "@.str" << i << " = string ";
        out << '"';
        for (unsigned char c : strings[i]) {
            if (c >= 32 && c < 127 && c != '"' && c != '\\') out << char(c);
            else out << '\\' << std::hex << std::setw(2) << std::setfill('0') << unsigned(c) << std::dec;
        }
        out << "\\00\"\n";
    }
    for (const auto& global : globals) {
        out << global.name << " = " << (global.external ? "extern " : global.internal ? "internal global " : "global ")
            << global.type.str() << " size " << global.size;
        if (global.address) out << " address " << *global.address;
        else out << " address relocatable";
        out << " section " << std::quoted(global.section) << '\n';
        if (global.staticInitialized) for (const auto& item : global.data)
            out << "  data +" << item.offset << " width " << item.width << ' ' << item.value << '\n';
    }
    for (const auto& function : functions) {
        out << "\nfunction ";
        if (function.entry) out << "__entry ";
        if (function.mode == FunctionMode::Interrupt) out << "__interrupt ";
        if (function.mode == FunctionMode::Freestanding && !function.entry) out << "__freestanding ";
        out << function.returnType.str() << ' ' << function.name << '(';
        for (size_t i = 0; i < function.parameters.size(); ++i) {
            if (i) out << ", ";
            out << function.parameters[i].second.str() << ' ' << function.parameters[i].first;
        }
        out << ") {\n";
        for (const auto& block : function.blocks) {
            out << block.label << ":\n";
            for (const auto& instruction : block.instructions) {
                out << "  "; if (!instruction.result.empty()) out << instruction.result << " = ";
                out << instruction.opcode << ' ' << instruction.type.str();
                for (size_t i = 0; i < instruction.operands.size(); ++i) out << (i ? ", " : " ") << instruction.operands[i];
                out << '\n';
                printAssembly(out, instruction.assembly);
            }
        }
        out << "}\n";
    }
}
}
