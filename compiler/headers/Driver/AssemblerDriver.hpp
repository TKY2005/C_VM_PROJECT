#ifndef TKYC_ASSEMBLER_DRIVER_HPP
#define TKYC_ASSEMBLER_DRIVER_HPP
#include<string>
#include<vector>
#include<cstdint>

namespace tky {
// CLI bridge to the production assembler. No subprocesses or temporary files.
int assembleExecutable(const std::string& assembly, const std::string& sourceName,
                       const std::string& destination, bool printSymbols = false);
int assembleObject(const std::string& assembly, const std::string& sourceName, std::vector<uint8_t>& bytes,
                   const std::vector<std::string>& functions = {}, bool absolute = false);
}
#endif
