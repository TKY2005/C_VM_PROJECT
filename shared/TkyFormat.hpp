#ifndef TKY_FORMAT_HPP
#define TKY_FORMAT_HPP

#include<algorithm>
#include<cstdint>
#include<filesystem>
#include<fstream>
#include<iterator>
#include<map>
#include<set>
#include<stdexcept>
#include<string>
#include<vector>

// On-disk records are explicitly serialized, never mapped onto native structs.
namespace tkyo {
inline constexpr uint16_t ObjectVersion = 2, ObjectHeaderSize = 28, LegacyObjectHeaderSize = 24,
    ExecutableVersion = 1, SectionSize = 24,
    SymbolSize = 13, RelocationSize = 17, ExecutableHeaderSize = 36, LoadSize = 24;
inline constexpr uint32_t Undefined = 0xffffffffu, Absolute = 0xfffffffeu;
inline constexpr uint32_t NoEntrySymbol = 0xffffffffu;
enum SectionType : uint8_t { Progbits = 1, Nobits = 2, Symtab = 3, Strtab = 4, Reloc = 5 };
enum SectionFlags : uint8_t { Alloc = 1, Write = 2, Exec = 4 };
enum SymbolKind : uint8_t { Notype = 0, Function = 1, Object = 2, SectionSymbol = 3 };
inline constexpr uint8_t Global = 0x10, Abs32 = 1, SegOff32 = 2;
inline constexpr uint32_t ExecutableSegmented = 1;
using Bytes = std::vector<uint8_t>;
inline void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
inline uint32_t checked(uint64_t n) {
    require(n <= UINT32_MAX, "size or address exceeds 32 bits"); return uint32_t(n);
}
inline bool powerOfTwo(uint32_t n) { return n && !(n & (n - 1)); }
inline uint64_t align(uint64_t n, uint32_t a) {
    require(powerOfTwo(a), "alignment must be a positive power of two");
    return (n + a - 1) & ~uint64_t(a - 1);
}
inline void put(Bytes& bytes, uint32_t value, unsigned width = 4) {
    for (unsigned i = width; i; --i) bytes.push_back(uint8_t(value >> ((i - 1) * 8)));
}
inline uint32_t get(const Bytes& bytes, uint64_t offset, unsigned width = 4) {
    require(offset <= bytes.size() && width <= bytes.size() - offset, "truncated binary field");
    uint32_t result = 0;
    for (unsigned i = 0; i < width; ++i) result = (result << 8) | bytes[size_t(offset + i)];
    return result;
}
inline void patch(Bytes& bytes, uint64_t offset, uint32_t value) {
    require(offset <= bytes.size() && 4 <= bytes.size() - offset, "patch exceeds stored section bytes");
    for (unsigned i = 0; i < 4; ++i) bytes[size_t(offset + i)] = uint8_t(value >> (24 - i * 8));
}
inline Bytes readFile(const std::string& path) {
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
    require(bool(file), "cannot open input: " + path);
    const auto size = file.tellg(); require(size >= 0 && uint64_t(size) <= UINT32_MAX, "invalid input size: " + path);
    Bytes bytes(static_cast<size_t>(size)); file.seekg(0);
    if (!bytes.empty()) file.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
    require(bool(file), "cannot read input: " + path); return bytes;
}
inline void writeFile(const std::string& path, const Bytes& bytes) {
    std::ofstream file(std::filesystem::u8path(path), std::ios::binary);
    require(bool(file), "cannot open output: " + path);
    if (!bytes.empty()) file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    require(bool(file), "cannot write output: " + path);
}
inline bool sameFile(const std::string& a, const std::string& b) {
    const auto x = std::filesystem::absolute(std::filesystem::u8path(a)).lexically_normal();
    const auto y = std::filesystem::absolute(std::filesystem::u8path(b)).lexically_normal();
    std::error_code ec; return x == y || std::filesystem::equivalent(x, y, ec);
}
struct Section {
    std::string name;
    uint8_t type = Progbits, flags = Alloc | Write;
    uint32_t alignment = 1, memorySize = 0;
    Bytes bytes;
};
struct Symbol {
    std::string name;
    uint32_t section = Undefined, value = 0;
    uint8_t info = Notype;
};
struct Relocation {
    uint32_t section = 0, symbol = 0, offset = 0;
    uint8_t type = Abs32;
    int32_t addend = 0;
};
struct ObjectFile {
    std::string path;
    std::vector<Section> sections;
    std::vector<Symbol> symbols;
    std::vector<Relocation> relocations;
    uint32_t entrySymbol = NoEntrySymbol;
    uint16_t version = ObjectVersion;
};
inline void validateObjectEntry(const ObjectFile& object) {
    if (object.entrySymbol == NoEntrySymbol) return;
    require(object.entrySymbol < object.symbols.size(), "entry symbol index exceeds symbol table");
    const auto& symbol = object.symbols[object.entrySymbol];
    require(symbol.section < object.sections.size(), "entry symbol must be section-defined: " + symbol.name);
    const auto& section = object.sections[symbol.section];
    require(section.type == Progbits && (section.flags & Alloc) && (section.flags & Exec) &&
            symbol.value < section.bytes.size(), "entry symbol must lie within executable stored bytes: " + symbol.name);
    const auto kind = symbol.info & 15;
    require(kind == Notype || kind == Function, "entry symbol must be a code label or function: " + symbol.name);
}
struct LoadRegion {
    uint32_t address = 0, memorySize = 0, alignment = 1;
    uint8_t permissions = 0;
    Bytes bytes;
};
struct ExecutableFile {
    uint32_t entry = 0;
    bool segmented = false;
    std::vector<LoadRegion> regions;
};
// Decode metadata only. Loading guest memory remains software-defined.
inline ExecutableFile decodeExecutable(const Bytes& bytes) {
    require(bytes.size() >= ExecutableHeaderSize, "truncated executable header");
    require(get(bytes, 0) == 0x544b5900, "not a TKY executable");
    require(get(bytes, 4, 2) == ExecutableVersion && get(bytes, 6, 2) == ExecutableHeaderSize,
            "unsupported executable version/header size");
    require(get(bytes, 8) == bytes.size(), "invalid executable file size");
    require(!(get(bytes,12) & ~ExecutableSegmented) && !get(bytes,28) && !get(bytes,32), "unsupported executable flags/metadata");
    const uint32_t directory = get(bytes,20), count = get(bytes,24);
    require(directory >= ExecutableHeaderSize && uint64_t(directory) + uint64_t(count)*LoadSize <= bytes.size(),
            "invalid executable directory range");
    using Range = std::pair<uint64_t,uint64_t>;
    std::vector<Range> fileRanges{{0,ExecutableHeaderSize},{directory,uint64_t(directory)+uint64_t(count)*LoadSize}}, memoryRanges[2];
    ExecutableFile result; result.entry = get(bytes,16);
    result.segmented = (get(bytes,12) & ExecutableSegmented) != 0;
    bool entryValid = false;
    for(uint32_t i=0; i<count; ++i) {
        const uint64_t p = uint64_t(directory)+uint64_t(i)*LoadSize;
        const uint32_t offset = get(bytes,p), size = get(bytes,p+4);
        LoadRegion region; region.address=get(bytes,p+8); region.memorySize=get(bytes,p+12);
        region.alignment=get(bytes,p+16); region.permissions=uint8_t(get(bytes,p+20,1));
        require(!(region.permissions & ~7) && !get(bytes,p+21,3), "invalid executable permissions/reserved fields");
        require(powerOfTwo(region.alignment) && region.address % region.alignment == 0,
                "invalid executable region alignment");
        require(size <= region.memorySize && uint64_t(offset)+size <= bytes.size(), "invalid executable payload range/size");
        require(uint64_t(region.address)+region.memorySize <= 0x100000000ull, "executable memory range exceeds address space");
        if(size) {
            require(offset % region.alignment == 0, "misaligned executable payload");
            fileRanges.emplace_back(offset,uint64_t(offset)+size);
            region.bytes.assign(bytes.begin()+offset,bytes.begin()+offset+size);
        } else require(offset == 0, "empty executable region must have zero file offset");
        const unsigned group = result.segmented && !(region.permissions & 4) ? 1 : 0;
        if(region.memorySize) memoryRanges[group].emplace_back(region.address,uint64_t(region.address)+region.memorySize);
        if((region.permissions & 4) && result.entry >= region.address &&
           uint64_t(result.entry) < uint64_t(region.address)+size) entryValid=true;
        result.regions.push_back(std::move(region));
    }
    auto disjoint = [](std::vector<Range>& ranges, const char* message) {
        std::sort(ranges.begin(),ranges.end());
        for(size_t i=1;i<ranges.size();++i) require(ranges[i].first >= ranges[i-1].second,message);
    };
    disjoint(fileRanges,"overlapping executable file ranges");
    for (auto& ranges : memoryRanges) disjoint(ranges,"overlapping executable memory ranges");
    require(entryValid,"entry point is not within executable stored bytes");
    return result;
}
inline bool validUtf8(const Bytes& bytes, size_t begin, size_t end) {
    for (size_t i = begin; i < end;) {
        uint32_t cp = bytes[i++]; unsigned n = 0;
        if (cp < 0x80) continue;
        uint32_t minimum = 0;
        if (cp >= 0xc2 && cp <= 0xdf) { n = 1; cp &= 31; minimum = 0x80; }
        else if (cp >= 0xe0 && cp <= 0xef) { n = 2; cp &= 15; minimum = 0x800; }
        else if (cp >= 0xf0 && cp <= 0xf4) { n = 3; cp &= 7; minimum = 0x10000; }
        else return false;
        if (n > end - i) return false;
        while (n--) { auto c = bytes[i++]; if ((c & 0xc0) != 0x80) return false; cp = (cp << 6) | (c & 63); }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}
inline Bytes encodeObject(const ObjectFile& object) {
    validateObjectEntry(object);
    auto sections = object.sections;
    for (const auto& section : sections) require(section.type == Progbits || section.type == Nobits, "writer received a metadata section");
    sections.push_back({".symtab", Symtab, 0, 1, 0, {}});
    sections.push_back({".strtab", Strtab, 0, 1, 0, {0}});
    sections.push_back({".reloc", Reloc, 0, 1, 0, {}});
    auto& strings = sections[sections.size() - 2].bytes;
    std::map<std::string, uint32_t> names{{"", 0}};
    auto intern = [&](const std::string& name) {
        require(name.find('\0') == std::string::npos, "embedded null in a name");
        auto found = names.find(name); if (found != names.end()) return found->second;
        uint32_t offset = checked(strings.size()); strings.insert(strings.end(), name.begin(), name.end()); strings.push_back(0);
        names[name] = offset; return offset;
    };
    for (const auto& section : sections) intern(section.name);
    auto& symbols = sections[sections.size() - 3].bytes;
    for (const auto& symbol : object.symbols) {
        put(symbols, intern(symbol.name)); put(symbols, symbol.section); put(symbols, symbol.value); put(symbols, symbol.info, 1);
    }
    auto& relocs = sections.back().bytes;
    for (const auto& reloc : object.relocations) {
        put(relocs, reloc.section); put(relocs, reloc.symbol); put(relocs, reloc.offset);
        put(relocs, reloc.type, 1); put(relocs, uint32_t(reloc.addend));
    }
    uint64_t end = ObjectHeaderSize + uint64_t(sections.size()) * SectionSize;
    std::vector<uint32_t> offsets;
    for (const auto& section : sections) {
        if (section.type == Nobits) offsets.push_back(0);
        else { end = align(end, section.alignment); offsets.push_back(checked(end)); end += section.bytes.size(); }
    }
    Bytes result{'T','K','Y','O'}; put(result, ObjectVersion, 2); put(result, ObjectHeaderSize, 2);
    put(result, checked(end)); put(result, ObjectHeaderSize); put(result, checked(sections.size())); put(result, 0);
    put(result, object.entrySymbol);
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto& section = sections[i];
        put(result, names.at(section.name)); put(result, offsets[i]); put(result, checked(section.bytes.size()));
        put(result, section.memorySize); put(result, section.alignment);
        put(result, section.type, 1); put(result, section.flags, 1); put(result, 0, 2);
    }
    for (size_t i = 0; i < sections.size(); ++i) if (sections[i].type != Nobits) {
        result.resize(offsets[i], 0); result.insert(result.end(), sections[i].bytes.begin(), sections[i].bytes.end());
    }
    return result;
}
inline ObjectFile decodeObject(const Bytes& bytes, const std::string& path = "<object>") {
    require(bytes.size() >= LegacyObjectHeaderSize, "truncated object header");
    require(get(bytes, 0) == 0x544b594f, "not a TKYO object");
    const auto version = get(bytes, 4, 2), headerSize = get(bytes, 6, 2);
    require((version == 1 && headerSize == LegacyObjectHeaderSize) ||
            (version == ObjectVersion && headerSize == ObjectHeaderSize), "unsupported object version/header size");
    require(bytes.size() >= headerSize, "truncated object header");
    require(get(bytes, 8) == bytes.size() && get(bytes, 20) == 0, "invalid object file size or flags");
    const uint32_t directory = get(bytes, 12), count = get(bytes, 16);
    require(directory >= headerSize && uint64_t(directory) + uint64_t(count) * SectionSize <= bytes.size(), "invalid section directory range");
    struct Range { uint64_t begin, end; };
    std::vector<Range> ranges{{0, headerSize}, {directory, uint64_t(directory) + uint64_t(count) * SectionSize}};
    std::vector<uint32_t> nameOffsets;
    ObjectFile result; result.path = path;
    result.version = uint16_t(version);
    if (version == ObjectVersion) result.entrySymbol = get(bytes, 24);
    int stringIndex = -1, symbolIndex = -1, relocationIndex = -1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t p = uint64_t(directory) + uint64_t(i) * SectionSize;
        const uint32_t offset = get(bytes, p + 4), size = get(bytes, p + 8);
        Section section; section.memorySize = get(bytes, p + 12); section.alignment = get(bytes, p + 16);
        section.type = uint8_t(get(bytes, p + 20, 1)); section.flags = uint8_t(get(bytes, p + 21, 1));
        require(section.type >= Progbits && section.type <= Reloc && !(section.flags & ~7) && !get(bytes, p + 22, 2), "invalid section type/flags/reserved field");
        require(powerOfTwo(section.alignment), "invalid section alignment");
        if (section.type == Nobits) require(!size && !offset && (section.flags & Alloc), "invalid NOBITS section");
        else {
            require(uint64_t(offset) + size <= bytes.size(), "section payload exceeds file");
            require(offset % section.alignment == 0, "misaligned section payload");
            if (size) ranges.push_back({offset, uint64_t(offset) + size});
            section.bytes.assign(bytes.begin() + offset, bytes.begin() + offset + size);
        }
        if (section.flags & Alloc) require(section.type <= Nobits && section.memorySize >= size, "invalid allocated section size/type");
        else require(section.memorySize == 0 && section.type != Nobits, "nonallocated section has runtime storage");
        auto unique = [&](int& index) { require(index < 0, "duplicate metadata section type"); index = int(i); };
        if (section.type == Strtab) unique(stringIndex);
        if (section.type == Symtab) unique(symbolIndex);
        if (section.type == Reloc) unique(relocationIndex);
        nameOffsets.push_back(get(bytes, p)); result.sections.push_back(std::move(section));
    }
    std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.begin < b.begin; });
    for (size_t i = 1; i < ranges.size(); ++i) require(ranges[i].begin >= ranges[i-1].end, "overlapping object ranges");
    require(stringIndex >= 0, "missing string table");
    const auto& strings = result.sections[size_t(stringIndex)].bytes;
    require(!strings.empty() && strings[0] == 0 && validUtf8(strings, 0, strings.size()), "invalid UTF-8 string table");
    auto string = [&](uint32_t offset) {
        require(offset < strings.size(), "name offset exceeds string table");
        auto end = std::find(strings.begin() + offset, strings.end(), 0);
        require(end != strings.end() && validUtf8(strings, offset, size_t(end - strings.begin())), "unterminated/invalid UTF-8 name");
        return std::string(strings.begin() + offset, end);
    };
    std::set<std::string> sectionNames;
    for (size_t i = 0; i < result.sections.size(); ++i) {
        result.sections[i].name = string(nameOffsets[i]);
        require(!result.sections[i].name.empty() && sectionNames.insert(result.sections[i].name).second, "empty or duplicate section name");
    }
    if (symbolIndex >= 0) {
        const auto& table = result.sections[size_t(symbolIndex)].bytes;
        require(table.size() % SymbolSize == 0, "truncated symbol table record");
        std::set<std::string> names;
        for (size_t p = 0; p < table.size(); p += SymbolSize) {
            Symbol symbol{string(get(table,p)),get(table,p+4),get(table,p+8),uint8_t(get(table,p+12,1))};
            require((symbol.info & 15) <= SectionSymbol && (symbol.info >> 4) <= 1, "unsupported symbol kind/binding");
            require(!symbol.name.empty() && names.insert(symbol.name).second, "empty or duplicate symbol name");
            if (symbol.section == Undefined) require(symbol.info & Global && symbol.value == 0, "invalid undefined symbol");
            else if (symbol.section != Absolute) {
                require(symbol.section < result.sections.size(), "invalid symbol section index");
                const auto& section = result.sections[symbol.section];
                require((section.flags & Alloc) && symbol.value <= section.memorySize, "symbol exceeds allocated section");
            }
            result.symbols.push_back(std::move(symbol));
        }
    }
    validateObjectEntry(result);
    if (relocationIndex >= 0) {
        const auto& table = result.sections[size_t(relocationIndex)].bytes;
        require(table.size() % RelocationSize == 0, "truncated relocation record");
        std::map<uint32_t, std::vector<uint32_t>> patches;
        for (size_t p = 0; p < table.size(); p += RelocationSize) {
            const auto bits = get(table, p+13);
            const auto addend = bits <= INT32_MAX ? int32_t(bits) : int32_t(int64_t(bits) - 0x100000000ll);
            Relocation r{get(table,p),get(table,p+4),get(table,p+8),uint8_t(get(table,p+12,1)),addend};
            require((r.type == Abs32 || r.type == SegOff32) && r.symbol < result.symbols.size() && r.section < result.sections.size(), "invalid relocation type or index");
            const auto& section = result.sections[r.section];
            require(section.type == Progbits && (section.flags & Alloc) && uint64_t(r.offset)+4 <= section.bytes.size(), "relocation patch exceeds stored program bytes");
            patches[r.section].push_back(r.offset); result.relocations.push_back(r);
        }
        for (auto& pair : patches) {
            auto& offsets = pair.second; std::sort(offsets.begin(), offsets.end());
            for (size_t i = 1; i < offsets.size(); ++i) require(uint64_t(offsets[i-1])+4 <= offsets[i], "overlapping relocation fields");
        }
    }
    return result;
}
} // namespace tkyo
#endif
