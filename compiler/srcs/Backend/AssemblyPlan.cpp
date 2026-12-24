#include<Backend/AssemblyPlan.hpp>
#include<algorithm>
#include<cctype>
#include<stdexcept>

namespace tky {
void FunctionAssemblyPlan::collectFrameObjects() {
    frameObjects.clear();
    for (const auto& entry : body) {
        auto refs = entry.text.frameReferences();
        frameObjects.insert(refs.begin(), refs.end());
    }
}
void FunctionAssemblyPlan::simplifyCopies(const FrameLayout* physical) {
    std::map<std::string, size_t> contents, pendingStores;
    std::set<size_t> removed;
    size_t token = 0;
    // Resolve only compiler-owned non-addressable scalar temporaries. Offsets
    // come from typed layout, never rendered BP operands. A new definition
    // replaces the generation even when two SSA names reuse the same bytes.
    auto key = [&](const std::string& storage) {
        if (!physical || storage.find("$slot:") != 0) return storage;
        const auto* slot = physical->findSlot(storage.substr(6));
        if (!slot || slot->kind != FrameSlotKind::Temporary || slot->size != 4 || slot->allocationSize != 4)
            return storage;
        return std::string("$slot-range:") + std::to_string(slot->offset) + ":4";
    };
    auto identity = [&](const std::string& storage) {
        auto found = contents.find(storage);
        if (found == contents.end()) found = contents.emplace(storage, ++token).first;
        return found->second;
    };
    for (size_t k = 0; k < body.size(); ++k) {
        auto& entry = body[k];
        if (entry.label && !entry.boundary) continue; // Source marker only.
        if (!entry.copy) {
            if (entry.effects) {
                if (entry.operation && entry.operation->sourceStorage.find("$slot:") == 0) {
                    auto& op = *entry.operation;
                    auto source = key(op.sourceStorage);
                    auto value = identity(source);
                    bool forwarded = false;
                    for (const auto& [storage, known] : contents) if (known == value && storage.find("$reg:") == 0) {
                        op.sourceStorage = storage; op.source = storage.substr(5);
                        entry.text = op.machine + " " + op.destination + ", " + op.source;
                        forwarded = true; break;
                    }
                    if (!forwarded) pendingStores.erase(source);
                }
                for (const auto& reg : entry.effects->writes) contents.erase("$reg:" + reg);
            } else { contents.clear(); pendingStores.clear(); }
            continue;
        }
        auto& copy = *entry.copy;
        auto source = key(copy.source), destination = key(copy.destination);
        auto value = identity(source);
        if (identity(destination) == value) { removed.insert(k); continue; }
        // Reading a private slot makes its previous store necessary.
        pendingStores.erase(source);
        if (copy.destination.find("$slot:") == 0) {
            auto old = pendingStores.find(destination);
            if (old != pendingStores.end()) removed.insert(old->second);
            pendingStores[destination] = k;
        } else if (copy.source.find("$slot:") == 0) {
            // Prefer an equivalent full register. Memory snapshots are never
            // replaced by a fresh read of the original source object.
            for (const auto& [storage, known] : contents) if (known == value && storage.find("$reg:") == 0) {
                copy.source = storage; copy.sourceText = storage.substr(5);
                entry.text = "mov " + copy.destinationText + ", " + copy.sourceText;
                break;
            }
        }
        contents[destination] = value;
        if (contents.size() > 64) { contents.clear(); pendingStores.clear(); }
    }
    std::vector<AssemblyLine> kept;
    for (size_t k = 0; k < body.size(); ++k) if (!removed.count(k)) kept.push_back(std::move(body[k]));
    body = std::move(kept);
    // Only unaddressable slots whose every reference is a typed full store can
    // be dead globally. Never infer deadness from reaching a block boundary.
    std::set<std::string> readSlots;
    for (const auto& entry : body) {
        auto refs = entry.text.frameReferences();
        if (entry.copy && entry.copy->destination.find("$slot:") == 0)
            refs.erase(entry.copy->destination.substr(6));
        for (const auto& ref : refs) readSlots.insert(key("$slot:" + ref));
    }
    body.erase(std::remove_if(body.begin(), body.end(), [&](const AssemblyLine& entry) {
        return entry.copy && entry.copy->destination.find("$slot:") == 0 &&
            !readSlots.count(key(entry.copy->destination));
    }), body.end());
    collectFrameObjects();
}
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
size_t AssemblyText::encodedSizeEstimate() const {
    return encodedCostEstimate().first;
}
std::pair<size_t, size_t> AssemblyText::encodedCostEstimate() const {
    std::string text;
    for (const auto& f : fragments) text += f.kind == Fragment::Kind::Literal ? f.text : f.kind == Fragment::Kind::Address ? "bp + 4" : "4";
    auto space = text.find(' ');
    auto op = text.substr(0, space);
    if (op.empty() || op[0] == ';') return {0, 0};
    if (op == "defb" || space == std::string::npos) return {1, 1};
    static const std::set<std::string> regs {"eax","ebx","ecx","edx","eex","efx","si","di","bp","sp",
        "ax","bx","cx","dx","ex","fx","al","bl","cl","dl","el","fl","ah","bh","ch","dh","eh","fh"};
    auto trim = [](std::string s) { auto first = s.find_first_not_of(' '); return first == std::string::npos ? std::string{} : s.substr(first, s.find_last_not_of(' ') - first + 1); };
    auto operands = text.substr(space + 1); auto comma = operands.find(',');
    std::vector<std::string> parts {trim(operands.substr(0, comma))};
    if (comma != std::string::npos) parts.push_back(trim(operands.substr(comma + 1)));
    size_t bytes = 2, extraSteps = 0; bool regOperand = false;
    for (const auto& part : parts) {
        auto open = part.find('[');
        if (open != std::string::npos) {
            ++bytes; bool displacement = false, scale = false;
            auto address = part.substr(open + 1, part.find(']') - open - 1);
            for (size_t k = 0; k < address.size();) {
                if (address[k] == '*') { scale = true; ++k; continue; }
                if (!std::isalnum(static_cast<unsigned char>(address[k])) && address[k] != '_') { ++k; continue; }
                auto start = k;
                while (k < address.size() && (std::isalnum(static_cast<unsigned char>(address[k])) || address[k] == '_' || address[k] == '.')) ++k;
                if (!regs.count(address.substr(start, k - start)) && !scale) displacement = true;
                scale = false;
            }
            if (displacement) { bytes += 4; ++extraSteps; }
        } else if (regs.count(part)) regOperand = true;
        else {
            // Symbols always occupy a word; numeric immediates use the
            // destination width, as in the production assembler encoding.
            bool number = !part.empty() && (std::isdigit(static_cast<unsigned char>(part[0])) || part[0] == '-');
            auto dest = parts[0]; size_t width = 4;
            if (parts.size() == 2 && number) {
                if (dest.find("byte[") == 0 || (regs.count(dest) && dest.size() == 2 && (dest.back() == 'l' || dest.back() == 'h'))) width = 1;
                else if (dest.find("word[") == 0 || (regs.count(dest) && dest.size() == 2 && dest != "si" && dest != "di" && dest != "bp" && dest != "sp")) width = 2;
            }
            bytes += width; ++extraSteps;
        }
    }
    bytes += regOperand ? 1 : 0;
    return {bytes, bytes + extraSteps};
}

const std::array<std::string, 8> ScratchRegisters::order {"eax", "ebx", "ecx", "edx", "eex", "efx", "si", "di"};
std::optional<std::string> ScratchRegisters::root(const std::string& alias) {
    for (size_t i = 0; i < order.size(); ++i) {
        const auto& reg = order[i];
        if (alias == reg || (i < 6 && (alias == reg.substr(1) ||
            alias == std::string(1, reg[1]) + "l" || alias == std::string(1, reg[1]) + "h"))) return reg;
    }
    return {};
}
std::optional<std::string> ScratchRegisters::lowAlias(const std::string& reg, unsigned bytes) {
    if (bytes == 4) return reg;
    if ((bytes != 1 && bytes != 2) || reg.size() != 3 || reg[0] != 'e' || reg[2] != 'x' ||
        reg[1] < 'a' || reg[1] > 'f') return {};
    return std::string(1, reg[1]) + (bytes == 1 ? "l" : "x");
}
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
    throw ScratchExhausted{};
}
bool ScratchRegisters::available(const std::string& alias) const { return !busy[registerIndex(alias)]; }
void ScratchRegisters::write(const std::string& alias) {
    auto index = registerIndex(alias); busy[index] = true; writes.insert(order[index]);
}
void ScratchRegisters::release(const std::string& alias) { busy[registerIndex(alias)] = reserved.count(order[registerIndex(alias)]); }
}
