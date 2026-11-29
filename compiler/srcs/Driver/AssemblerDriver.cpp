// Built with assembler headers first: its global parser/tokenizer types are
// isolated from the compiler frontend's same-named headers in other TUs.
#include<Assembler.hpp>
#include<Driver/AssemblerDriver.hpp>
#include<limits>

namespace tky {
int assembleExecutable(const std::string& assembly, const std::string& sourceName,
                       const std::string& destination, bool printSymbols) {
    const int status = Assembler{}.assembleText(assembly, sourceName + " (generated assembly)", destination,
                                              false, std::numeric_limits<uint64_t>::max(), {}, printSymbols);
    return status == ASM_SUCCESS ? 0 : status == ERR_OUTPUT_IO ? 2 : 1;
}
}
