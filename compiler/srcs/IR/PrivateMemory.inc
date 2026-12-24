// Internal -O1 private-memory proofs. Included inside Optimizer.cpp's anonymous
// namespace so the effect and rewrite rules have one implementation.
struct MemoryPointerRange { std::string root; uint64_t lo, hi; };
struct MemoryPointers {
    const IRFunction& function;
    IRControlFlow cfg;
    IRIntegerRanges ranges;
    std::map<std::string, const IRInstruction*> definitions;
    std::map<std::string, uint32_t> roots;
    std::map<std::string, std::string> origins;
    explicit MemoryPointers(const IRFunction& f) : function(f), cfg(f), ranges(f) {
        for (const auto& b : f.blocks) for (const auto& i : b.instructions)
            if (!i.result.empty()) definitions[i.result] = &i;
    }
    bool deriveOrigins() {
        if (definitions.size() > 4096) return false;
        for (const auto& [root, size] : roots) { (void)size; origins[root] = root; }
        for (size_t round = 0; round <= definitions.size(); ++round) {
            bool changed = false;
            for (const auto& b : function.blocks) for (const auto& i : b.instructions)
                if ((i.opcode == "field_addr" || i.opcode == "element_addr") && !origins.count(i.result) && origins.count(i.operands[0])) {
                    origins[i.result] = origins.at(i.operands[0]); changed = true;
                }
            if (!changed) return true;
        }
        return false;
    }
    IRIntegerRanges::Range interval(const std::string& value, size_t block) const {
        auto result = ranges.get(value);
        // Narrow an already nonnegative range on a dominating true edge. The
        // global phi range must include its exit value; a read in the body need
        // not include that final, nonexecuting index.
        if (result.second > INT32_MAX) return result;
        for (size_t b = 0; b < function.blocks.size(); ++b) {
            const auto& term = function.blocks[b].instructions.back();
            if (term.opcode != "br_if") continue;
            auto yes = cfg.indices.at(term.operands[1]);
            if (cfg.predecessors[yes].size() != 1 || !cfg.dominators[block].count(yes)) continue;
            auto condition = term.operands[0];
            for (unsigned depth = 0; depth < 8; ++depth) {
                auto d = definitions.find(condition); if (d == definitions.end()) break;
                const auto& test = *d->second;
                if (test.opcode == "truth<int32>") { condition = test.operands[0]; continue; }
                if ((test.opcode == "compare.<<int32>" || test.opcode == "compare.<<uint32>") &&
                    test.operands[0] == value && number(test.operands[1]) && *number(test.operands[1]))
                    result.second = std::min(result.second, *number(test.operands[1]) - 1);
                break;
            }
        }
        return result;
    }
    std::optional<MemoryPointerRange> get(const std::string& value, size_t block, unsigned depth = 0) const {
        if (roots.count(value)) return MemoryPointerRange{value, 0, 0};
        if (depth >= 16) return {};
        auto d = definitions.find(value); if (d == definitions.end()) return {};
        const auto& i = *d->second;
        if ((i.opcode != "field_addr" && i.opcode != "element_addr") || i.operands.size() < 2) return {};
        auto base = get(i.operands[0], block, depth + 1); if (!base) return {};
        auto index = interval(i.operands[1], block);
        auto stride = i.opcode == "field_addr" ? std::optional<uint32_t>(1) : number(i.operands[2]);
        if (!stride || index.first > index.second) return {};
        uint64_t lo = base->lo + uint64_t(index.first) * *stride;
        uint64_t hi = base->hi + uint64_t(index.second) * *stride;
        if (hi > roots.at(base->root) || lo > hi) return {};
        return MemoryPointerRange{base->root, lo, hi};
    }
};

