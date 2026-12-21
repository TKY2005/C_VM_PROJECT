#include<Disassembler.hpp>

#include<ISA_encoding_info.h>
#include "../../shared/TkyFormat.hpp"

#include<algorithm>
#include<array>
#include<cctype>
#include<cstdint>
#include<fstream>
#include<iomanip>
#include<iostream>
#include<iterator>
#include<limits>
#include<map>
#include<optional>
#include<queue>
#include<set>
#include<sstream>
#include<string>
#include<utility>
#include<vector>

namespace {
struct DecodedField {
    size_t offset = 0, operand = 0;
    uint32_t value = 0;
    unsigned width = 4, accessWidth = 0;
    bool memory = false, address = false;
    std::string registers, memorySize;
};
struct DecodedInstruction {
    size_t offset = 0;
    size_t length = 0;
    uint8_t opcode = 0;
    std::string mnemonic;
    std::string operands;
    std::vector<uint8_t> bytes;
    bool hasTarget = false;
    uint32_t target = 0;
    std::vector<std::string> operandTexts;
    std::vector<DecodedField> fields;
};

struct DecodedOperand {
    uint8_t type = UNKNOWN;
    uint8_t registerCode = REG_UNSELECTED;
    uint32_t value = 0;
    bool isMemory = false;
};

const std::array<std::string, 256>& instructionNames()
{
    static const std::array<std::string, 256> names = [] {
        std::array<std::string, 256> result{};
#define X(mnemonic, opcode, funcname) result[opcode] = #mnemonic;
        INSTRUCTION_LIST(X)
#undef X
        for (std::string& name : result) {
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
        }
        result[INS_SET] = "mov";
        return result;
    }();
    return names;
}

bool readValue(
    const std::vector<uint8_t>& bytes,
    size_t& cursor,
    size_t size,
    uint32_t& value
)
{
    if (size > bytes.size() - std::min(cursor, bytes.size())) return false;
    value = 0;
    for (size_t i = 0; i < size; ++i) {
        value = (value << 8) | bytes[cursor++];
    }
    return true;
}

std::string hexValue(uint32_t value)
{
    std::ostringstream result;
    result << "0x" << std::uppercase << std::hex << value;
    return result.str();
}

std::string hexDataValue(uint32_t value, size_t width)
{
    std::ostringstream result;
    result << "0x" << std::uppercase << std::hex << std::setw(width * 2)
           << std::setfill('0') << value;
    return result.str();
}

std::string registerName(uint8_t type, uint8_t code)
{
    static const char* const names32[] = {
        "eax", "ebx", "ecx", "edx", "eex", "efx", "si", "di",
        "bp", "sp", "ss", "ds", "cs"
    };
    static const char* const names16[] = {
        "ax", "bx", "cx", "dx", "ex", "fx", "si", "di",
        "bp", "sp", "ss", "ds", "cs"
    };
    static const char* const names8[] = {
        "al", "bl", "cl", "dl", "el", "fl"
    };

    if (type == REG8) {
        const uint8_t index = code & 0x07;
        if (index >= sizeof(names8) / sizeof(names8[0])) return "?";
        std::string result = names8[index];
        if ((code & 0x08) != 0) result[1] = 'h';
        return result;
    }
    if (code >= sizeof(names32) / sizeof(names32[0])) return "?";
    if (type == REG16) return names16[code];
    if (type == REG32) return names32[code];
    return "?";
}

std::string operandName(const DecodedOperand& operand)
{
    if (operand.type == UNKNOWN) return hexValue(operand.value);
    if (operand.type == NUMBER) return hexValue(operand.value);
    if (operand.type == REG8 || operand.type == REG16 || operand.type == REG32) {
        return registerName(operand.type, operand.registerCode);
    }
    if (operand.isMemory) return hexValue(operand.value);
    return "?";
}

bool isRegisterType(uint8_t type)
{
    return type <= REG32;
}

bool isMemoryType(uint8_t type)
{
    return type >= MEM8 && type <= MEM32;
}

bool isValueType(uint8_t type)
{
    return type == NUMBER || type == UNKNOWN;
}

bool isSingleOperand(uint8_t opcode)
{
    return opcode == INS_OUT || opcode == INS_SQRT || opcode == INS_CTI || opcode == INS_CTF ||
        opcode == INS_INC || opcode == INS_DEC || opcode == INS_LEN ||
        opcode == INS_STR || opcode == INS_INPS || opcode == INS_PUSH ||
        opcode == INS_POP || opcode == INS_LOOP ||
        (opcode >= INS_CALL && opcode <= INS_CALB) ||
        (opcode >= INS_JMP && opcode <= INS_JB) ||
        opcode == INS_NOT || opcode == INS_LOOP || opcode == INS_INT ||
        opcode == INS_OUTC || (opcode >= INS_JC && opcode <= INS_JNO) ||
        (opcode >= INS_CALC && opcode <= INS_CALNO) ||
        (opcode >= INS_JA && opcode <= INS_JBE) ||
        (opcode >= INS_CALA && opcode <= INS_CALBE) ||
        (opcode >= INS_JP && opcode <= INS_CALNP) ||
        opcode == INS_LIVT || opcode == INS_EXCEP || opcode == INS_GETF || opcode == INS_PCREQ;
}

bool isOperandless(uint8_t opcode)
{
    return opcode == INS_NOP || opcode == INS_RET || opcode == INS_END ||
        opcode == INS_EXT || opcode == INS_OUTS || opcode == INS_OUTSW ||
        opcode == INS_LENW || opcode == INS_IRET || opcode == INS_HLT ||
        opcode == INS_DBG || opcode == INS_CLRF || (opcode >= INS_CLC && opcode <= INS_SLI)
        || opcode == INS_CLP || opcode == INS_SLP || opcode == INS_PSHALL || opcode == INS_POPALL
        || opcode == INS_SMODE || opcode == INS_AMODE;
}

bool isUnconditionalTerminator(uint8_t opcode)
{
    return opcode == INS_JMP || opcode == INS_RET || opcode == INS_END ||
        opcode == INS_EXT || opcode == INS_IRET;
}

size_t loopBodyPenalty(
    const std::map<size_t, DecodedInstruction>& instructions,
    size_t targetOffset,
    size_t loopOffset
)
{
    size_t cursor = targetOffset;
    size_t instructionCount = 0;
    while (cursor < loopOffset && instructionCount < 64) {
        const auto instruction = instructions.find(cursor);
        if (instruction == instructions.end()) return 64;
        cursor += instruction->second.length;
        ++instructionCount;
    }
    if (cursor != loopOffset) return 64;
    return instructionCount > 3 ? instructionCount - 3 : 3 - instructionCount;
}

bool hasControlTarget(uint8_t opcode)
{
    return (opcode >= INS_CALL && opcode <= INS_CALB) ||
        (opcode >= INS_JMP && opcode <= INS_JB) ||
        opcode == INS_LOOP ||
        (opcode >= INS_JC && opcode <= INS_JNO) ||
        (opcode >= INS_CALC && opcode <= INS_CALNO) ||
        (opcode >= INS_JA && opcode <= INS_JBE) ||
        (opcode >= INS_CALA && opcode <= INS_CALBE) ||
        (opcode >= INS_JP && opcode <= INS_CALNP);
}

bool isCall(uint8_t opcode)
{
    return (opcode>=INS_CALL&&opcode<=INS_CALB)||(opcode>=INS_CALC&&opcode<=INS_CALNO)||
        (opcode>=INS_CALA&&opcode<=INS_CALBE)||opcode==INS_CALP||opcode==INS_CALNP;
}

bool decodeInstruction(
    const std::vector<uint8_t>& bytes,
    size_t offset,
    DecodedInstruction& decoded
)
{
    if (offset >= bytes.size() || instructionNames()[bytes[offset]].empty()) return false;

    const uint8_t opcode = bytes[offset];
    size_t cursor = offset + 1;
    decoded.offset = offset;
    decoded.opcode = opcode;
    decoded.mnemonic = instructionNames()[opcode];
    if (isOperandless(opcode)) {
        decoded.length = 1;
        decoded.bytes.assign(bytes.begin() + offset, bytes.begin() + cursor);
        return true;
    }

    if (cursor >= bytes.size()) return false;
    const uint8_t operandTypes = bytes[cursor++];
    const uint8_t sourceType = static_cast<uint8_t>(operandTypes >> 5);
    const uint8_t destinationType = static_cast<uint8_t>((operandTypes >> 2) & 0x07);
    const uint8_t memoryMode = operandTypes & 0x03;
    const bool singleOperand = isSingleOperand(opcode);
    const bool hasSource = sourceType != UNKNOWN ||
        (!singleOperand && destinationType != UNKNOWN && sourceType == UNKNOWN);
    const bool hasDestination = destinationType != UNKNOWN ||
        (singleOperand && destinationType == UNKNOWN);
    const bool hasSourceRegister = isRegisterType(sourceType);
    const bool hasDestinationRegister = isRegisterType(destinationType);
    const bool hasSourceMemory = isMemoryType(sourceType);
    const bool hasDestinationMemory = isMemoryType(destinationType);
    const bool hasMemory = hasSourceMemory || hasDestinationMemory;

    if ((!hasSource && !hasDestination) ||
        (hasSource && !hasSourceRegister && !hasSourceMemory && !isValueType(sourceType)) ||
        (hasDestination && !hasDestinationRegister && !hasDestinationMemory &&
         !isValueType(destinationType)) ||
        (hasSourceMemory && hasDestinationMemory) ||
        (!hasMemory && memoryMode != NOMEM) ||
        (hasMemory && memoryMode == NOMEM)) {
        return false;
    }
    if (singleOperand && hasSource) return false;

    uint8_t registerSelection = REGSELECT_DEFAULT;
    if (hasSourceRegister || hasDestinationRegister) {
        if (cursor >= bytes.size()) return false;
        registerSelection = bytes[cursor++];
    }
    uint8_t displacementInfo = DISP_DEFAULT;
    if (hasMemory) {
        if (cursor >= bytes.size()) return false;
        displacementInfo = bytes[cursor++];
    }

    DecodedOperand destination;
    destination.type = destinationType;
    destination.isMemory = hasDestinationMemory;
    if (hasDestinationRegister) destination.registerCode = registerSelection & 0x0f;
    DecodedOperand source;
    source.type = sourceType;
    source.isMemory = hasSourceMemory;
    if (hasSourceRegister) source.registerCode = (registerSelection >> 4) & 0x0f;

    if (hasMemory) {
        const uint8_t baseCode = displacementInfo & 0x07;
        const uint8_t indexCode = (displacementInfo >> 3) & 0x07;
        const bool displacementEnabled = (displacementInfo & 0x40) != 0;
        const bool registersEnabled = (displacementInfo & 0x80) != 0;
        std::string address;
        static const char* const bases[] = {"sp", "bp", "si", "di", "cs", "ss", "ds"};
        static const char* const indexes[] = {"eax", "ebx", "ecx", "edx", "eex", "efx"};
        if (registersEnabled) {
            if (baseCode < sizeof(bases) / sizeof(bases[0])) address = bases[baseCode];
            if (indexCode < sizeof(indexes) / sizeof(indexes[0])) {
                if (!address.empty()) address += " + ";
                address += indexes[indexCode];
                if (memoryMode != X1SCALE) {
                    address += " * " + std::to_string(memoryMode == X2SCALE ? 2 : 4);
                }
            }
        }

        const auto registers = address;
        const auto fieldOffset = cursor;
        uint32_t displacement = 0;
        if (displacementEnabled && !readValue(bytes, cursor, 4, displacement)) return false;
        if (displacementEnabled) {
            const int32_t signedDisplacement = static_cast<int32_t>(displacement);
            if (address.empty()) address = hexValue(displacement);
            else if (signedDisplacement > 0) address += " + " + hexValue(displacement);
            else if (signedDisplacement < 0 &&
                     -static_cast<int64_t>(signedDisplacement) <= 0x100000) {
                const uint32_t magnitude = static_cast<uint32_t>(-static_cast<int64_t>(signedDisplacement));
                address += " - " + hexValue(magnitude);
            }
            else if (signedDisplacement < 0) {
                address += " + " + hexValue(displacement);
            }
        }
        if (address.empty()) address = "0x0";

        const uint8_t memoryType = hasDestinationMemory ? destination.type : source.type;
        const char* sizeName = memoryType == MEM8 ? "byte" :
            memoryType == MEM16 ? "word" : "dword";
        const std::string rendered = std::string(sizeName) + "[" + address + "]";
        decoded.operands = rendered;
        if(displacementEnabled) decoded.fields.push_back({fieldOffset,hasDestinationMemory?0u:1u,
            displacement,4,memoryType==MEM8?1u:memoryType==MEM16?2u:4u,true,true,registers,sizeName});
    }

    if (destinationType == NUMBER || sourceType == NUMBER) {
        size_t immediateSize = 4;
        if (hasSource && hasDestination) {
            const uint8_t inheritedType = destinationType;
            if (inheritedType == REG8 || inheritedType == MEM8) immediateSize = 1;
            else if (inheritedType == REG16 || inheritedType == MEM16) immediateSize = 2;
        }
        const auto fieldOffset = cursor;
        uint32_t immediate = 0;
        if (!readValue(bytes, cursor, immediateSize, immediate)) return false;
        (destinationType == NUMBER ? destination : source).value = immediate;
        decoded.fields.push_back({fieldOffset,destinationType==NUMBER?0u:1u,immediate,unsigned(immediateSize),0,
            false,opcode==INS_LA || (singleOperand&&hasControlTarget(opcode)),{}, {}});
        if(singleOperand&&hasControlTarget(opcode)){decoded.hasTarget=true;decoded.target=immediate;}
    }
    const bool hasSymbol = (singleOperand && destinationType == UNKNOWN) ||
        (!singleOperand && destinationType != UNKNOWN && sourceType == UNKNOWN);
    if (hasSymbol) {
        const auto fieldOffset = cursor;
        uint32_t symbol = 0;
        if (!readValue(bytes, cursor, 4, symbol)) return false;
        (singleOperand ? destination : source).value = symbol;
        decoded.hasTarget = hasControlTarget(opcode);
        decoded.target = symbol;
        decoded.fields.push_back({fieldOffset,singleOperand?0u:1u,symbol,4,
            opcode==INS_LA||hasControlTarget(opcode)?0u:4u,false,true,{}, {}});
    }

    std::vector<std::string> operands;
    if (hasDestination) {
        operands.push_back(destination.isMemory ? decoded.operands : operandName(destination));
    }
    if (hasSource) operands.push_back(operandName(source));
    if (hasSourceMemory) {
        operands.back() = decoded.operands;
    }
    decoded.operandTexts = operands;
    decoded.operands.clear();
    for (size_t i = 0; i < operands.size(); ++i) {
        if (i != 0) decoded.operands += ", ";
        decoded.operands += operands[i];
    }

    decoded.length = cursor - offset;
    decoded.bytes.assign(bytes.begin() + offset, bytes.begin() + cursor);
    return true;
}

bool isStringByte(uint8_t byte)
{
    return byte >= 0x20 && byte <= 0x7e;
}

void decodeReachable(
    const std::vector<uint8_t>& bytes,
    uint32_t imageBase,
    std::map<size_t, DecodedInstruction>& instructions,
    std::vector<bool>& codeBytes,
    std::vector<uint32_t>& discoveredTargets,
    const std::vector<uint32_t>& entryTargets = {}
)
{
    std::queue<size_t> pending;
    if (!bytes.empty()) pending.push(0);
    for (uint32_t target : entryTargets) {
        if (target >= imageBase &&
            static_cast<uint64_t>(target) - imageBase < bytes.size()) {
            pending.push(static_cast<size_t>(target - imageBase));
        }
    }

    while (!pending.empty()) {
        size_t offset = pending.front();
        pending.pop();
        while (offset < bytes.size() && instructions.find(offset) == instructions.end()) {
            if (codeBytes[offset]) break;

            DecodedInstruction decoded;
            if (!decodeInstruction(bytes, offset, decoded)) break;
            instructions.emplace(offset, decoded);
            for (size_t i = offset; i < offset + decoded.length; ++i) codeBytes[i] = true;

            if (decoded.hasTarget) {
                discoveredTargets.push_back(decoded.target);
                if (decoded.target >= imageBase &&
                    static_cast<uint64_t>(decoded.target) - imageBase < bytes.size()) {
                    pending.push(static_cast<size_t>(decoded.target - imageBase));
                }
            }
            if (isUnconditionalTerminator(bytes[offset])) break;
            offset += decoded.length;
        }
    }
}

std::vector<size_t> linearInstructionScores(
    const std::vector<uint8_t>& bytes,
    std::vector<bool>& stringBytes
)
{
    std::vector<size_t> scores(bytes.size(), 0);
    stringBytes.assign(bytes.size(), false);
    for (size_t offset = 0; offset < bytes.size();) {
        size_t end = offset;
        while (end < bytes.size() && isStringByte(bytes[end])) ++end;
        if (end - offset >= 4) {
            std::fill(stringBytes.begin() + offset, stringBytes.begin() + end, true);
            size_t terminatorEnd = end;
            while (terminatorEnd < bytes.size() && terminatorEnd - end < 2 &&
                   (bytes[terminatorEnd] == 0 || bytes[terminatorEnd] == '\n' ||
                    bytes[terminatorEnd] == '\r')) {
                stringBytes[terminatorEnd++] = true;
            }
        }
        offset = end == offset ? offset + 1 : end;
    }

    for (size_t offset = bytes.size(); offset > 0; --offset) {
        const size_t current = offset - 1;
        if (stringBytes[current]) continue;
        DecodedInstruction decoded;
        if (!decodeInstruction(bytes, current, decoded)) continue;
        scores[current] = decoded.length;
        if (!isUnconditionalTerminator(bytes[current])) {
            const size_t next = current + decoded.length;
            if (next < bytes.size() && !stringBytes[next]) {
                scores[current] += std::min<size_t>(scores[next], 2048 - decoded.length);
            }
        }
    }
    return scores;
}

size_t printableStringEnd(const std::vector<uint8_t>& bytes, size_t offset)
{
    size_t end = offset;
    while (end < bytes.size() && isStringByte(bytes[end])) ++end;
    return end - offset >= 4 ? end : offset;
}

std::vector<size_t> promoteLinearIslands(
    const std::vector<uint8_t>& bytes,
    std::map<size_t, DecodedInstruction>& instructions,
    std::vector<bool>& codeBytes
)
{
    std::vector<size_t> islandStarts;
    std::vector<bool> stringBytes;
    linearInstructionScores(bytes, stringBytes);
    size_t offset = 0;
    while (offset < bytes.size()) {
        if (codeBytes[offset] || stringBytes[offset]) {
            ++offset;
            continue;
        }
        const size_t stringEnd = printableStringEnd(bytes, offset);
        if (stringEnd != offset) {
            offset = stringEnd;
            continue;
        }

        std::vector<DecodedInstruction> candidate;
        size_t cursor = offset;
        size_t candidateBytes = 0;
        while (cursor < bytes.size() && !codeBytes[cursor] && !stringBytes[cursor] &&
               printableStringEnd(bytes, cursor) == cursor) {
            DecodedInstruction decoded;
            if (!decodeInstruction(bytes, cursor, decoded)) break;
            candidateBytes += decoded.length;
            candidate.push_back(std::move(decoded));
            cursor += candidate.back().length;
            if (isUnconditionalTerminator(bytes[cursor - candidate.back().length])) break;
        }

        const bool trailingReturn = candidate.size() == 1 &&
            candidate.front().mnemonic == "ret" && offset > 0 && codeBytes[offset - 1];
        if ((candidate.size() >= 2 && candidateBytes >= 6) || trailingReturn) {
            islandStarts.push_back(offset);
            for (const DecodedInstruction& decoded : candidate) {
                instructions.emplace(decoded.offset, decoded);
                for (size_t i = decoded.offset; i < decoded.offset + decoded.length; ++i) {
                    codeBytes[i] = true;
                }
            }
            offset = cursor;
        }
        else {
            ++offset;
        }
    }
    return islandStarts;
}

struct ListingRow {
    size_t offset = 0;
    std::string text;
    std::vector<uint8_t> bytes;
    bool instruction = false;
};
struct ListingSection {
    std::string name;
    uint32_t fileOffset = 0;
    std::vector<uint8_t> bytes;
    uint32_t memorySize = 0;
    std::optional<uint32_t> address;
    bool executable = false, stringTable = false;
    int addressSpace = -1; // -1 absolute/object, 0 CS, 1 DS
    std::map<size_t,std::vector<std::string>> labels;
    std::set<std::string> rootLabels;
    std::map<size_t,unsigned> widths;
    std::map<size_t,std::string> references;
    std::vector<std::pair<size_t,size_t>> dataRanges;
    std::map<size_t,DecodedInstruction> instructions;
    std::vector<ListingRow> rows;
};

std::string displayName(const std::string& name)
{
    std::string result;
    for(unsigned char c:name) {
        if(c<32 || c==127) result += "\\x"+hexDataValue(c,1).substr(2);
        else result += char(c);
    }
    return result;
}

std::string stringText(const std::vector<uint8_t>& bytes,size_t begin,size_t end)
{
    std::string result="\"";
    for(size_t i=begin;i<end;++i) {
        const char c=char(bytes[i]);
        if(c=='"'||c=='\\') {result+='\\';result+=c;}
        else if(c=='\n') result+="\\n";
        else if(c=='\r') result+="\\r";
        else if(c=='\t') result+="\\t";
        else result+=c;
    }
    return result+'"';
}

// Returns the end of a conservative printable UTF-8 run, excluding its terminator.
size_t stringEnd(const std::vector<uint8_t>& bytes,size_t begin,size_t end,bool names=false)
{
    size_t cursor=begin, characters=0;
    while(cursor<end) {
        auto c=bytes[cursor];
        if((c>=32&&c<=126)||c=='\n'||c=='\r'||c=='\t') {++cursor;++characters;continue;}
        if(c<0xc2 || c>0xf4) break;
        const size_t length=c<0xe0?2:c<0xf0?3:4;
        if(length>end-cursor || !tkyo::validUtf8(bytes,cursor,cursor+length)) break;
        // Exclude C1 control characters, even though their encoding is valid UTF-8.
        if(c==0xc2 && bytes[cursor+1]<0xa0) break;
        cursor+=length;++characters;
    }
    const bool terminated=cursor<end&&bytes[cursor]==0;
    return characters >= 4 || (terminated&&characters >= (names?1u:2u)) ? cursor : begin;
}

void dataRows(ListingSection& section,size_t begin,size_t end)
{
    size_t cursor=begin;
    while(cursor<end) {
        const auto hintAtStart=section.widths.find(cursor);
        auto activeHint=section.widths.upper_bound(cursor);
        unsigned hintedWidth=0;
        if(activeHint!=section.widths.begin()) {
            --activeHint;
            if(activeHint->first>=begin)hintedWidth=activeHint->second;
        }
        auto textEnd=stringEnd(section.bytes,cursor,end,section.stringTable);
        if(section.references.count(cursor)||(hintAtStart!=section.widths.end()&&hintAtStart->second>1)||
           (hintedWidth>1&&textEnd-cursor<4))textEnd=cursor;
        if(textEnd>cursor) {
            size_t chunkEnd=std::min(textEnd,cursor+48);
            // Do not split a multibyte UTF-8 character across rows.
            while(chunkEnd<textEnd&&(section.bytes[chunkEnd]&0xc0)==0x80)--chunkEnd;
            size_t storedEnd=chunkEnd;
            std::string text="defb "+stringText(section.bytes,cursor,chunkEnd);
            if(chunkEnd==textEnd && storedEnd<end&&section.bytes[storedEnd]==0) {text+=", 0x00";++storedEnd;}
            section.rows.push_back({cursor,text,{section.bytes.begin()+cursor,section.bytes.begin()+storedEnd},false});
            cursor=storedEnd;continue;
        }
        unsigned width=1;
        if(hintedWidth) width=hintedWidth;
        else if(!section.stringTable) {
            if(cursor%4==0&&(end-cursor)%4==0) width=4;
            else if(cursor%2==0&&(end-cursor)%2==0) width=2;
        }
        if(width>end-cursor)width=1;
        const size_t rowBegin=cursor;
        const auto directive=width==4?"defdw ":width==2?"defw ":"defb ";
        std::string text=directive;
        unsigned count=0;
        while(cursor+width<=end && count<6) {
            if(count && (section.labels.count(cursor)||section.widths.count(cursor)||
                (!hintedWidth&&stringEnd(section.bytes,cursor,end,section.stringTable)>cursor))) break;
            if(count)text+=", ";
            auto reference=section.references.find(cursor);
            if(width==4&&reference!=section.references.end())text+=reference->second;
            else text+=hexDataValue(tkyo::get(section.bytes,cursor,width),width);
            cursor+=width;++count;
        }
        section.rows.push_back({rowBegin,text,{section.bytes.begin()+rowBegin,section.bytes.begin()+cursor},false});
    }
}

std::string joinedOperands(const std::vector<std::string>& operands)
{
    std::string result;
    for(const auto& operand:operands){if(!result.empty())result+=", ";result+=operand;}
    return result;
}

std::string instructionText(const DecodedInstruction& instruction,const ListingSection& section,
                            const std::vector<ListingSection>& all,bool object)
{
    auto operands=instruction.operandTexts;
    for(const auto& field:instruction.fields) {
        std::string name;
        auto reference=section.references.find(field.offset);
        if(reference!=section.references.end())name=reference->second;
        else if(!object&&field.address&&field.width==4) {
            const int group=field.memory?(field.registers.find("cs")!=std::string::npos?0:1):
                (instruction.hasTarget?0:-1);
            for(const auto& target:all)if((target.addressSpace<0||(group>=0&&target.addressSpace==group))&&target.address&&field.value>=*target.address&&
                uint64_t(field.value)<uint64_t(*target.address)+target.memorySize) {
                name=target.name+"+"+hexDataValue(field.value-*target.address,4);break;
            }
        }
        if(name.empty()||field.operand>=operands.size())continue;
        if(field.memory)operands[field.operand]=field.memorySize+"["+(field.registers.empty()?std::string{}:field.registers+" + ")+name+"]";
        else operands[field.operand]=name;
    }
    const auto text=joinedOperands(operands);
    return instruction.mnemonic+(text.empty()?std::string{}:" "+text);
}

void populateRows(ListingSection& section,const std::vector<ListingSection>& all,bool object,
                  bool suppliedInstructions=false)
{
    if(!suppliedInstructions&&section.executable) {
        size_t offset=0;
        while(offset<section.bytes.size()) {
            size_t boundary=section.bytes.size();bool data=false;
            for(const auto& range:section.dataRanges) {
                if(offset>=range.first&&offset<range.second){boundary=range.second;data=true;break;}
                if(range.first>offset)boundary=std::min(boundary,range.first);
            }
            if(data){offset=boundary;continue;}
            DecodedInstruction decoded;
            if(decodeInstruction(section.bytes,offset,decoded)&&decoded.length<=boundary-offset) {
                section.instructions.emplace(offset,std::move(decoded));offset+=section.instructions.at(offset).length;
            } else ++offset;
        }
    }
    size_t offset=0;
    while(offset<section.bytes.size()) {
        auto instruction=section.instructions.find(offset);
        if(instruction!=section.instructions.end()) {
            const auto& decoded=instruction->second;
            section.rows.push_back({offset,instructionText(decoded,section,all,object),decoded.bytes,true});
            offset+=decoded.length;
        } else {
            size_t end=section.bytes.size();auto next=section.instructions.upper_bound(offset);
            if(next!=section.instructions.end())end=next->first;
            auto label=section.labels.upper_bound(offset);if(label!=section.labels.end())end=std::min(end,label->first);
            dataRows(section,offset,end);offset=end;
        }
    }
    if(section.memorySize>section.bytes.size()) {
        size_t begin=section.bytes.size();
        while(begin<section.memorySize) {
            auto next=section.labels.upper_bound(begin);
            const size_t end=next==section.labels.end()?section.memorySize:std::min<size_t>(next->first,section.memorySize);
            section.rows.push_back({begin,"resb "+hexDataValue(uint32_t(end-begin),4)+" ; zero-initialized, no file bytes",{},false});begin=end;
        }
    }
}

void writeListing(const std::vector<ListingSection>& sections,std::ostream& output)
{
    for(const auto& section:sections) {
        output<<"\nsection "<<displayName(section.name)<<" <"
              <<(section.addressSpace==0?"CS:":section.addressSpace==1?"DS:":"")
              <<hexDataValue(section.address.value_or(section.fileOffset),4)<<">\n";
        size_t instructionWidth=0;
        size_t instructionAddressWidth=0;
        const auto orderedLabels=[&](size_t offset) {
            auto found=section.labels.find(offset);
            if(found==section.labels.end())return std::vector<std::string>{};
            auto labels=found->second;
            if(section.executable)std::stable_partition(labels.begin(),labels.end(),
                [&](const std::string& name){return section.rootLabels.count(name)!=0;});
            return labels;
        };
        const auto instructionAddress=[&](const std::string& name,size_t symbolOffset,size_t offset) {
            return "<"+displayName(name)+" + "+hexDataValue(uint32_t(offset-symbolOffset),4)+">:";
        };
        std::vector<std::pair<std::string,size_t>> rowSymbols;
        std::pair<std::string,size_t> currentSymbol{section.name,0};
        for(const auto& row:section.rows) {
            const auto labels=orderedLabels(row.offset);
            if(!labels.empty())currentSymbol={labels.back(),row.offset};
            rowSymbols.push_back(currentSymbol);
            if(row.instruction) {
                instructionWidth=std::max(instructionWidth,row.text.size());
                instructionAddressWidth=std::max(instructionAddressWidth,
                    instructionAddress(currentSymbol.first,currentSymbol.second,row.offset).size());
            }
        }
        unsigned bodyDepth=1;
        bool haveLabel=false;
        const auto writeLabels=[&](size_t offset) {
            const auto labels=orderedLabels(offset);
            if(labels.empty())return;
            const bool root=!section.executable||!haveLabel||std::any_of(labels.begin(),labels.end(),
                [&](const std::string& name){return section.rootLabels.count(name)!=0;});
            unsigned depth=root?0:1;
            for(const auto& label:labels)output<<std::string(6*depth++,' ')<<"<"<<displayName(label)<<" @ "
                <<hexDataValue(section.address.value_or(section.fileOffset)+uint32_t(offset),4)<<">\n";
            bodyDepth=depth;haveLabel=true;
        };
        for(size_t i=0;i<section.rows.size();++i) {
            const auto& row=section.rows[i];
            writeLabels(row.offset);
            output<<std::string(bodyDepth*6,' ');
            if(row.instruction) {
                const auto address=instructionAddress(rowSymbols[i].first,rowSymbols[i].second,row.offset);
                output<<address<<std::string(instructionAddressWidth-address.size()+6,' ');
            } else output<<displayName(section.name)<<" + "<<hexDataValue(uint32_t(row.offset),4)<<":      ";
            output<<row.text;
            if(row.instruction&&!row.bytes.empty()) {
                output<<std::string(instructionWidth-row.text.size()+3,' ');
                for(size_t i=0;i<row.bytes.size();++i){if(i)output<<' ';output<<hexDataValue(row.bytes[i],1);}
            }
            output<<'\n';
        }
        writeLabels(section.memorySize);
    }
}

std::string symbolExpression(const tkyo::Symbol& symbol,int32_t addend)
{
    auto name=displayName(symbol.name);
    if(addend>0)name+=" + "+hexValue(uint32_t(addend));
    else if(addend<0)name+=" - "+hexValue(uint32_t(-int64_t(addend)));
    return name;
}

std::vector<ListingSection> objectListing(const tkyo::ObjectFile& object,const tkyo::Bytes& file)
{
    std::vector<ListingSection> sections;
    for(const auto& input:object.sections) {
        ListingSection section;section.name=input.name;section.bytes=input.bytes;
        section.fileOffset=tkyo::get(file,uint64_t(tkyo::get(file,12))+uint64_t(sections.size())*tkyo::SectionSize+4);
        section.memorySize=(input.flags&tkyo::Alloc)?input.memorySize:uint32_t(input.bytes.size());
        section.executable=(input.flags&tkyo::Exec)!=0;section.stringTable=input.type==tkyo::Strtab;
        sections.push_back(std::move(section));
    }
    for(const auto& symbol:object.symbols)if(symbol.section<object.sections.size()&&(symbol.info&15)!=tkyo::SectionSymbol) {
        auto& section=sections[symbol.section];section.labels[symbol.value].push_back(symbol.name);
        if(section.executable&&((symbol.info&15)==tkyo::Function||
            ((symbol.info&tkyo::Global)&&(symbol.info&15)==tkyo::Notype)))section.rootLabels.insert(symbol.name);
    }
    for(size_t i=0;i<sections.size();++i) {
        if(!sections[i].executable)continue;
        for(const auto& symbol:object.symbols)if(symbol.section==i&&(symbol.info&15)==tkyo::Object&&symbol.value<sections[i].bytes.size()) {
            auto next=sections[i].labels.upper_bound(symbol.value);
            const size_t end=next==sections[i].labels.end()?sections[i].bytes.size():std::min<size_t>(next->first,sections[i].bytes.size());
            sections[i].dataRanges.emplace_back(symbol.value,end);
        }
    }
    for(const auto& relocation:object.relocations) {
        const auto& symbol=object.symbols[relocation.symbol];
        sections[relocation.section].references[relocation.offset]=symbolExpression(symbol,relocation.addend);
        sections[relocation.section].widths[relocation.offset]=4;
    }
    // Memory access widths provide stronger hints than data alignment alone.
    for(size_t i=0;i<sections.size();++i)if(sections[i].executable) {
        for(size_t offset=0;offset<sections[i].bytes.size();) {
            DecodedInstruction instruction;
            if(!decodeInstruction(sections[i].bytes,offset,instruction)){++offset;continue;}
            for(const auto& field:instruction.fields) {
                auto reloc=std::find_if(object.relocations.begin(),object.relocations.end(),[&](const tkyo::Relocation& r){return r.section==i&&r.offset==field.offset;});
                if(reloc==object.relocations.end())continue;
                const auto& symbol=object.symbols[reloc->symbol];const int64_t target=int64_t(symbol.value)+reloc->addend;
                if(symbol.section>=sections.size())continue;
                if(isCall(instruction.opcode)&&!field.memory&&reloc->addend==0&&sections[symbol.section].executable)
                    sections[symbol.section].rootLabels.insert(symbol.name);
                if(field.accessWidth&&target>=0&&uint64_t(target)<sections[symbol.section].bytes.size())
                    sections[symbol.section].widths[size_t(target)]=field.accessWidth;
            }
            offset+=instruction.length;
        }
    }
    for(size_t i=0;i<sections.size();++i) {
        auto& section=sections[i];const auto type=object.sections[i].type;
        if(type==tkyo::Symtab) {
            for(size_t n=0;n<object.symbols.size();++n) {
                const auto& symbol=object.symbols[n];
                const auto location=symbol.section==tkyo::Undefined?"UNDEFINED":symbol.section==tkyo::Absolute?"ABSOLUTE":displayName(sections[symbol.section].name);
                static const char* kinds[]={"NOTYPE","FUNCTION","OBJECT","SECTION"};
                const auto text="symbol["+std::to_string(n)+"] "+displayName(symbol.name)+" "+location+" "+hexDataValue(symbol.value,4)+" "+((symbol.info&tkyo::Global)?"GLOBAL ":"LOCAL ")+kinds[symbol.info&15];
                section.rows.push_back({n*tkyo::SymbolSize,text,{section.bytes.begin()+n*tkyo::SymbolSize,section.bytes.begin()+(n+1)*tkyo::SymbolSize},false});
            }
        } else if(type==tkyo::Reloc) {
            for(size_t n=0;n<object.relocations.size();++n) {
                const auto& r=object.relocations[n];
                const auto text=std::string(r.type==tkyo::SegOff32?"SEGOFF32 ":"ABS32 ")+displayName(sections[r.section].name)+"+"+hexDataValue(r.offset,4)+" -> "+symbolExpression(object.symbols[r.symbol],r.addend);
                section.rows.push_back({n*tkyo::RelocationSize,text,{section.bytes.begin()+n*tkyo::RelocationSize,section.bytes.begin()+(n+1)*tkyo::RelocationSize},false});
            }
        } else populateRows(section,sections,true);
    }
    return sections;
}

std::vector<ListingSection> executableListing(const tkyo::ExecutableFile& executable)
{
    std::vector<ListingSection> sections;std::map<std::string,unsigned> counts;
    for(const auto& input:executable.regions) {
        std::string stem=(input.permissions&4)?".code":input.bytes.empty()&&input.memorySize?".bss":(input.permissions&2)?".data":(input.permissions&1)?".rodata":".section";
        const auto count=counts[stem]++;ListingSection section;section.name=stem+(count?"_"+std::to_string(count):std::string{});
        section.bytes=input.bytes;section.memorySize=input.memorySize;section.address=input.address;section.executable=(input.permissions&4)!=0;
        if(executable.segmented)section.addressSpace=section.executable?0:1;
        if(section.executable&&executable.entry>=input.address&&uint64_t(executable.entry)<uint64_t(input.address)+input.bytes.size())section.labels[executable.entry-input.address].push_back("entry");
        sections.push_back(std::move(section));
    }
    for(auto& section:sections)if(section.executable) {
        for(size_t offset=0;offset<section.bytes.size();) {
            DecodedInstruction instruction;
            if(!decodeInstruction(section.bytes,offset,instruction)){++offset;continue;}
            for(const auto& field:instruction.fields)if(field.accessWidth)for(auto& target:sections)
                if((target.addressSpace<0||target.addressSpace==(field.registers.find("cs")!=std::string::npos?0:1))&&field.value>=*target.address&&uint64_t(field.value)<uint64_t(*target.address)+target.bytes.size())target.widths[field.value-*target.address]=field.accessWidth;
            offset+=instruction.length;
        }
    }
    for(auto& section:sections)populateRows(section,sections,false);
    return sections;
}

int writeDisassembly(
    const std::vector<uint8_t>& bytes,
    std::ostream& output,
    const std::optional<uint32_t>& requestedBase
)
{
    std::map<size_t, DecodedInstruction> instructions;
    std::vector<bool> codeBytes(bytes.size(), false);
    std::vector<uint32_t> discoveredTargets;
    uint32_t imageBase = requestedBase.value_or(0);
    decodeReachable(bytes, imageBase, instructions, codeBytes, discoveredTargets);

    const std::map<size_t, DecodedInstruction> seedInstructions = instructions;
    const std::vector<uint32_t> seedTargets = discoveredTargets;
    std::vector<uint32_t> uniqueSeedTargets = seedTargets;
    std::sort(uniqueSeedTargets.begin(), uniqueSeedTargets.end());
    uniqueSeedTargets.erase(
        std::unique(uniqueSeedTargets.begin(), uniqueSeedTargets.end()),
        uniqueSeedTargets.end()
    );
    std::vector<uint32_t> inferredBases;
    std::vector<bool> stringBytes;
    const std::vector<size_t> candidateScores = linearInstructionScores(bytes, stringBytes);
    for (uint32_t target : discoveredTargets) {
        if (requestedBase.has_value()) break;
        if (target < bytes.size() && instructions.find(target) != instructions.end()) continue;
        for (const auto& instruction : seedInstructions) {
            if (instruction.first > target) continue;
            const uint32_t base = target - static_cast<uint32_t>(instruction.first);
            if (base != 0 &&
                std::find(inferredBases.begin(), inferredBases.end(), base) == inferredBases.end()) {
                inferredBases.push_back(base);
            }
        }
        std::vector<std::pair<size_t, uint32_t>> candidates;
        for (size_t candidateOffset = 1; candidateOffset < bytes.size(); ++candidateOffset) {
            if (candidateOffset > target || stringBytes[candidateOffset]) continue;
            DecodedInstruction candidate;
            if (!decodeInstruction(bytes, candidateOffset, candidate)) continue;
            const uint32_t base = target - static_cast<uint32_t>(candidateOffset);
            if (base != 0) {
                candidates.emplace_back(candidateScores[candidateOffset], base);
            }
        }
        std::sort(candidates.begin(), candidates.end(),
            [](const auto& left, const auto& right) {
                return left.first > right.first;
            });
        for (size_t i = 0; i < candidates.size() && i < 16; ++i) {
            if (candidates[i].first != 0 &&
                std::find(inferredBases.begin(), inferredBases.end(), candidates[i].second) ==
                    inferredBases.end()) {
                inferredBases.push_back(candidates[i].second);
            }
        }
    }

    size_t bestScore = static_cast<size_t>(
        std::count(codeBytes.begin(), codeBytes.end(), true)
    );
    size_t bestSeedMatches = 0;
    size_t bestLoopMatches = 0;
    size_t bestLoopPenalty = std::numeric_limits<size_t>::max();
    size_t bestTargetMatches = 0;
    size_t bestTargetEvidence = 0;
    for (uint32_t candidateBase : inferredBases) {
        std::map<size_t, DecodedInstruction> candidateInstructions;
        std::vector<bool> candidateCodeBytes(bytes.size(), false);
        std::vector<uint32_t> candidateTargets;
        decodeReachable(
            bytes, candidateBase, candidateInstructions, candidateCodeBytes, candidateTargets
        );
        const size_t candidateScore = static_cast<size_t>(
            std::count(candidateCodeBytes.begin(), candidateCodeBytes.end(), true)
        );
        size_t seedMatches = 0;
        for (uint32_t target : uniqueSeedTargets) {
            if (target < candidateBase ||
                static_cast<uint64_t>(target) - candidateBase >= bytes.size()) {
                continue;
            }
            const size_t targetOffset = target - candidateBase;
            if (seedInstructions.find(targetOffset) != seedInstructions.end()) {
                ++seedMatches;
            }
        }
        size_t targetMatches = 0;
        size_t targetEvidence = 0;
        size_t loopMatches = 0;
        size_t loopPenalty = 0;
        for (const auto& instruction : candidateInstructions) {
            if (!instruction.second.hasTarget) continue;
            const uint32_t target = instruction.second.target;
            if (target < candidateBase ||
                static_cast<uint64_t>(target) - candidateBase >= bytes.size()) {
                continue;
            }
            const size_t targetOffset = target - candidateBase;
            if (candidateInstructions.find(targetOffset) != candidateInstructions.end() &&
                (instruction.second.opcode != INS_LOOP ||
                 targetOffset < instruction.first)) {
                ++targetMatches;
                targetEvidence += candidateScores[targetOffset];
                if (instruction.second.opcode == INS_LOOP) {
                    ++loopMatches;
                    loopPenalty += loopBodyPenalty(
                        candidateInstructions, targetOffset, instruction.first
                    );
                }
            }
        }
        if (loopMatches == 0 && seedMatches < 2) continue;
        if (seedMatches > bestSeedMatches ||
            (seedMatches == bestSeedMatches && loopMatches > bestLoopMatches) ||
            (seedMatches == bestSeedMatches && loopMatches == bestLoopMatches &&
             loopPenalty < bestLoopPenalty) ||
            (seedMatches == bestSeedMatches && loopMatches == bestLoopMatches &&
             loopPenalty == bestLoopPenalty && targetMatches > bestTargetMatches) ||
            (seedMatches == bestSeedMatches && loopMatches == bestLoopMatches &&
             loopPenalty == bestLoopPenalty && targetMatches == bestTargetMatches &&
             targetEvidence > bestTargetEvidence) ||
            (seedMatches == bestSeedMatches && loopMatches == bestLoopMatches &&
             loopPenalty == bestLoopPenalty && targetMatches == bestTargetMatches &&
             targetEvidence == bestTargetEvidence && candidateScore > bestScore)) {
            bestSeedMatches = seedMatches;
            bestLoopMatches = loopMatches;
            bestLoopPenalty = loopPenalty;
            bestTargetMatches = targetMatches;
            bestTargetEvidence = targetEvidence;
            bestScore = candidateScore;
            imageBase = candidateBase;
            instructions = std::move(candidateInstructions);
            codeBytes = std::move(candidateCodeBytes);
            discoveredTargets = std::move(candidateTargets);
        }
    }

    std::vector<size_t> inferredFunctions =
        promoteLinearIslands(bytes, instructions, codeBytes);
    std::vector<uint32_t> islandTargets;
    for (const auto& instruction : instructions) {
        if (instruction.second.hasTarget) islandTargets.push_back(instruction.second.target);
    }
    decodeReachable(
        bytes, imageBase, instructions, codeBytes, discoveredTargets, islandTargets
    );
    for (const auto& instruction : instructions) {
        if (instruction.second.hasTarget) discoveredTargets.push_back(instruction.second.target);
    }

    std::vector<size_t> functionOffsets{0};
    for (size_t functionOffset : inferredFunctions) {
        if (functionOffset != 0) functionOffsets.push_back(functionOffset);
    }
    std::sort(discoveredTargets.begin(), discoveredTargets.end());
    discoveredTargets.erase(
        std::unique(discoveredTargets.begin(), discoveredTargets.end()),
        discoveredTargets.end()
    );
    for (uint32_t target : discoveredTargets) {
        if (target >= imageBase &&
            static_cast<uint64_t>(target) - imageBase < bytes.size()) {
            const size_t targetOffset = target - imageBase;
            if (instructions.find(targetOffset) != instructions.end()) {
                functionOffsets.push_back(targetOffset);
            }
        }
    }
    std::sort(functionOffsets.begin(), functionOffsets.end());
    functionOffsets.erase(
        std::unique(functionOffsets.begin(), functionOffsets.end()),
        functionOffsets.end()
    );
    std::map<size_t, size_t> functionLabels;
    for (size_t i = 0; i < functionOffsets.size(); ++i) {
        functionLabels.emplace(functionOffsets[i], i);
    }

    ListingSection section;
    section.name=".flat"; section.bytes=bytes; section.memorySize=tkyo::checked(bytes.size());
    section.address=imageBase; section.executable=true; section.instructions=std::move(instructions);
    for(const auto& label:functionLabels) {
        const auto name="func_"+std::to_string(label.second);
        section.labels[label.first].push_back(name);
        if(label.first==0||std::find(inferredFunctions.begin(),inferredFunctions.end(),label.first)!=inferredFunctions.end())
            section.rootLabels.insert(name);
    }
    for(const auto& entry:section.instructions) {
        for(const auto& field:entry.second.fields) {
            if(field.accessWidth&&field.value>=imageBase&&uint64_t(field.value)-imageBase<bytes.size())
                section.widths[field.value-imageBase]=field.accessWidth;
            if(entry.second.hasTarget&&field.address&&field.value>=imageBase) {
                auto target=functionLabels.find(field.value-imageBase);
                if(target!=functionLabels.end())section.references[field.offset]="func_"+std::to_string(target->second);
                if(target!=functionLabels.end()&&isCall(entry.second.opcode))
                    for(const auto& label:section.labels.at(target->first))section.rootLabels.insert(label);
            }
        }
    }
    std::vector<ListingSection> sections; sections.push_back(std::move(section));
    populateRows(sections.front(),sections,false,true);
    writeListing(sections,output);

    return output ? 0 : -1;
}
}

