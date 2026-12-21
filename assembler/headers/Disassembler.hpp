#ifndef DISASSEMBLER_HPP
#define DISASSEMBLER_HPP

#include<cstdint>
#include<optional>
#include<string>

namespace tkyasm { inline constexpr const char* Version = "2.1.0"; }

int disassembleBinary(
    const std::string& sourceFile,
    const std::string& destinationFile,
    const std::optional<uint32_t>& imageBase = std::nullopt
);

#endif