struct PointerEffects {
    bool read = false, write = false, escape = false, identity = false;
    bool aliases = false, unknown = false, bounded = true;
};
struct FunctionEffects {
    bool known = false, otherMemory = false;
    std::vector<PointerEffects> arguments;
};
using FunctionEffectTable = std::map<std::string, FunctionEffects>;
std::optional<uint32_t> memoryTypeSize(const CompilerContext& c, const Type& type) {
    if (type.kind == Type::Kind::Pointer) return 4;
    if (type.kind == Type::Kind::Array) {
        if (!type.element || !type.bound) return {};
        auto element = memoryTypeSize(c, *type.element);
        if (!element || uint64_t(*element) * *type.bound > UINT32_MAX) return {};
        return *element * *type.bound;
    }
    if (type.name == "char" || type.name == "bool" || type.name == "int8" || type.name == "uint8") return 1;
    if (type.name == "int16" || type.name == "uint16") return 2;
    if (type.name == "int32" || type.name == "uint32" || type.name == "float32") return 4;
    auto found = c.types.find(type.name);
    if (found != c.types.end() && found->second.resolved) return found->second.size;
    return {}; // void, incomplete and unsized pointees have no proof, not an error.
}
FunctionEffectTable summarizeMemory(CompilerContext& c) {
    FunctionEffectTable summaries;
    std::map<std::string, const IRFunction*> functions;
    std::map<std::string, unsigned> state;
    for (const auto& f : c.ir.functions) functions[f.name] = &f;
    std::function<FunctionEffects(const std::string&)> visit = [&](const std::string& name) -> FunctionEffects {
        if (state[name] == 2) return summaries.at(name);
        FunctionEffects result;
        if (!functions.count(name) || state[name] == 1) return result; // unresolved/recursive is unknown
        state[name] = 1;
        const auto& f = *functions.at(name); result.arguments.resize(f.parameters.size());
        bool safe = f.mode == FunctionMode::Normal;
        MemoryPointers pointers(f);
        std::map<std::string, size_t> argument;
        for (size_t n = 0; n < f.parameters.size(); ++n) if (f.parameters[n].second.kind == Type::Kind::Pointer) {
            const auto& p = f.parameters[n]; argument[p.first] = n;
            auto bytes = p.second.element ? memoryTypeSize(c, *p.second.element) : std::nullopt;
            if (!bytes) { safe = false; continue; }
            pointers.roots[p.first] = *bytes;
            if (n < f.parameterLocals.size() && !f.parameterLocals[n].empty()) safe = false;
        }
        safe &= pointers.deriveOrigins();
        for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions) {
            if (i.opcode == "asm" || i.opcode == "asm_exit" || i.opcode == "call_raw") safe = false;
            FunctionEffects callee;
            if (i.opcode == "call") { callee = visit(i.operands[0]); if (!callee.known) safe = false; result.otherMemory |= callee.otherMemory; }
            if (i.opcode == "load" || i.opcode == "store" || i.opcode == "zero") {
                auto address = i.operands[i.opcode == "store" ? 1 : 0];
                auto origin = pointers.origins.find(address);
                if (origin == pointers.origins.end()) result.otherMemory = true;
                else {
                    auto& effect = result.arguments.at(argument.at(origin->second));
                    effect.read |= i.opcode == "load"; effect.write |= i.opcode != "load";
                    auto range = pointers.get(address, b);
                    auto bytes = i.opcode == "zero" ? number(i.operands[1]) : std::optional<uint32_t>(c.sizeOf(i.type, i.location));
                    if (!range || !bytes || range->hi + *bytes > pointers.roots.at(origin->second)) effect.bounded = false;
                }
            }
            for (const auto& value : irValueUses(i)) if (pointers.origins.count(value)) {
                auto& effect = result.arguments.at(argument.at(pointers.origins.at(value)));
                if ((i.opcode == "field_addr" || i.opcode == "element_addr") && value == i.operands[0]) continue;
                if (i.opcode == "load" && value == i.operands[0]) continue;
                if ((i.opcode == "store" && value == i.operands[1] && value != i.operands[0]) ||
                    (i.opcode == "zero" && value == i.operands[0])) continue;
                if (i.opcode == "call" && callee.known) {
                    for (size_t n = 0; n < i.callArguments.size(); ++n) if (i.callArguments[n].value == value) {
                        if (n >= callee.arguments.size()) { effect.unknown = true; effect.bounded = false; continue; }
                        const auto& nested = callee.arguments.at(n);
                        effect.read |= nested.read; effect.write |= nested.write; effect.escape |= nested.escape;
                        effect.identity |= nested.identity; effect.aliases |= nested.aliases;
                        effect.unknown |= nested.unknown; effect.bounded &= nested.bounded;
                        auto range = pointers.get(value, b);
                        auto bytes = i.callArguments[n].type.element ? memoryTypeSize(c, *i.callArguments[n].type.element) : std::nullopt;
                        if (!range || i.callArguments[n].type.kind != Type::Kind::Pointer || !bytes) effect.bounded = false;
                        else if (range->hi + *bytes > pointers.roots.at(range->root)) effect.bounded = false;
                        if (std::count_if(i.callArguments.begin(), i.callArguments.end(), [](const IRCallArgument& a) {
                            return a.type.kind == Type::Kind::Pointer;
                        }) > 1) effect.aliases = true;
                    }
                    continue;
                }
                // Pointer comparisons, casts to integers, returns and stored
                // addresses observe identity or expose the object to aliases.
                effect.identity = true; effect.escape = true;
                if (i.opcode == "call" || i.opcode == "call_raw") effect.unknown = true;
            }
        }
        auto pointerArguments = std::count_if(f.parameters.begin(), f.parameters.end(), [](const auto& p) { return p.second.kind == Type::Kind::Pointer; });
        for (auto& effect : result.arguments) effect.aliases |= result.otherMemory || pointerArguments > 1;
        result.known = safe;
        summaries[name] = result; state[name] = 2; return result;
    };
    for (const auto& f : c.ir.functions) visit(f.name);
    return summaries;
}

