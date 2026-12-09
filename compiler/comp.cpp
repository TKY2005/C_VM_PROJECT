#include<Compiler.hpp>
#include<Version.hpp>
#include<Backend/AssemblyLowering.hpp>
#include<Driver/AssemblerDriver.hpp>
#include<filesystem>
#include<fstream>
#include<iomanip>
#include<iostream>
#include<iterator>

int main(int argc, char** argv) {
    bool check = false, tokens = false, symbols = false, frames = false, assembly = false, executable = true;
    bool listSymbols = false;
    auto optimization = tky::OptimizationLevel::O1;
    std::string inputPath, outputPath;
    auto usage = []() {
        std::cout << "Usage: tkyc [-O0|-O1|-O] [-s] [-S|--emit-asm|--emit-ir|--check|--tokens|--symbols|--frames] source.tkyc [-o output]\n"
                     "Default: -O1, flat TKY bytecode executable (source.tky without -o), with no entry point or startup.\n"
                     "-O0 retains baseline code generation; -O aliases -O1. The last optimization flag wins.\n"
                     "-s lists final assembler symbols and addresses on stdout while writing bytecode.\n"
                     "-v/--version print the compiler version without compiling a source file.\n"
                     "-S/--emit-asm emit assembly; inspection modes keep text output on stdout or -o.\n";
    };
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-v" || arg == "--version") { std::cout << "TKYC compiler " << tky::compilerVersion << '\n'; return 0; }
        if (arg == "--help" || arg == "-h") { usage(); return 0; }
        if (arg == "-O0") { optimization = tky::OptimizationLevel::O0; continue; }
        if (arg == "-O1" || arg == "-O") { optimization = tky::OptimizationLevel::O1; continue; }
        if (arg == "-s") { listSymbols = true; continue; }
        if (arg == "--check") { check = tokens = symbols = frames = assembly = executable = false; check = true; }
        else if (arg == "--tokens") { check = tokens = symbols = frames = assembly = executable = false; tokens = true; }
        else if (arg == "--symbols") { check = tokens = symbols = frames = assembly = executable = false; symbols = true; }
        else if (arg == "--frames") { check = tokens = symbols = frames = assembly = executable = false; frames = true; }
        else if (arg == "--emit-ir") check = tokens = symbols = frames = assembly = executable = false;
        else if (arg == "--emit-asm" || arg == "-S") { check = tokens = symbols = frames = executable = false; assembly = true; }
        else if (arg == "-o" && i + 1 < argc) outputPath = argv[++i];
        else if (!arg.empty() && arg[0] == '-') { std::cerr << "Unknown option: " << arg << '\n'; return 2; }
        else if (inputPath.empty()) inputPath = arg;
        else { usage(); return 2; }
    }
    if (inputPath.empty()) { usage(); return 2; }
    if (listSymbols && !executable) {
        std::cerr << "-s requires bytecode output; it cannot be combined with inspection or assembly output modes\n"; return 2;
    }
    std::ifstream input(inputPath, std::ios::binary);
    if (!input) { std::cerr << "Cannot open source: " << inputPath << '\n'; return 2; }
    try {
        std::string source(std::istreambuf_iterator<char>(input), {});
        auto compilation = tky::Compiler{}.compileSource(source, inputPath, {}, tky::CompilationMode::Full, optimization);
        if (!compilation.succeeded()) { compilation.context.errors.reportErrors(std::cerr); return 1; }
        std::string assemblyOutput;
        if ((executable || assembly || frames) && !tky::AssemblyLoweringPass{}.run(compilation.context, assemblyOutput)) {
            compilation.context.errors.reportErrors(std::cerr); return 1;
        }
        compilation.context.errors.reportWarnings(std::cerr);
        if (executable && outputPath.empty()) {
            auto destination = std::filesystem::path(inputPath); destination.replace_extension(".tky");
            outputPath = destination.string();
        }
        if (!outputPath.empty()) {
            std::error_code error;
            if (std::filesystem::absolute(inputPath).lexically_normal() == std::filesystem::absolute(outputPath).lexically_normal() ||
                std::filesystem::equivalent(inputPath, outputPath, error)) {
                std::cerr << "Input and output files must differ\n"; return 2;
            }
        }
        if (executable) return tky::assembleExecutable(assemblyOutput, inputPath, outputPath, listSymbols);
        std::ofstream file;
        if (!outputPath.empty()) {
            file.open(outputPath); if (!file) { std::cerr << "Cannot write output: " << outputPath << '\n'; return 2; }
        }
        std::ostream& out = outputPath.empty() ? std::cout : file;
        if (assembly) out << assemblyOutput;
        else if (tokens) for (const auto& token : compilation.tokens)
            out << token.sourceFile << ':' << token.row << ':' << token.column << ' ' << int(token.type) << ' ' << std::quoted(token.tokenstr) << '\n';
        else if (symbols) for (size_t i = 1; i < compilation.context.symbols.size(); ++i) {
            const auto& symbol = compilation.context.symbols[i];
            out << symbol.irName << " : " << symbol.type.str() << " size=" << symbol.size << " address=";
            if (symbol.address) out << "0x" << std::hex << std::setw(8) << std::setfill('0') << *symbol.address << std::dec;
            else out << "relocatable";
            out << " scope=" << symbol.scope << " storage-offset=" << symbol.offset << '\n';
        } else if (frames) {
            for (const auto& function : compilation.context.ir.functions) compilation.context.frames.at(function.name).print(out);
        } else if (!check) compilation.context.ir.print(out);
        if (!out) { std::cerr << "Failed writing compiler output\n"; return 2; }
        return 0;
    } catch (const std::exception& error) { std::cerr << "Compiler error: " << error.what() << '\n'; return 2; }
}