int disassembleBinary(
    const std::string& sourceFile,
    const std::string& destinationFile,
    const std::optional<uint32_t>& imageBase
)
{
    try {
        tkyo::require(!tkyo::sameFile(sourceFile,destinationFile),"input and disassembly output files must differ");
        const auto bytes=tkyo::readFile(sourceFile);
        const auto magic=bytes.size()>=4?tkyo::get(bytes,0):0;
        const bool object=magic==0x544b594f, executable=magic==0x544b5900;
        tkyo::require(!imageBase || (!object&&!executable),"--base is only valid for flat images; structured addresses come from metadata");
        std::ostringstream listing;
        listing<<"Disassembled by TKY assembler V"<<tkyasm::Version<<'\n'
               <<"file type: "<<(object?"TKYO object":executable?"TKY executable":"flat image")<<'\n'
               <<"file version: "<<((object||executable)&&bytes.size()>=8?"V"+std::to_string(tkyo::get(bytes,4,2))+".0":"N/A")<<'\n'
               <<"file size: "<<bytes.size()<<" bytes\n";
        if(object) {
            const auto decoded=tkyo::decodeObject(bytes,sourceFile);
            listing<<"object entry symbol: "<<(decoded.entrySymbol == tkyo::NoEntrySymbol ? "none" : decoded.symbols[decoded.entrySymbol].name)<<'\n';
            writeListing(objectListing(decoded,bytes),listing);
        } else if(executable) {
            const auto decoded=tkyo::decodeExecutable(bytes);
            listing<<"addressing: "<<(decoded.segmented?"segmented (DS = SS)":"absolute")<<'\n';
            listing<<"entry point: "<<(decoded.segmented?"CS:":"")<<hexDataValue(decoded.entry,4)<<'\n';
            writeListing(executableListing(decoded),listing);
        } else if(writeDisassembly(bytes,listing,imageBase)!=0) throw std::runtime_error("failed to disassemble flat image");
        const auto text=listing.str();
        std::ofstream destination(std::filesystem::u8path(destinationFile));
        tkyo::require(bool(destination),"cannot open disassembly output: "+destinationFile);
        destination<<text;
        tkyo::require(bool(destination),"failed to write disassembly output: "+destinationFile);
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<"Disassembly failed: "<<error.what()<<'\n'; return -1;
    }
}