bool safeReadArgument(const IRInstruction& call, size_t n, const FunctionEffectTable& effects) {
    auto found = effects.find(call.operands[0]);
    if (call.opcode != "call" || found == effects.end() || !found->second.known || found->second.otherMemory ||
        n >= found->second.arguments.size()) return false;
    const auto& e = found->second.arguments[n];
    return !e.write && !e.escape && !e.identity && !e.aliases && !e.unknown && e.bounded;
}

void privateMemoryRoots(MemoryPointers& pointers, const IRFunction& f) {
    Names parameters(f.parameterLocals.begin(), f.parameterLocals.end());
    size_t total = 0;
    for (const auto& i : f.blocks.front().instructions) if (i.opcode == "alloca" && !parameters.count(i.result) && number(i.operands[0])) {
        auto bytes = *number(i.operands[0]);
        if (bytes && bytes <= 4096 && total + bytes <= 16384) { pointers.roots[i.result] = bytes; total += bytes; }
    }
    if (!pointers.deriveOrigins()) { pointers.roots.clear(); pointers.origins.clear(); }
}

// Straight-line overwrite coverage. The byte facts never cross a CFG edge or
// an observation/fault/unknown-alias barrier, so omitted padding and different
// branch coverage cannot accidentally become initialized or dead.
bool cleanPrivateInitializers(IRFunction& f, CompilerContext& c, const FunctionEffectTable& effects, size_t& next) {
    if (f.mode != FunctionMode::Normal || f.blocks.size() > 128) return false;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "asm" || i.opcode == "asm_exit") return false;
    MemoryPointers pointers(f); privateMemoryRoots(pointers, f);
    Names escaped;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) for (const auto& value : irValueUses(i)) {
        auto origin = pointers.origins.find(value); if (origin == pointers.origins.end()) continue;
        bool allowed = ((i.opcode == "field_addr" || i.opcode == "element_addr" || i.opcode == "load" || i.opcode == "zero") && value == i.operands[0]) ||
            (i.opcode == "store" && value == i.operands[1] && value != i.operands[0]);
        if (i.opcode == "call") {
            bool found = false, safe = true;
            for (size_t n = 0; n < i.callArguments.size(); ++n) if (i.callArguments[n].value == value) {
                found = true; safe &= safeReadArgument(i, n, effects);
            }
            allowed = found && safe;
        }
        if (!allowed) escaped.insert(origin->second);
    }
    for (const auto& root : escaped) pointers.roots.erase(root);
    if (pointers.roots.empty()) return false;
    std::vector<std::map<size_t, std::vector<IRInstruction>>> edits(f.blocks.size());
    auto stores = [&](const std::string& root, uint64_t offset, const std::vector<unsigned char>& bytes, const Token& location) {
        std::vector<IRInstruction> result;
        for (size_t k = 0; k < bytes.size();) {
            auto width = bytes.size() - k >= 4 ? 4u : bytes.size() - k >= 2 ? 2u : 1u;
            Type type; type.name = "uint" + std::to_string(width * 8);
            uint32_t bits = 0;
            for (unsigned n = 0; n < width; ++n) bits = (bits << 8) | bytes[k+n];
            auto address = "%opt" + std::to_string(next++);
            result.push_back({address, "field_addr", Type::pointer(type), {root, std::to_string(offset+k)}, location});
            result.push_back({{}, "store", type, {std::to_string(bits),address}, location});
            k += width;
        }
        return result;
    };
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        std::map<std::string, std::vector<unsigned char>> covered;
        for (const auto& [root, bytes] : pointers.roots) covered[root] = std::vector<unsigned char>(bytes, 0);
        const auto empty = covered;
        const auto& code = f.blocks[b].instructions;
        for (size_t n = code.size(); n-- > 0;) {
            const auto& i = code[n];
            if (i.opcode == "zero" || i.opcode == "store") {
                auto address = i.operands[i.opcode == "store" ? 1 : 0];
                auto range = pointers.get(address, b);
                auto bytes = i.opcode == "zero" ? number(i.operands[1]) : memoryTypeSize(c, i.type);
                if (!range || !bytes || range->lo != range->hi || !covered.count(range->root) ||
                    range->lo + *bytes > covered.at(range->root).size() ||
                    (i.opcode == "store" && !integerType(i.type))) { covered = empty; continue; }
                auto& facts = covered.at(range->root);
                size_t missing = 0;
                for (uint64_t k = range->lo; k < range->lo + *bytes; ++k) missing += !facts[size_t(k)];
                if (!missing) edits[b][n] = {};
                else if (i.opcode == "zero" && missing < *bytes && missing <= 8) {
                    std::vector<IRInstruction> remainder; size_t pieces = 0;
                    for (uint64_t k = range->lo; k < range->lo + *bytes;) {
                        if (facts[size_t(k)]) { ++k; continue; }
                        auto start = k;
                        while (k < range->lo + *bytes && !facts[size_t(k)]) ++k;
                        auto part = stores(range->root,start,std::vector<unsigned char>(size_t(k-start),0),i.location);
                        pieces += part.size()/2; remainder.insert(remainder.end(),part.begin(),part.end());
                    }
                    if (pieces <= 3) edits[b][n] = std::move(remainder);
                }
                for (uint64_t k = range->lo; k < range->lo + *bytes; ++k) facts[size_t(k)] = 1;
            } else if (i.opcode != "alloca" && !irPure(i)) covered = empty;
        }
    }
    bool changed = false;
    for (size_t b = 0; b < f.blocks.size(); ++b) if (!edits[b].empty()) {
        std::vector<IRInstruction> code;
        for (size_t k = 0; k < f.blocks[b].instructions.size(); ++k) {
            auto edit = edits[b].find(k);
            if (edit == edits[b].end()) code.push_back(f.blocks[b].instructions[k]);
            else code.insert(code.end(),edit->second.begin(),edit->second.end());
        }
        f.blocks[b].instructions = std::move(code); changed = true;
    }
    // Definitions moved above: rebuild provenance before grouping exact chunks.
    MemoryPointers merged(f); privateMemoryRoots(merged, f);
    for (const auto& root : escaped) merged.roots.erase(root);
    std::vector<std::map<size_t, std::vector<IRInstruction>>> mergeEdits(f.blocks.size());
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        const auto& code = f.blocks[b].instructions;
        auto& replacements = mergeEdits[b];
        std::string root; uint64_t start = 0;
        std::vector<unsigned char> bytes; std::vector<size_t> members;
        auto flush = [&]() {
            size_t chunks = bytes.size()/4 + (bytes.size()%4)/2 + bytes.size()%2;
            if (members.size() > chunks) {
                replacements[members.front()] = stores(root,start,bytes,code[members.front()].location);
                for (size_t k = 1; k < members.size(); ++k) replacements[members[k]] = {};
            }
            bytes.clear(); members.clear(); root.clear();
        };
        for (size_t k = 0; k < code.size(); ++k) {
            const auto& i = code[k];
            if ((i.opcode == "field_addr" || i.opcode == "element_addr") && irPure(i)) continue;
            if (i.opcode != "store" || !integerType(i.type) || !number(i.operands[0])) { flush(); continue; }
            auto range = merged.get(i.operands[1], b); auto width = c.sizeOf(i.type,i.location);
            if (!range || range->lo != range->hi || !merged.roots.count(range->root) ||
                range->lo + width > merged.roots.at(range->root)) { flush(); continue; }
            if (!members.empty() && (root != range->root || start + bytes.size() != range->lo)) flush();
            if (members.empty()) { root = range->root; start = range->lo; }
            auto bits = canonical(*number(i.operands[0]),i.type);
            for (uint32_t n = width; n-- > 0;) bytes.push_back(static_cast<unsigned char>(bits >> (8*n)));
            members.push_back(k);
        }
        flush();
    }
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        auto& code = f.blocks[b].instructions;
        const auto& replacements = mergeEdits[b];
        if (!replacements.empty()) {
            std::vector<IRInstruction> kept;
            for (size_t k = 0; k < code.size(); ++k) {
                auto edit = replacements.find(k);
                if (edit == replacements.end()) kept.push_back(code[k]);
                else kept.insert(kept.end(),edit->second.begin(),edit->second.end());
            }
            code = std::move(kept); changed = true;
        }
    }
    return changed;
}

