// Built with assembler headers first: its global parser/tokenizer types are
// isolated from the compiler frontend's same-named headers in other TUs.
#include<Assembler.hpp>
#include<Driver/AssemblerDriver.hpp>
#include<limits>
#include "../../../shared/TkyFormat.hpp"
#include<set>

namespace tky {
int assembleObject(const std::string& assembly, const std::string& sourceName, std::vector<uint8_t>& bytes,
                   const std::vector<std::string>& functions, bool absolute) {
    std::vector<uint8_t> result;
    const int status = Assembler{}.assembleText(assembly, sourceName + " (generated assembly)", "",
        false, std::numeric_limits<uint64_t>::max(), {}, false, false, &result, absolute);
    if (status != ASM_SUCCESS) return 1;
    // Assembly labels are NOTYPE. Preserve compiler knowledge for both defined
    // functions and imported prototypes without changing any object-local indices.
    const std::set<std::string> functionNames(functions.begin(), functions.end());
    const auto object = tkyo::decodeObject(result, sourceName);
    for (uint32_t i = 0; i < tkyo::get(result,16); ++i) {
        const uint64_t record = uint64_t(tkyo::get(result,12)) + uint64_t(i)*tkyo::SectionSize;
        if (tkyo::get(result,record+20,1) != tkyo::Symtab) continue;
        const auto offset = tkyo::get(result,record+4);
        for (size_t s = 0; s < object.symbols.size(); ++s) if (functionNames.count(object.symbols[s].name))
            result[size_t(offset)+s*tkyo::SymbolSize+12] = uint8_t((object.symbols[s].info & 0xf0) | tkyo::Function);
    }
    tkyo::decodeObject(result, sourceName);
    bytes = std::move(result); return 0;
}
int assembleExecutable(const std::string& assembly, const std::string& sourceName,
                       const std::string& destination, bool printSymbols) {
    const int status = Assembler{}.assembleText(assembly, sourceName + " (generated assembly)", destination,
                                              false, std::numeric_limits<uint64_t>::max(), {}, printSymbols, true);
    return status == ASM_SUCCESS ? 0 : status == ERR_OUTPUT_IO ? 2 : 1;
}
}
