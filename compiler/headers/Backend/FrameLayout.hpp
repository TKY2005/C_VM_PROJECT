#ifndef TKYC_FRAME_LAYOUT_HPP
#define TKYC_FRAME_LAYOUT_HPP

#include<IR/IR.hpp>
#include<map>
#include<set>

namespace tky {
class CompilerContext;

enum class ArgumentExtension { None, Sign, Zero, Boolean, FloatBits, AggregateCopy };
enum class FrameSlotKind { ParameterCopy, Parameter, Local, Temporary, ReturnBuffer, Materialized, PhiScratch };
enum class ReturnKind { Void, Register, Indirect };

struct FrameSlot {
    std::string name;
    Type type;
    FrameSlotKind kind = FrameSlotKind::Local;
    int32_t offset = 0; // Lowest address of the payload, relative to bp.
    uint32_t size = 0, allocationSize = 0;
    Token location;
};
struct FrameArgument {
    std::string name; // Incoming SSA parameter name, or outgoing SSA value/literal.
    Type type;
    uint32_t valueSize = 0, slotSize = 0;
    int32_t offset = 0, valueOffset = 0;
    ArgumentExtension extension = ArgumentExtension::None;
    std::string localCopy;
};
struct FrameReturn {
    ReturnKind kind = ReturnKind::Void;
    Type type;
    uint32_t size = 0;
    ArgumentExtension extension = ArgumentExtension::None;
    std::string registerName;
    std::optional<int32_t> bufferPointerOffset; // Incoming hidden pointer, bp-relative.
};
struct FrameSavedRegister { std::string name; int32_t offset = 0; };
struct FrameCall {
    size_t blockIndex = 0, instructionIndex = 0;
    std::string callee;
    bool raw = false;
    std::vector<FrameArgument> arguments; // Source order; offsets are relative to sp before call.
    uint32_t cleanupBytes = 0;
    FrameReturn result;
    std::string resultBuffer; // Caller-owned frame slot for an aggregate result.
    std::optional<uint32_t> resultPointerOffset; // Hidden first argument, relative to outgoing sp.
};
struct FrameLayout {
    static constexpr uint32_t alignment = 4;
    static constexpr uint32_t bulkRegisterBytes = 44, bulkSaveBytes = 48;
    static constexpr int32_t bulkEAX = -4, bulkCS = -36, bulkDS = -40, bulkSS = -44, bulkSP = -48;
    static constexpr int32_t savedBPOffset = 0, returnAddressOffset = 4, firstArgumentOffset = 8;
    std::string functionName, epilogueLabel;
    std::vector<FrameArgument> parameters;
    FrameReturn result;
    std::vector<FrameSavedRegister> savedRegisters;
    std::vector<FrameSlot> slots;
    std::map<std::string, size_t> slotIndices;
    std::map<std::string, std::string> materializedObjects;
    std::optional<std::string> phiScratch;
    std::vector<FrameCall> calls;
    uint32_t incomingArgumentBytes = 0;
    uint32_t savedRegisterBytes = 0;
    bool bulkRegisterSave = false; // pshall plus a saved SP below its eleven slots.
    bool compactBulkSave = false; // Balanced, segment-preserving compiler-only leaf.
    uint32_t allocationBytes = 0; // Prologue subtraction after pushing saved registers.
    uint32_t frameBytes = 0; // Total bytes below bp, including saved registers.
    uint32_t maxOutgoingArgumentBytes = 0; // Dynamic call area, not included in frameBytes.
    FunctionMode mode = FunctionMode::Normal;
    const FrameSlot* findSlot(const std::string& name) const;
    void print(std::ostream& output) const;
};
struct FrameLayoutOptions {
    // Conservative until instruction lowering supplies each function's clobber set.
    // eax is always caller-clobbered; bp is always saved separately.
    std::vector<std::string> defaultWorkingRegisters {"eax", "ebx", "ecx", "edx", "eex", "efx", "si", "di"};
    std::map<std::string, std::vector<std::string>> usedWorkingRegisters;
    // Bind parameter objects to their incoming positive-offset payloads. The IR's
    // initial parameter-copy stores are consumed by assembly planning in this mode.
    bool bindIncomingParameters = false;
    bool useBulkRegisterSaves = false;
    bool compactSafeBulkFrames = false;
    // An entry limits ordinary SSA temporary slots to values referenced by the
    // instruction plan. Locals, parameter bindings and aggregate backing objects
    // retain their own storage; no lifetime-based sharing occurs.
    std::map<std::string, std::set<std::string>> materializedValues;
};
class FrameLayoutPass {
    public:
    // Rebuilds context.frames atomically; no partial frame maps survive errors.
    bool run(CompilerContext& context, const FrameLayoutOptions& options = {}) const;
};
const char* argumentExtensionName(ArgumentExtension extension);
const char* frameSlotKindName(FrameSlotKind kind);
}
#endif