bool forwardPrivateZeros(IRFunction& f, CompilerContext& c, const FunctionEffectTable& effects) {
    if (f.mode != FunctionMode::Normal || f.blocks.size() > 128) return false;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "asm" || i.opcode == "asm_exit") return false;
    MemoryPointers pointers(f); privateMemoryRoots(pointers, f);
    Names escaped;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) for (const auto& value : irValueUses(i)) {
        auto origin = pointers.origins.find(value); if (origin == pointers.origins.end()) continue;
        bool allowed = ((i.opcode == "field_addr" || i.opcode == "element_addr" || i.opcode == "load" || i.opcode == "zero") && value == i.operands[0]) ||
            (i.opcode == "store" && value == i.operands[1] && value != i.operands[0]);
        if (i.opcode == "call") {
            bool found = false, safe = true;
            for (size_t n = 0; n < i.callArguments.size(); ++n) if (i.callArguments[n].value == value) {
                found = true; safe &= safeReadArgument(i, n, effects);
            }
            allowed = found && safe;
        }
        if (!allowed) escaped.insert(origin->second);
    }
    for (const auto& root : escaped) pointers.roots.erase(root);
    if (pointers.roots.empty()) return false;
    using Facts = std::map<std::string, std::vector<unsigned char>>;
    Facts top, empty;
    for (const auto& [root, bytes] : pointers.roots) { top[root] = std::vector<unsigned char>(bytes, 1); empty[root] = std::vector<unsigned char>(bytes, 0); }
    std::vector<Facts> inputs(f.blocks.size(), top), outputs(f.blocks.size(), top);
    auto transfer = [&](const IRInstruction& i, size_t block, Facts& facts) {
        if (i.opcode == "alloca" && facts.count(i.result)) { facts[i.result] = empty.at(i.result); return; }
        if (i.opcode == "store" || i.opcode == "zero") {
            auto address = i.operands[i.opcode == "store" ? 1 : 0]; auto range = pointers.get(address, block);
            auto bytes = i.opcode == "zero" ? number(i.operands[1]) : std::optional<uint32_t>(c.sizeOf(i.type, i.location));
            if (!range || !facts.count(range->root) || !bytes || range->hi + *bytes > facts.at(range->root).size()) { facts = empty; return; }
            bool zero = i.opcode == "zero" || (integerType(i.type) && number(i.operands[0]) == std::optional<uint32_t>(0));
            auto& known = facts.at(range->root);
            for (uint64_t k = range->lo; k < range->hi + *bytes; ++k) known[size_t(k)] = zero && range->lo == range->hi;
        } else if (i.opcode == "call" || i.opcode == "call_raw") {
            auto found = effects.find(i.operands[0]);
            bool safe = i.opcode == "call" && found != effects.end() && found->second.known;
            if (safe) for (const auto& e : found->second.arguments) safe &= !e.write && !e.unknown;
            if (!safe) facts = empty;
        }
    };
    bool converged = false;
    for (size_t round = 0; round < 2 * f.blocks.size() + 4; ++round) {
        bool changed = false;
        for (auto b : pointers.cfg.reachable) {
            Facts in = b == 0 ? empty : top;
            for (auto p : pointers.cfg.predecessors[b]) if (pointers.cfg.reachable.count(p))
                for (auto& [root, bytes] : in) for (size_t k = 0; k < bytes.size(); ++k) bytes[k] &= outputs[p].at(root)[k];
            Facts out = in;
            for (const auto& i : f.blocks[b].instructions) transfer(i, b, out);
            changed |= in != inputs[b] || out != outputs[b]; inputs[b] = std::move(in); outputs[b] = std::move(out);
        }
        if (!changed) { converged = true; break; }
    }
    if (!converged) return false;
    bool changed = false;
    for (auto b : pointers.cfg.reachable) {
        auto facts = inputs[b];
        for (auto& i : f.blocks[b].instructions) {
            if (i.opcode == "load" && integerType(i.type)) {
                auto range = pointers.get(i.operands[0], b); auto bytes = c.sizeOf(i.type, i.location);
                if (range && facts.count(range->root) && range->hi + bytes <= facts.at(range->root).size()) {
                    const auto& known = facts.at(range->root);
                    if (std::all_of(known.begin() + size_t(range->lo), known.begin() + size_t(range->hi + bytes), [](unsigned char v) { return v != 0; })) {
                        i.opcode = "cast<uint32>"; i.operands = {"0"}; changed = true;
                    }
                }
            }
            transfer(i, b, facts);
        }
    }
    // An object with no remaining reads or escapes has no externally visible
    // writes. Remove only its own stores/zeroes, not unrelated memory effects.
    Names read;
    for (size_t b = 0; b < f.blocks.size(); ++b) for (const auto& i : f.blocks[b].instructions) {
        if (i.opcode == "load" && pointers.origins.count(i.operands[0])) read.insert(pointers.origins.at(i.operands[0]));
        if (i.opcode == "call") for (const auto& a : i.callArguments)
            if (pointers.origins.count(a.value)) read.insert(pointers.origins.at(a.value));
        bool barrier = i.opcode == "call_raw";
        if (i.opcode == "call") {
            auto callee = effects.find(i.operands[0]);
            barrier = callee == effects.end() || !callee->second.known || callee->second.otherMemory;
        }
        if (i.opcode == "load" || i.opcode == "store" || i.opcode == "zero") {
            auto range = pointers.get(i.operands[i.opcode == "store" ? 1 : 0], b);
            auto bytes = i.opcode == "zero" ? number(i.operands[1]) : std::optional<uint32_t>(c.sizeOf(i.type, i.location));
            barrier |= !range || !bytes || !pointers.roots.count(range->root) || range->hi + *bytes > pointers.roots.at(range->root);
        }
        if (barrier) for (const auto& [root, bytes] : pointers.roots) { (void)bytes; read.insert(root); }
    }
    std::vector<std::set<size_t>> removed(f.blocks.size());
    for (size_t b = 0; b < f.blocks.size(); ++b) for (size_t n = 0; n < f.blocks[b].instructions.size(); ++n) {
        const auto& i = f.blocks[b].instructions[n];
        if (i.opcode != "store" && i.opcode != "zero") continue;
        auto address = i.operands[i.opcode == "store" ? 1 : 0]; auto range = pointers.get(address, b);
        auto bytes = i.opcode == "zero" ? number(i.operands[1]) : std::optional<uint32_t>(c.sizeOf(i.type, i.location));
        if (range && bytes && pointers.roots.count(range->root) && !read.count(range->root) &&
            range->hi + *bytes <= pointers.roots.at(range->root)) removed[b].insert(n);
    }
    for (size_t b = 0; b < f.blocks.size(); ++b) if (!removed[b].empty()) {
        std::vector<IRInstruction> kept;
        for (size_t n = 0; n < f.blocks[b].instructions.size(); ++n) if (!removed[b].count(n)) kept.push_back(std::move(f.blocks[b].instructions[n]));
        f.blocks[b].instructions = std::move(kept); changed = true;
    }
    return changed;
}

