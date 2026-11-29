#ifndef TKYC_ASSEMBLER_DRIVER_HPP
#define TKYC_ASSEMBLER_DRIVER_HPP
#include<string>

namespace tky {
// CLI bridge to the production assembler. No subprocesses or temporary files.
int assembleExecutable(const std::string& assembly, const std::string& sourceName,
                       const std::string& destination, bool printSymbols = false);
}
#endif
