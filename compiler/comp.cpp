#include<Compiler.hpp>
#include<Version.hpp>
#include<Backend/AssemblyLowering.hpp>
#include<Driver/AssemblerDriver.hpp>
#include "../linker/Linker.hpp"
#include<filesystem>
#include<fstream>
#include<iomanip>
#include<iostream>
#include<sstream>

namespace {
void inspect(tky::Compilation& compilation, std::ostream& out, bool tokens, bool symbols, bool frames, bool check) {
    if (tokens) for (const auto& token : compilation.tokens)
        out << token.sourceFile << ':' << token.row << ':' << token.column << ' ' << int(token.type) << ' ' << std::quoted(token.tokenstr) << '\n';
    else if (symbols) for (size_t i = 1; i < compilation.context.symbols.size(); ++i) {
        const auto& symbol = compilation.context.symbols[i];
        out << symbol.irName << " : " << symbol.type.str() << " size=" << symbol.size << " address=relocatable"
            << " scope=" << symbol.scope << " storage-offset=" << symbol.offset;
        if (symbol.storage == tky::StorageClass::Static) out << " storage=static";
        if (symbol.storage == tky::StorageClass::Extern) out << " storage=extern";
        if (symbol.privateLinkage) out << " linkage=private";
        out << '\n';
    } else if (frames) for (const auto& function : compilation.context.ir.functions)
        compilation.context.frames.at(function.name).print(out);
    else if (!check) compilation.context.ir.print(out);
}
}