bool removeFiniteEmptyLoops(IRFunction& f) {
    bool changed = false;
    std::map<std::string, const IRInstruction*> definitions;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) if (!i.result.empty()) definitions[i.result] = &i;
    for (auto& b : f.blocks) {
        Names localDefinitions;
        for (const auto& i : b.instructions) if (!i.result.empty()) localDefinitions.insert(i.result);
        const auto& term = b.instructions.back();
        if (term.opcode != "br_if" || term.operands[1] != b.label || term.operands[2] == b.label) continue;
        auto condition = term.operands[0];
        if (!definitions.count(condition) || !localDefinitions.count(condition)) continue;
        auto test = definitions.at(condition);
        if (test->opcode == "truth<int32>") {
            if (!definitions.count(test->operands[0]) || !localDefinitions.count(test->operands[0])) continue;
            test = definitions.at(test->operands[0]);
        }
        if ((test->opcode != "compare.<<int32>" && test->opcode != "compare.<<uint32>") || !number(test->operands[1])) continue;
        auto bound = *number(test->operands[1]);
        auto update = definitions.find(test->operands[0]); if (update == definitions.end()) continue;
        const auto& inc = *update->second;
        if ((inc.opcode != "add" && inc.opcode != "binary.+") || inc.operands.size() != 2 || inc.operands[1] != "1" ||
            !localDefinitions.count(inc.result) || !definitions.count(inc.operands[0]) || !localDefinitions.count(inc.operands[0])) continue;
        const auto& phi = *definitions.at(inc.operands[0]);
        if (phi.opcode != "phi" || phi.operands.size() != 2 || (phi.type.name != "int32" && phi.type.name != "uint32") ||
            test->opcode != "compare.<<" + phi.type.name + ">" || (phi.type.name == "int32" && bound > INT32_MAX) || !bound) continue;
        bool initial = false, back = false, safe = true;
        for (const auto& input : phi.operands) {
            auto [value,pred] = irPhiInput(input);
            if (pred == b.label) back = value == inc.result;
            else initial = number(value) && *number(value) < bound;
        }
        Names local;
        for (const auto& i : b.instructions) {
            if (!i.result.empty()) local.insert(i.result);
            if (&i != &term && !irPure(i)) safe = false;
        }
        for (const auto& other : f.blocks) if (&other != &b) for (const auto& i : other.instructions)
            for (const auto& value : irValueUses(i)) if (local.count(value)) safe = false;
        if (!safe || !initial || !back) continue;
        auto replacement = term; replacement.opcode = "br"; replacement.operands = {term.operands[2]};
        b.instructions = {std::move(replacement)}; changed = true;
    }
    return changed;
}

