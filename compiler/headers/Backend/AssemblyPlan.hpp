#ifndef TKYC_ASSEMBLY_PLAN_HPP
#define TKYC_ASSEMBLY_PLAN_HPP

#include<Backend/FrameLayout.hpp>
#include<array>
#include<set>
#include<optional>
#include<map>
#include<stdexcept>

namespace tky {
// Text fragments retain typed frame references until the save set is finalized.
// No assembly text is parsed to discover registers or relocate stack offsets.
class AssemblyText {
    struct Fragment {
        enum class Kind { Literal, Address, Distance, FrameBytes } kind;
        std::string text;
    };
    std::vector<Fragment> fragments;
    public:
    AssemblyText() = default;
    AssemblyText(const char* text) : AssemblyText(std::string(text)) {}
    AssemblyText(const std::string& text) : fragments{{Fragment::Kind::Literal, text}} {}
    static AssemblyText address(const std::string& slot);
    static AssemblyText distance(const std::string& slot);
    static AssemblyText frameBytes();
    std::string render(const FrameLayout& frame) const;
    std::string literal() const;
    std::set<std::string> frameReferences() const;
    // Cost only: substitute fixed-width frame operands without resolving layout.
    // This never supplies clobber information or changes emitted assembly.
    size_t encodedSizeEstimate() const;
    // {encoded bytes, CPU_step decode cycles}; displacement/immediate/symbol
    // fields each incur one extra decoder step in addition to their bytes.
    std::pair<size_t, size_t> encodedCostEstimate() const;
    AssemblyText& operator+=(const AssemblyText& other);
    friend AssemblyText operator+(AssemblyText left, const AssemblyText& right) { return left += right; }
};

enum class ScratchClass { Any, Index, Base };
struct ScratchExhausted : std::runtime_error {
    ScratchExhausted() : std::runtime_error("instruction selection exhausted compatible scratch registers") {}
};
class ScratchRegisters {
    std::array<bool, 8> busy{};
    std::set<std::string> reserved;
    std::set<std::string> writes;
    public:
    static const std::array<std::string, 8> order;
    static std::optional<std::string> lowAlias(const std::string& reg, unsigned bytes);
    static std::optional<std::string> root(const std::string& alias);
    void beginFunction();
    void beginOperation();
    void reserve(const std::string& alias);
    std::string acquire(ScratchClass kind = ScratchClass::Any);
    bool available(const std::string& alias) const;
    void write(const std::string& alias);
    void release(const std::string& alias);
    const std::set<std::string>& modified() const { return writes; }
};
struct AssemblyLine {
    AssemblyText text;
    bool label = false;
    // Full-word copies and explicitly described register-only operations.
    // Unknown operations, memory accesses and control transfers are barriers.
    struct Copy { std::string destination, source; AssemblyText destinationText, sourceText; };
    std::optional<Copy> copy = {};
    bool boundary = true;
    struct Effects {
        std::set<std::string> reads, writes; // Full roots, including partial writes.
        bool writesFlags = false;
    };
    std::optional<Effects> effects = {};
    struct RegisterOperation {
        std::string machine, sourceStorage;
        AssemblyText destination, source;
    };
    std::optional<RegisterOperation> operation = {};
};
struct FunctionAssemblyPlan {
    std::vector<AssemblyLine> body;
    std::vector<std::string> modifiedRegisters;
    std::set<std::string> frameObjects;
    void simplifyCopies(const FrameLayout* physical = nullptr);
    void collectFrameObjects();
};
}
#endif
