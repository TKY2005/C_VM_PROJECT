#ifndef TKY_LINKER_LAYOUT_HPP
#define TKY_LINKER_LAYOUT_HPP

#include "../shared/TkyFormat.hpp"
#include<iostream>
#include<sstream>
#if defined(_WIN32)
#include<cstdio>
#include<fcntl.h>
#include<io.h>
#endif

namespace tkyl {
enum class LayoutFormat { Binary, Json };
inline constexpr uint16_t LayoutVersion = 1, LayoutRecordSize = 64;

struct LayoutMetadata {
    bool segmented = false, flat = false;
    uint32_t fileSize = 0, loadAlignment = 1, entry = 0;
    uint32_t dataFileOffset = 0, loadAddress = 0;
    uint64_t codeMemorySize = 0, dataMemorySize = 0, absoluteMemorySize = 0;
};

inline std::string encodeLayout(const LayoutMetadata& layout, LayoutFormat format) {
    if (format == LayoutFormat::Binary) {
        tkyo::Bytes bytes{'T', 'K', 'Y', 'L'};
        tkyo::put(bytes, LayoutVersion, 2);
        tkyo::put(bytes, LayoutRecordSize, 2);
        tkyo::put(bytes, (layout.segmented ? 1u : 0u) | (layout.flat ? 2u : 0u));
        tkyo::put(bytes, layout.fileSize);
        tkyo::put(bytes, layout.loadAlignment);
        tkyo::put(bytes, layout.entry);
        tkyo::put(bytes, layout.segmented && layout.flat ? layout.dataFileOffset : 0);
        tkyo::put(bytes, layout.segmented ? 0 : layout.loadAddress);
        const auto put64 = [&](uint64_t value) {
            tkyo::put(bytes, uint32_t(value >> 32));
            tkyo::put(bytes, uint32_t(value));
        };
        put64(layout.segmented ? layout.codeMemorySize : 0);
        put64(layout.segmented ? layout.dataMemorySize : 0);
        put64(layout.segmented ? 0 : layout.absoluteMemorySize);
        put64(0); // Reserved bytes 56..63.
        return std::string(bytes.begin(), bytes.end());
    }
    std::ostringstream json;
    json << "{\n  \"layout_version\": " << LayoutVersion
         << ",\n  \"addressing\": \"" << (layout.segmented ? "segmented" : "absolute")
         << "\",\n  \"container\": \"" << (layout.flat ? "flat" : "structured")
         << "\",\n  \"file_size\": " << layout.fileSize
         << ",\n  \"load_alignment\": " << layout.loadAlignment;
    if (layout.segmented) {
        json << ",\n  \"entry_offset\": " << layout.entry << ",\n  \"data_file_offset\": ";
        if (layout.flat) json << layout.dataFileOffset; else json << "null";
        json << ",\n  \"code_memory_size\": " << layout.codeMemorySize
             << ",\n  \"data_memory_size\": " << layout.dataMemorySize
             << ",\n  \"ds_equals_ss\": true";
    } else {
        json << ",\n  \"entry_address\": " << layout.entry
             << ",\n  \"load_address\": " << layout.loadAddress
             << ",\n  \"memory_size\": " << layout.absoluteMemorySize;
    }
    json << "\n}\n";
    return json.str();
}

// Call only after successfully writing the executable. Never text-translate TKYL.
inline void writeLayoutOutput(const std::string& output, LayoutFormat format) {
#if defined(_WIN32)
    if (format == LayoutFormat::Binary) {
        std::cout.flush();
        tkyo::require(_setmode(_fileno(stdout), _O_BINARY) != -1,
                      "cannot switch layout stdout to binary mode");
    }
#else
    (void)format;
#endif
    std::cout.write(output.data(), std::streamsize(output.size()));
    std::cout.flush();
    tkyo::require(bool(std::cout), "failed to write layout output");
}
}
#endif