bool elidePrivateCopies(IRFunction& f, CompilerContext& c, const FunctionEffectTable& effects) {
    if (f.mode != FunctionMode::Normal || f.blocks.size() > 128) return false;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions)
        if (i.opcode == "asm" || i.opcode == "asm_exit") return false;
    MemoryPointers pointers(f); privateMemoryRoots(pointers, f);
    std::map<std::string, size_t> uses;
    for (const auto& b : f.blocks) for (const auto& i : b.instructions) for (const auto& v : irValueUses(i)) ++uses[v];
    for (size_t block = 0; block < f.blocks.size(); ++block) {
        const auto& code = f.blocks[block].instructions;
        for (size_t k = 0; k + 1 < code.size(); ++k) {
            const auto& load = code[k]; const auto& store = code[k + 1];
            if (load.opcode != "load" || c.scalar(load.type) || uses[load.result] != 1 ||
                store.opcode != "store" || store.type != load.type || store.operands[0] != load.result) continue;
            auto source = load.operands[0], destination = store.operands[1];
            auto bytes = c.sizeOf(load.type, load.location);
            // Whole, distinct local objects only. SSA snapshots, ABI payloads,
            // materialized returns and partially overlapping copies stay put.
            if (source == destination || !pointers.roots.count(source) || !pointers.roots.count(destination) ||
                pointers.roots.at(source) != bytes || pointers.roots.at(destination) != bytes ||
                pointers.definitions.at(source)->type != load.type || pointers.definitions.at(destination)->type != load.type) continue;
            // A source initialization may occur before the snapshot, but must
            // never execute again while substituted uses are possible.
            std::set<size_t> reachableAfter;
            std::vector<size_t> pending(pointers.cfg.successors[block].begin(), pointers.cfg.successors[block].end());
            while (!pending.empty()) {
                auto b = pending.back(); pending.pop_back();
                if (reachableAfter.insert(b).second) for (auto s : pointers.cfg.successors[b]) pending.push_back(s);
            }
            bool safe = true;
            for (size_t b = 0; safe && b < f.blocks.size(); ++b) for (size_t n = 0; safe && n < f.blocks[b].instructions.size(); ++n) {
                const auto& i = f.blocks[b].instructions[n];
                if (&i == &load || &i == &store) continue;
                if (i.opcode == "load" || i.opcode == "store" || i.opcode == "zero") {
                    auto address = i.operands[i.opcode == "store" ? 1 : 0];
                    // Nonescape alone is not a proof against arbitrary numeric
                    // pointers. An unknown memory access is an alias barrier.
                    if (!pointers.origins.count(address)) { safe = false; break; }
                }
                for (const auto& value : irValueUses(i)) {
                    auto origin = pointers.origins.find(value);
                    if (origin == pointers.origins.end() || (origin->second != source && origin->second != destination)) continue;
                    bool target = origin->second == destination;
                    if (target && !(b == block ? n > k + 1 : pointers.cfg.dominators[b].count(block) != 0)) { safe = false; continue; }
                    if ((i.opcode == "field_addr" || i.opcode == "element_addr") && value == i.operands[0]) continue;
                    if (i.opcode == "load" && value == i.operands[0]) {
                        auto range = pointers.get(value, b);
                        if (!range || range->hi + c.sizeOf(i.type, i.location) > bytes) safe = false;
                        continue;
                    }
                    if ((i.opcode == "store" && value == i.operands[1] && value != i.operands[0]) ||
                        (i.opcode == "zero" && value == i.operands[0])) {
                        bool before = b == block ? n < k : pointers.cfg.dominators[block].count(b) != 0;
                        if (target || !before || reachableAfter.count(b)) safe = false;
                        continue;
                    }
                    if (i.opcode == "call") {
                        bool found = false, allowed = true;
                        for (size_t a = 0; a < i.callArguments.size(); ++a) if (i.callArguments[a].value == value) {
                            found = true;
                            auto range = pointers.get(value, b);
                            auto argumentBytes = i.callArguments[a].type.element ? memoryTypeSize(c, *i.callArguments[a].type.element) : std::nullopt;
                            allowed &= safeReadArgument(i, a, effects) &&
                                i.callArguments[a].type.kind == Type::Kind::Pointer && range && argumentBytes &&
                                range->hi + *argumentBytes <= bytes;
                        }
                        if (found && allowed) continue;
                    }
                    // Includes identity comparisons, escapes, unknown code,
                    // writes through the copy, and hidden-return uses.
                    safe = false;
                }
                // Even without a visible object argument an opaque call can
                // access aliases created by code outside this proof.
                if (i.opcode == "call_raw") safe = false;
                if (i.opcode == "call") {
                    auto callee = effects.find(i.operands[0]);
                    if (callee == effects.end() || !callee->second.known || callee->second.otherMemory) safe = false;
                }
            }
            if (!safe) continue;
            // Rewrite only typed pointer uses, not the aggregate's value type.
            Replacements replacement {{destination, source}};
            auto removedLoad = load.result;
            for (auto& b : f.blocks) b.instructions.erase(std::remove_if(b.instructions.begin(), b.instructions.end(), [&](const IRInstruction& i) {
                return i.result == removedLoad || i.result == destination ||
                    (i.opcode == "store" && i.operands.size() == 2 && i.operands[0] == removedLoad && i.operands[1] == destination);
            }), b.instructions.end());
            rewrite(f, replacement);
            return true; // Rebuild provenance before considering another copy.
        }
    }
    return false;
}