int main(int argc, char** argv) {
    bool check = false, tokens = false, symbols = false, frames = false, assembly = false, executable = true;
    bool objectOnly = false, listSymbols = false, flatten = false, legacyFlat = false, outputSpecified = false;
    bool segmented = true, segmentedRequested = false, listLayout = false;
    auto layoutFormat = tkyl::LayoutFormat::Binary;
    auto optimization = tky::OptimizationLevel::O1;
    std::vector<std::string> inputPaths;
    std::string outputPath, config;
    auto usage = []() {
        std::cout << "Usage: tkyc [-O0|-O1|-O] sources... [objects.tkyo...] [-o program.tky] [-s] [--config script] [--absolute|--segmented] [--flatten] [-l|-lb|-lj]\n"
                     "       tkyc [-O0|-O1|-O] sources... -f [-o output.tky] [-s]\n"
                     "       tkyc [-O0|-O1|-O] -c source.tkyc\n"
                     "       tkyc [-S|--emit-asm|--emit-ir|--check|--tokens|--symbols|--frames] sources... [-o output]\n"
                     "Normally each source is a separate translation unit; imports are include-once within that unit.\n"
                     "Default: -O1, internally assemble/link to a structured segmented TKY executable.\n"
                     "Without -o, use the first input's name with a .tky extension.\n"
                     "-c accepts exactly one source, rejects -o, and writes source.tkyo beside it (TKYO v2.0).\n"
                     "-S/--emit-asm emit object-ready assembly; inspection output goes to stdout or -o.\n"
                     "--absolute selects fixed addresses; --segmented (default) selects CS/DS offsets with DS=SS.\n"
                     "-l/-lb list binary TKYL layout; -lj lists JSON; -s lists the map (stderr when combined with -l).\n"
                     "--flatten selects headerless output without changing the addressing model.\n"
                     "-f selects legacy headerless assembly: one shared program scope, with sources/layout in command-line order.\n"
                     "With -f, -s lists final assembler symbols; object inputs and linker options are not supported.\n"
                     "--config/-T accepts a linker script. No startup code or stack initialization is generated.\n"
                     "-O aliases -O1; the last optimization flag wins. -v/--version prints the version.\n";
    };
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-v" || arg == "--version") { std::cout << "TKYC compiler " << tky::compilerVersion << '\n'; return 0; }
        if (arg == "--help" || arg == "-h") { usage(); return 0; }
        if (arg == "-O0") { optimization = tky::OptimizationLevel::O0; continue; }
        if (arg == "-O1" || arg == "-O") { optimization = tky::OptimizationLevel::O1; continue; }
        if (arg == "-s") { listSymbols = true; continue; }
        if (arg == "-c") { objectOnly = true; continue; }
        if (arg == "-f") { legacyFlat = true; continue; }
        if (arg == "--flatten") { flatten = true; continue; }
        if (arg == "--absolute") { segmented = false; segmentedRequested = false; continue; }
        if (arg == "--segmented") { segmented = true; segmentedRequested = true; continue; }
        if (arg == "-l" || arg == "-lb" || arg == "-lj") {
            listLayout = true; layoutFormat = arg == "-lj" ? tkyl::LayoutFormat::Json : tkyl::LayoutFormat::Binary; continue;
        }
        if (arg == "-o" || arg == "--config" || arg == "-T") {
            if (i + 1 == argc) { std::cerr << "Missing value for " << arg << '\n'; return 2; }
            if (arg == "-o") { outputSpecified = true; outputPath = argv[++i]; }
            else { if (!config.empty()) { std::cerr << "Linker config specified twice\n"; return 2; } config = argv[++i]; }
            continue;
        }
        if (arg == "--check") { check = tokens = symbols = frames = assembly = executable = false; check = true; }
        else if (arg == "--tokens") { check = tokens = symbols = frames = assembly = executable = false; tokens = true; }
        else if (arg == "--symbols") { check = tokens = symbols = frames = assembly = executable = false; symbols = true; }
        else if (arg == "--frames") { check = tokens = symbols = frames = assembly = executable = false; frames = true; }
        else if (arg == "--emit-ir") check = tokens = symbols = frames = assembly = executable = false;
        else if (arg == "--emit-asm" || arg == "-S") { check = tokens = symbols = frames = executable = false; assembly = true; }
        else if (!arg.empty() && arg.front() == '-') { std::cerr << "Unknown option: " << arg << '\n'; return 2; }
        else inputPaths.push_back(arg);
    }
    if (inputPaths.empty()) { usage(); return 2; }
    if (legacyFlat && (segmentedRequested || listLayout)) { std::cerr << "-f is absolute legacy output; segmented images/layout output require linking\n"; return 2; }
    if (listLayout && (!executable || objectOnly)) { std::cerr << "-l requires linked executable output\n"; return 2; }
    if (legacyFlat && (objectOnly || !executable || flatten || !config.empty())) {
        std::cerr << "-f requires executable output and cannot be combined with -c, inspection modes or linker options\n"; return 2;
    }
    if (objectOnly && (inputPaths.size() != 1 || outputSpecified || !executable || listSymbols || flatten || !config.empty())) {
        std::cerr << "-c requires exactly one source and cannot be combined with -o, -s, inspection modes or linker options\n"; return 2;
    }
    if (!executable && (listSymbols || flatten || !config.empty())) {
        std::cerr << "Linker options require executable output\n"; return 2;
    }
    try {
        if (objectOnly) {
            const auto extension = std::filesystem::u8path(inputPaths.front()).extension().string();
            if (extension == ".tkyo" || extension == ".o") { std::cerr << "This mode requires source files, not object inputs\n"; return 2; }
        }
        if (objectOnly || (executable && !outputSpecified)) {
            auto destination = std::filesystem::u8path(inputPaths.front());
            destination.replace_extension(objectOnly ? ".tkyo" : ".tky"); outputPath = destination.string();
        }
        std::vector<std::string> protectedPaths = inputPaths;
        if (!config.empty()) protectedPaths.push_back(config);
        auto protect = [&]() {
            if (outputPath.empty()) return;
            for (const auto& path : protectedPaths) if (tkyo::sameFile(path, outputPath))
                throw std::runtime_error("Input and output files must differ: " + path);
        };
        protect();
        if (legacyFlat) {
            std::vector<tky::SourceInput> inputs;
            for (const auto& path : inputPaths) {
                const auto bytes = tkyo::readFile(path);
                const auto extension = std::filesystem::u8path(path).extension().string();
                if ((bytes.size() >= 4 && tkyo::get(bytes,0) == 0x544b594f) || extension == ".tkyo" || extension == ".o") {
                    std::cerr << "-f requires source files, not object inputs\n"; return 2;
                }
                inputs.push_back({std::string(bytes.begin(),bytes.end()),path});
            }
            auto compilation = tky::Compiler{}.compileSources(inputs, {}, tky::CompilationMode::Full, optimization);
            if (!compilation.succeeded()) { compilation.context.errors.reportErrors(std::cerr); return 1; }
            for (const auto& source : compilation.context.errors.sourceLines) protectedPaths.push_back(source.first);
            protect();
            for (const auto& symbol : compilation.context.symbols)
                if (symbol.storage == tky::StorageClass::Extern && symbol.referenced && symbol.declaration)
                    compilation.context.errors.add(symbol.declaration->token, "link", "unresolved extern variable '" +
                        symbol.name + "': legacy flat output requires a definition in the supplied sources/imports");
            std::string assemblyOutput;
            if (compilation.context.errors.hasFailed() || !tky::AssemblyLoweringPass{}.run(compilation.context,assemblyOutput)) {
                compilation.context.errors.reportErrors(std::cerr); return 1;
            }
            compilation.context.errors.reportWarnings(std::cerr);
            return tky::assembleExecutable(assemblyOutput,inputPaths.front(),outputPath,listSymbols);
        }
        std::vector<tkyo::ObjectFile> objects;
        tkyo::Bytes objectBytes;
        std::ostringstream text;
        for (const auto& path : inputPaths) {
            const auto bytes = tkyo::readFile(path);
            const auto extension = std::filesystem::u8path(path).extension().string();
            const bool object = (bytes.size() >= 4 && tkyo::get(bytes,0) == 0x544b594f) || extension == ".tkyo" || extension == ".o";
            if (object) {
                if (objectOnly || !executable) { std::cerr << "This mode requires source files, not object inputs\n"; return 2; }
                objects.push_back(tkyo::decodeObject(bytes,path)); continue;
            }
            auto compilation = tky::Compiler{}.compileSource(std::string(bytes.begin(),bytes.end()), path, {}, tky::CompilationMode::Object, optimization);
            if (!compilation.succeeded()) { compilation.context.errors.reportErrors(std::cerr); return 1; }
            for (const auto& source : compilation.context.errors.sourceLines) protectedPaths.push_back(source.first);
            protect();
            std::string assemblyOutput;
            if ((executable || assembly || frames) && !tky::AssemblyLoweringPass{}.run(compilation.context, assemblyOutput)) {
                compilation.context.errors.reportErrors(std::cerr); return 1;
            }
            compilation.context.errors.reportWarnings(std::cerr);
            if (executable) {
                std::vector<std::string> functions;
                for (const auto& symbol : compilation.context.symbols)
                    if (symbol.kind == tky::Symbol::Kind::Function) functions.push_back(symbol.assemblyName);
                if (tky::assembleObject(assemblyOutput,path,objectBytes,functions,!segmented)) return 1;
                auto objectPath = std::filesystem::u8path(path); objectPath.replace_extension(".tkyo");
                objects.push_back(tkyo::decodeObject(objectBytes,objectPath.string()));
            } else {
                if (inputPaths.size() > 1 && !check) text << "; translation unit: " << path << '\n';
                if (assembly) text << assemblyOutput;
                else inspect(compilation,text,tokens,symbols,frames,check);
            }
        }
        protect();
        if (objectOnly) { tkyo::writeFile(outputPath, objectBytes); return 0; }
        if (executable) {
            tkyl::Options options; options.output = outputPath; options.config = config; options.flatten = flatten; options.map = listSymbols; options.segmented = segmented; options.listLayout = listLayout; options.layoutFormat = layoutFormat;
            tkyo::Bytes linked; std::string layout;
            try { linked = tkyl::linkObjects(std::move(objects),options,listLayout?&layout:nullptr); }
            catch (const std::exception& error) { std::cerr << "Link failed: " << error.what() << '\n'; return 1; }
            tkyo::writeFile(outputPath,linked); if(listLayout)tkyl::writeLayoutOutput(layout,layoutFormat); return 0;
        }
        if (outputPath.empty()) std::cout << text.str();
        else {
            std::ofstream file(std::filesystem::u8path(outputPath));
            if (!file) throw std::runtime_error("Cannot write output: " + outputPath);
            file << text.str(); if (!file) throw std::runtime_error("Failed writing compiler output");
        }
        return 0;
    } catch (const std::exception& error) { std::cerr << "Compiler error: " << error.what() << '\n'; return 2; }
}
