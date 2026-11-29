#include<Backend/AssemblyPlan.hpp>
#include<stdexcept>

namespace tky {
AssemblyText AssemblyText::address(const std::string& slot) {
    AssemblyText text; text.fragments.push_back({Fragment::Kind::Address, slot}); return text;
}
AssemblyText AssemblyText::distance(const std::string& slot) {
    AssemblyText text; text.fragments.push_back({Fragment::Kind::Distance, slot}); return text;
}
AssemblyText AssemblyText::frameBytes() {
    AssemblyText text; text.fragments.push_back({Fragment::Kind::FrameBytes, ""}); return text;
}
AssemblyText& AssemblyText::operator+=(const AssemblyText& other) {
    // Copying also makes self-appending well defined.
    auto added = other.fragments;
    fragments.insert(fragments.end(), added.begin(), added.end()); return *this;
}
std::string AssemblyText::render(const FrameLayout& frame) const {
    std::string text;
    for (const auto& fragment : fragments) {
        if (fragment.kind == Fragment::Kind::Literal) { text += fragment.text; continue; }
        if (fragment.kind == Fragment::Kind::FrameBytes) { text += std::to_string(frame.allocationBytes); continue; }
        const auto* slot = frame.findSlot(fragment.text);
        if (!slot) throw std::runtime_error("unresolved assembly frame reference '" + fragment.text + "'");
        int64_t offset = slot->offset;
        if (fragment.kind == Fragment::Kind::Address) text += offset < 0 ? "bp - " : "bp + ";
        text += std::to_string(offset < 0 ? -offset : offset);
    }
    return text;
}
std::string AssemblyText::literal() const {
    std::string text;
    for (const auto& fragment : fragments) {
        if (fragment.kind != Fragment::Kind::Literal) throw std::runtime_error("expected literal assembly operand");
        text += fragment.text;
    }
    return text;
}
std::set<std::string> AssemblyText::frameReferences() const {
    std::set<std::string> names;
    for (const auto& fragment : fragments)
        if (fragment.kind == Fragment::Kind::Address || fragment.kind == Fragment::Kind::Distance) names.insert(fragment.text);
    return names;
}

const std::array<std::string, 8> ScratchRegisters::order {"eax", "ebx", "ecx", "edx", "eex", "efx", "si", "di"};
namespace {
size_t registerIndex(const std::string& name) {
    for (size_t i = 0; i < ScratchRegisters::order.size(); ++i) {
        const auto& root = ScratchRegisters::order[i];
        if (name == root) return i;
        if (i < 6 && (name == root.substr(1) || name == std::string(1, root[1]) + "l" ||
                      name == std::string(1, root[1]) + "h")) return i;
    }
    throw std::runtime_error("invalid scratch register alias '" + name + "'");
}
}
void ScratchRegisters::beginFunction() { busy.fill(false); writes.clear(); reserved.clear(); }
void ScratchRegisters::beginOperation() {
    busy.fill(false);
    for (const auto& reg : reserved) busy[registerIndex(reg)] = true;
}
void ScratchRegisters::reserve(const std::string& alias) { reserved.insert(alias); write(alias); }
std::string ScratchRegisters::acquire(ScratchClass kind) {
    for (size_t i = 0; i < order.size(); ++i) {
        if (busy[i] || (kind == ScratchClass::Index && i >= 6) || (kind == ScratchClass::Base && i < 6)) continue;
        write(order[i]); return order[i];
    }
    throw std::runtime_error("instruction selection exhausted compatible scratch registers");
}
void ScratchRegisters::write(const std::string& alias) {
    auto index = registerIndex(alias); busy[index] = true; writes.insert(order[index]);
}
void ScratchRegisters::release(const std::string& alias) { busy[registerIndex(alias)] = reserved.count(order[registerIndex(alias)]); }
}
