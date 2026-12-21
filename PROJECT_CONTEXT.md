# C_VM_PROJECT — Agent Context

This document is a source-oriented guide for agents and future sessions. It summarizes the project architecture, runtime, ISA, assembler, custom assembly language, BIOS, and noteworthy implementation constraints. Treat implementation as authoritative when it differs from a prose document.

## Project at a glance

The repository contains four primary programs:

- **VM (`vm/`)**: a C virtual machine with a custom 32-bit CPU, memory map, interrupt controller, keyboard/platform layer, and Raylib framebuffer display.
- **Assembler (`assembler/`)**: a C++17 assembler and disassembler. TKYO v2.0 objects are the default; `--flat` explicitly preserves headerless output. The `entry symbol` directive selects an object entry without exporting it. The disassembler recognizes v1/v2 objects, structured executables and flat images, and prints the object entry name or `none`.
- **Linker (`linker/`)**: standalone `tkld`, combining v1/v2 objects with an optional C-like linker script into structured TKY v1 or `--flatten` output. Default base is `0x10000`; entry priority is explicit script entry, object-designated symbol, lowest executable stored address. Multiple object-designated entries are errors even with a script override. `start_` has no implicit role.
- **Compiler (`compiler/`)**: C++17 TKYC 0.5.0 compiles independent translation units to TKYO v2.0 objects and internally links structured TKY v1 executables. `-c` writes one sibling object, rejecting `-o` and multiple inputs. Both assembler and linker are embedded. `__entry` implies freestanding code generation and designates the mangled function through object metadata, without stack-readiness enforcement. `private` restricts file-scope functions/data; public mangling is stable across units. Defaults split code/data/rodata/BSS; SECTION attributes override placement until SECTION DEFAULT. No startup or loader is synthesized. CLI `-f` uses legacy Full combined-scope/flat lowering with definitions and directives in input order; normal output uses CompilationMode::Object. `--flatten` remains a separate linked-image option.
- **Shared ISA (`shared/ISA_encoding_info.h`)**: opcode and operand encoding definitions included by both the assembler and VM.
- **Shared format (`shared/TkyFormat.hpp`)**: explicit big-endian object serialization and object/executable metadata validation. It is not a VM loader.

Toolchain contracts are documented in [assembler/README.md](./assembler/README.md),
[assembly/object rules](./assembler/OBJECTS.md), [disassembly style](./assembler/DISASSEMBLY.md),
[wire formats](./linker/FORMAT.md), [linker scripts](./linker/SCRIPT.md), and
[link pipeline](./linker/PIPELINE.md). The [compiler contract](./compiler/README.md)
documents the compiler's [object/linking integration](./compiler/docs/linking.md).
Structured loading is [software-defined](./vm/README.md#program-image-formats-and-loading);
do not assume the VM automatically loads the new executable format.

Other important root files:

| Path | Purpose |
|---|---|
| `encoding.txt` | Human-readable instruction encoding description and examples |
| `asmgrammar.txt` | Assembly grammar reference |
| `semantic rules.txt` | Assembly semantic constraints |
| `config.vconf` | VM memory, clock, BIOS, entrypoint, display, and timer configuration |
| `bios.asm` | BIOS assembly source |
| `bios.tky` | BIOS image consumed by the current config |
| `bios_dis.asm`, `bios_symbols.txt` | Disassembly and symbol-list artifacts; may represent a different BIOS build |
| `Makefile` | VM, assembler, compiler and release/debug linker targets; release linker builds create a root shortcut |
| `make_bios_rom.py` | Writes a 0xFFFF-byte image filled with `0x01`; does not assemble BIOS source |

## Architecture and data flow

```mermaid
flowchart LR
    SRC[".asm source"] --> PRE["Preprocess"] --> LEX["Tokenizer / lexer"] --> PARSE["Parser / AST"]
    PARSE --> SEM["Semantic analysis"] --> LAYOUT["Symbol and length layout"] --> GEN["Code generation"]
    GEN --> OBJ["Default .tkyo object"] --> LINK["tkld and optional script"] --> EXE["Structured .tky"]
    GEN --> FLAT["Explicit --flat image"]
    LINK --> FLATLINK["Explicit --flatten image"]
    EXE -.-> SOFT["Software-defined loader; not installed in VM"]
    FLAT --> LOAD["Existing raw-copy loading"] --> MEM["RAM / BIOS ROM / framebuffer"]
    FLATLINK --> LOAD
    MEM <--> CPU["CPU"]
    CPU <--> IC["Interrupt controller"]
    MEM <--> FB["Framebuffer"] --> DISP["Raylib display thread"]
```

The assembler is under `assembler/headers` and `assembler/srcs`. Its main stages are in `assembler/srcs/LexicalAnalyzer`, `assembler/srcs/Parser`, and `assembler/srcs/Parser/Visitors`. The VM's CPU, memory, and VM integration are under `vm/srcs/CPU`, `vm/srcs/Memory`, and `vm/srcs/VM`; public interfaces are in `vm/headers`.

## VM initialization and execution

### Initialization

The normal VM initialization path is:

1. `launch.c` or the shell reads `config.vconf` via `vm_get_settings` and applies it with `vm_set_settings`.
2. `vm_init` creates/resets the CPU and instruction dispatch table.
3. It allocates RAM, BIOS ROM, and framebuffer via `mem_init`.
4. It loads the configured BIOS image into ROM using `load_BIOS_img`.
5. It initializes the interrupt controller and starts the Raylib display update thread.
6. `vm_boot_sequence` sets `PC` to the configured entrypoint, marks the CPU running, and calls `CPU_run`.

`vm_init_nomem` exists as a CPU-only initialization path. `vm_runf` loads an executable containing 33 bytes of metadata, whereas `vm_load_binary_file` loads a flat image into RAM at an explicit address. The BIOS image is loaded separately into ROM.

### Memory map

| Region | Address / size | Notes |
|---|---|---|
| RAM | Configured size; defaults to 10 MiB | General RAM access |
| BIOS ROM | `0xF9C00000`–`0xF9C0FFFF` | Normal memory dispatch reads it and disallows writes |
| Framebuffer | Starts `0xF9D10000`, size `0x500000` | Mutex-protected reads/writes; displayed by another thread |

Memory helper functions read and write multi-byte values in **big-endian** order. Review bounds checks before changing them: RAM and BIOS validity predicates use `addr <= size`, even though a byte array's highest valid index is normally `size - 1`. BIOS constants also define `BIOS_SIZE` as `0xFFFF` while the inclusive documented address interval contains `0x10000` bytes.

### Fetch/decode/execute and PC behavior

`CPU_run` repeatedly reads the opcode at `PC`, dispatches through a 256-entry function table, then checks for a pending enabled interrupt. Operand-bearing handlers call CPU helpers to read the operand-type byte and conditionally read register selectors, memory metadata, displacement, immediate, and symbol bytes. `CPU_exec_ins` advances `PC` after the handler and increments the cycle counter. `CPU_step` also applies configured per-cycle delay.

All functions whose names start with `CPU_` are defined in
[CPU.c](vm/srcs/CPU/CPU.c), declared in [CPU.h](vm/headers/CPU/CPU.h), and have
external linkage (no `static`). Instruction handlers remain in
[instruction_set.c](vm/srcs/CPU/instruction_set.c) and call those shared helpers.

The PC convention is important: during an instruction, `PC` points at the opcode; operand reads advance it. The execution loop performs a final increment after the handler. Branch/call helpers therefore set `PC` to `target - 1`, allowing that final increment to land on the target. Interrupt return and hardware-interrupt handling include extra compensation for the same convention. Preserve this model consistently when changing instruction handlers.

When `hlt` is executed, the CPU spins on its atomic `CPU_HALTED` field without simulating guest cycles. Eligible hardware interrupts clear that field through the existing interrupt-controller wakeup rules. On wakeup, CPU pacing is rebased to the current host time before returning to `interrupt_handler`, preventing a catch-up burst. The interrupt line is serviced only when the CPU interrupt-enable flag is set. Interrupt entry pushes return PC, CS, and guest register flags, then loads the handler address from `IVTR + vector * 4`. `iret` pops those values back.

VM initialization starts a monotonic clock sampler (`QueryPerformanceCounter` on Windows, `CLOCK_MONOTONIC` on Linux), with a nominal 1 ms sampling wait and a mutex-protected nanosecond getter. A separate timer worker waits for samples and enqueues vector `0x20` at absolute real-time deadlines, independent of CPU cycles or frequency. Overdue periods coalesce into one interrupt per check while preserving the original deadline grid. `timerms` is real milliseconds; the legacy `timerspeedup` setting multiplies the interval, so values greater than one slow ticks. Timer delivery is armed only during `CPU_run`; shutdown joins both workers. CPU pacing retains its direct high-resolution deadline clock. Host scheduling can delay delivery; nanosecond units do not imply nanosecond timer resolution. Run `make test_vm_timing` for headless deadline, timer independence, hardware wakeup, halt-cycle-count, and lifecycle checks.

### Registers and flags

The register file is a C union exposing byte, 16-bit word, and 32-bit dword views. It contains six general-purpose register groups `A` through `F`, plus `PC`, `SI`, `DI`, `SP`, `BP`, `CS`, `SS`, `DS`, and `IVTR`. The assembly aliases include low/high byte names (`al`/`ah`), 16-bit names (`ax`), and 32-bit names (`eax`); equivalent groups exist for B–F. Arithmetic/control flags are zero, negative, carry, overflow, interrupt-enable, and trace.

## ISA and binary encoding

The opcode list is in `shared/ISA_encoding_info.h`; `assembler/srcs/ArchInfo.cpp` maps assembly mnemonics to opcode bytes, including the alias `mov` for `set`. The ISA includes data movement, arithmetic, bitwise operations, comparisons, stack operations, conditional branches and calls, flag set/clear operations, interrupts, string/output operations, and halt.

Operand-bearing instruction bytes generally follow this shape:

```text
opcode
[operand types]
[register selectors]
[memory descriptor]
[signed 32-bit displacement]
[immediate]
[32-bit symbol/address]
```

- Operand-type byte: source (3 bits), destination (3 bits), memory scale (2 bits).
- Operand types distinguish 8/16/32-bit registers and memory, number, and unknown/symbol.
- Register selector byte is present if either operand is a register.
- Memory descriptor records address-register presence, displacement presence, a 3-bit index, and a 3-bit base.
- Address expression: `base + (index * scale) + displacement`.
- Legal scale values: 1, 2, or 4. At most one base and one index register are accepted.
- Multi-byte encoded values are big-endian. Displacements are signed 32-bit; symbols are 32-bit.
- One-operand immediates occupy 32 bits. In two-operand instructions, immediate width follows the destination width. The source cannot be wider than the destination when both widths are explicit.

The ISA is intentionally custom despite its x86-like register names and memory addressing syntax. It has six general-purpose register groups, including `EEX` and `EFX`, and a custom opcode/interrupt model. Do not assume x86 machine-code compatibility.

Several declared opcodes have empty or incomplete C handlers at the time of inspection: `_len`, `_str`, `_inps`, `_lenw`, and `_end`. The opcode list therefore represents more functionality than the runtime currently implements.

## Assembler pipeline

`Assembler::assembleSource` reads source, strips an optional UTF-8 BOM, preprocesses and tokenizes it, parses to AST, runs `AssemblerPipeline`, checks the optional maximum output size, then writes a TKYO object by default or flat bytes when explicitly requested. The compiler's embedded assembler produces v2 objects in memory for internal linking.

```mermaid
flowchart TD
    A["Source read"] --> B["Preprocess: comments, defines, literals"]
    B --> C["Tokenize"] --> D["Parse lines and expressions"]
    D --> E["SemanticAnalysisVisitor"]
    E --> F["SymbolLengthVisitor: iterative layout"]
    F --> G["CodeGenerationVisitor"]
    G --> R["Relocation records and object serialization"] --> H["TKYO object"]
    G --> I["Explicit flat output bytes"]
```

`AsmContext` carries symbols, section/program offsets, per-node addresses and
lengths, and generated bytes through all visitors. Semantic analysis checks
instruction arity, operand combinations and sizes, and decomposes memory
expressions. Layout iterates up to 32 passes for forward references, followed by
resolved validation. Flat output starts at its first emitted address without a
prefix from address zero. Object output serializes program sections, symbols,
strings and explicit-addend relocations instead of choosing final guest addresses.

In object mode, `AsmContext` additionally carries section-local cursors, linkage,
symbol ownership and explicit-addend relocation fields. `global` exports and
`extern` imports symbols. `org` retains provisional assembly-time layout and warns
that the linker chooses final addresses; symbol values remain section-relative.
`RelocationExpressionVisitor` reduces supported symbolic expressions. The linker
uses separate settings, selection, placement, expression and assertion visitors.

The assembler CLI also supports listings, symbol maps, `--max`, external/inline
symbol definitions and three-format disassembly. Flat binaries do not store their
`org` base; disassembly infers it where possible or accepts `--base`. Disassembly
uses addressed section/symbol headings, symbol-relative instruction rows, six-space
nesting and instruction-before-hex columns. Data is shown once as inferred
directives, with at most six numeric elements per row. See the dedicated manuals
above rather than assuming the legacy flat-only output description applies to objects.

## Custom assembly language rules

The language is line-oriented. It supports:

- Instructions with zero, one, or two comma-separated operands.
- Labels/declarations, `equ`, `org`, `section`, and `times`.
- Data: `defb`, `defw`, `defdw`; reserved storage: `resb`, `resw`, `resdw`.
- Sized memory operands: `byte[...]`, `word[...]`, `dword[...]`; unsized memory defaults to dword.
- Arithmetic expressions with unary `+`/`-`, `*`, `/`, `+`, and `-`, with conventional multiplication-before-addition precedence.
- `$` for program offset and `$$` for section offset.
- Quoted strings in data declarations; strings emit one Unicode code point per element at the directive width.
- Semicolon comments and `define NAME value` macro declarations.

Registers are not allowed in ordinary arithmetic expressions. In memory expressions, registers must be permitted base/index terms; a register cannot be subtracted. Only one displacement expression is effectively supported by the encoding. A direct symbol cannot be an instruction destination; use sized memory syntax for a memory destination. Instructions support at most one memory operand, at most one direct symbol, and at most one immediate expression.

Implementation/documentation discrepancy: source preprocessing converts hexadecimal and binary literals (and single-character literals) into decimal text. The tokenizer then recognizes decimal digits. The assembler README documents octal forms for external `--define` values, but source-level octal literal support was not evident in the preprocessor/tokenizer.

## BIOS source and status

`bios.asm` sets `org 0xF9C00000`, defines BIOS constants and memory regions, initializes a stack, installs IVT entries, prints startup messages, enables interrupts, halts, calls a bootloader at `0x2800`, then prints a finish message and executes `ext` if control returns. BIOS helpers include string printing, pixel/character drawing, alphabetic and case conversion, string length, and integer parsing. BIOS interrupt sections include exception handlers, IO and disk dispatch, a test interrupt, a timer tick, and an invalid-interrupt handler. The data section includes cursor state, keyboard/text buffer pointers, messages, font glyphs, and an ASCII glyph map.

Known incomplete areas/dependencies:

- `chrout` and `chrin` return immediately.
- Disk services `dskstat` and `rdsect` return immediately.
- Many IVT slots are zero.
- The source calls a bootloader at `0x2800`; no bootloader source was found in the repository listing.
- Some referenced ISA operations have empty C handlers (see above).
- `make_bios_rom.py` creates a 0xFFFF-byte `0x01` filler image; it does not assemble `bios.asm`.
- The Makefile has no explicit BIOS assembly target.
- At inspection, `bios.tky` was 5,252 bytes, while `bios_dis.asm` showed different opening code and symbol addresses from the current `bios.asm`; the relationship among these generated artifacts is therefore unclear.

Treat the BIOS assembly source as a partially implemented BIOS, and verify which binary is intended for boot before relying on runtime behavior.

## Noteworthy design decisions and cautions

- **Shared opcode source:** the VM and assembler include the same opcode/encoding header, helping avoid opcode-number drift.
- **Custom ISA with familiar syntax:** x86-like names/addressing are used without x86 compatibility; keep that distinction explicit.
- **Big-endian architecture:** assembler emission and VM memory helpers agree on big-endian values.
- **Variable-length instructions:** compact encodings depend on assembler/VM agreement about optional metadata bytes.
- **Iterative assembler layout:** supports forward references and symbol-dependent addresses before generation.
- **PC compensation convention:** `target - 1` is part of the execution model and affects branches, calls, and interrupts.
- **BIOS build reproducibility:** source, image, disassembly, symbol map, and Makefile do not currently establish one obvious reproducible build chain.
- **Potential boundary issue:** RAM/ROM address validity includes `size`; review before modifying memory access.
- **Display/VM coupling:** `vm_init` creates a GUI display thread, so initialization is not purely headless even though console/shell paths exist.

## Workspace inspection note

At the time this context was prepared (2026-11-05), `git status --short` showed `bios.asm` and `bios.tky` as modified. Those were pre-existing workspace changes and were not altered while creating this document. Inspect their diffs before treating them as the repository baseline.

No builds, tests, or execution were performed for this report; it is based on source inspection.


## TKYC frontend (2026-11)

TKYC supports C-style `sizeof(type)` and `sizeof expression`. Semantic analysis
checks the operand and computes a `uint32` byte count using the existing target
storage layout. IR/static-data emission uses that constant without visiting the
operand, so calls, updates, string allocation and temporary objects under `sizeof`
have no runtime effects. Arrays keep their bounds and string literals include
their terminator; adjusted array parameters and pointers measure four bytes.
Explicit array bounds needing type/name resolution are retained in
`Type::boundExpression` and completed semantically; this does not add variable
arrays. Forward global types are published before resolving these bounds, and
cyclic object/bound dependencies are diagnosed. No ISA, assembler encoding or
interrupt frame changes are needed.

The repository now also contains the C++17 compiler frontend in [compiler/](compiler/README.md).
It accepts raw TKYC source, preprocesses macros/comments, tokenizes, parses scoped ASTs,
runs semantic/symbol-layout visitors, and produces typed TKY IR. Build it with
`make build_comp` or `make build_comp_dbg`; run `make test_compiler` for
frontend checks. `build_asm`/`build_asm_dbg` build the assembler; the older
`build_compiler`/`build_compiler_dbg` names remain compiler aliases. Release compiler
builds also create a root-level `tkyc.exe` hard link refreshed on every release
build (a `tkyc` symbolic link on Linux).
The compiler executable is `tkyc`; the assembler is `tkasm`. Normal compilation
writes assembled TKY bytecode to `-o`, or source.tky without it. `-S`/`--emit-asm`
retain assembly text output; `--emit-ir` prints IR.
No main function or entry point is required. Code-dependent addresses remain relocatable, and the IR
preserves ordered layout constraints rather than estimating machine-code sizes.


### Compiler frame layout

The compiler pipeline now runs `FrameLayoutPass` after IR generation. Per-function
ABI records are in `CompilerContext::frames`; inspect them with `tkyc --frames`.
Arguments are pushed left to right in four-byte scalar slots or padded struct-copy
slots. Saved bp is at bp+0, return address at bp+4, and the last explicit argument
at bp+8. Scalars return in eax; structs return through a caller-owned hidden buffer
pointer pushed first. Callees preserve working registers other than eax and keep
fixed local/temporary storage below bp. Outgoing arguments are caller-cleaned.
The default register-save set is conservative and can be refined after lowering.
Use `make test_frame_layout` or `make test_compiler` to validate this pass. See
[compiler/docs/frame-layout.md](compiler/docs/frame-layout.md) for the complete
contract, overflow checks, and links to the initial assembly-lowering pass.


### Compiler assembly lowering

The compiler exposes `--emit-asm` and `AssemblyLoweringPass`. Object-mode CLI
translations are sectioned and relocatable; the legacy Full API retains flat
source-order assembly. See [assembly-lowering.md](compiler/docs/assembly-lowering.md)
and [linking.md](compiler/docs/linking.md).
It consumes the frame metadata, spills SSA values, emits prologues/epilogues,
scalar calls/returns and cleanup, integer arithmetic/comparisons/branches, scalar
global initialization, and ordered directives. TKY_Fn_fn_name/TKY_Fn_Bn/source/return
labels separate namespaces in the legacy API. CLI globals are emitted in their
selected program sections. There is no generated initializer function; nonconstant
global initializers receive a source diagnostic. No startup or runtime initializer
is synthesized. Normal CLI compilation assembles
each unit to an object in memory and links a structured executable, with `__entry`
or linker metadata selecting its entry. Public names use stable TKY_FN_/TKY_G_
mangling, and LOCAL symbols isolate private definitions. O1 optimization remains
enabled by default.
`make test_assembly_lowering` checks API behavior;
`make test_lowering_vm` compiles, assembles and executes the production CPU headlessly,
checking results and preserved SP/BP/working registers. The assembler now rejects
overlapping emitted ranges and ignores zero-byte reservations when establishing
the image base; backward disjoint ranges remain valid.

Assembly instruction selection now distinguishes immediates, spilled values and
object addresses. Scalar initializers use direct sized memory/immediate moves;
frame/global loads, memory/immediate comparisons, arithmetic source operands,
pushes and direct/indirect calls use native operand forms. Memory-to-memory
operations still stage one operand. Adjacent same-line load/update/store sequences
can select memory arithmetic or inc/dec, preserving any live prefix/postfix values.
Single-use adjacent field/element addresses select displacements/scaled indexing
where encodable; single-use adjacent 32-bit loads from fixed addresses can feed
their consumer without an extra spill/reload. Signed byte/word loads use movsx; sized stores truncate naturally,
and bool canonicalization remains explicit. IR and frame layouts are unchanged;
constant folding and general optimization remain deferred. Operand selection and
alias/evaluation-order regressions run in the existing lowering test targets.

### Stack-based storage and scratch-register planning

The baseline keeps all local objects and materialized expression values in dedicated
BP-relative stack slots; no register caching or lifetime-based slot reuse is added.
Assembly lowering now builds a per-function plan using typed symbolic frame
references, records scratch writes, finalizes frames with the actual save set, and
then renders assembly. Scratch requests select the next available compatible
register in order EAX, EBX, ECX, EDX, EEX, EFX, SI, DI. Partial aliases share a full
register's busy/write state. Address base/index restrictions are respected; state
is released between selected operations and after pushing individual arguments.
BP is always saved, EAX is caller-clobbered even for void calls, and only other
modified working registers are preserved. Values surviving calls stay in stack slots.

Finalized parameter objects live at positive incoming payload offsets (byte lane
slot+3, word lane slot+2 on the big-endian target), not in negative parameter copies.
The frontend IR's entry binding stores are consumed during planning. Parameter
reads re-extend typed payloads, preserving correctness after address-based writes.
Locals and temporaries live below saved registers at distinct negative offsets;
shadowed declarations never share slots. Prologue allocation reserves the entire
fixed frame once, while initializers execute at their source declaration, including
inside loops. AssemblyLoweringPass updates context.frames on success and preserves
both original frames and output on failure. --frames now runs machine planning and
reports final layouts after assembly planning; standalone FrameLayoutPass
retains its provisional compatibility defaults. See
[assembly lowering](compiler/docs/assembly-lowering.md) and
[frame layout](compiler/docs/frame-layout.md) for API and representation details.

Call selection now forwards single-use local/parameter loads to outgoing arguments
across proven read-only operations in the same basic block. Writes, zeroing, calls,
unknown/dynamic loads and unknown effects stop forwarding; earlier snapshots survive
side-effecting later arguments. Narrow forwarded arguments are extended/normalized
before full-dword pushes. A single-use scalar call result stored immediately to the
same type writes EAX/AX/AL directly to its destination, preserving pre-call pointer
snapshots for indirect stores. Shared results and explicit intervening conversions
retain independent storage. Typed frame references identify materialized temporaries;
FrameLayoutOptions.materializedValues omits other SSA slots while keeping all declared
locals, shadowed objects and specialized backing storage. IR is unchanged and reruns
work after slots disappear. This adds no lifetime-based sharing or register caching.

Float32 lowering now emits binary32 literal bit immediates, scalar memory/ABI
transfers, FADD/FSUB/FMUL/FDIV, sign-bit negation, NaN-aware FCMP/parity comparisons,
truth tests and bool casts. CTF converts canonical signed int32 and signed/unsigned
narrow values; CTI checks/truncates to int32 before existing integer narrowing.
Full uint32/float32 conversions now use dedicated checked bit/integer sequences;
direct float/address casts receive explicit diagnostics, as C does not define them.
Source % remains integer-only; typed floating remainder IR selects FMOD. A shared
from_chars decoder validates nearest-even literals independently of host rounding
and locale, including representable subnormals. Float ++/-- IR uses 1.0 rather
than integer bit pattern 1. Float operations/conversions close call-forwarding
windows. No arithmetic folding, register caching or slot reuse is introduced.
Compiler integration tests execute float ABI, arrays, globals, scopes, rounding,
signed zeros, quiet ordered/unordered comparisons, sticky status and conversion
traps through the production assembler/CPU. See
[float lowering](compiler/docs/assembly-lowering.md#float32-lowering) and
[float example](compiler/examples/float32_calls.tkyc).

### Complete baseline translation

All instruction kinds generated by the checked TKYC frontend now lower to TKY.
Phi incoming edges are validated and receive explicit edge labels; parallel copies
use a frame scratch object to break scalar/aggregate cycles. Aggregate SSA values
retain independent snapshots; byte loops implement packed copies, by-value
arguments, hidden-buffer struct returns, field extraction, array materialization
and terminated string copies. Scalar and aggregate callbacks share the agreed ABI.
Signed division/remainder use unsigned magnitudes and restore signs; signed right
shift fills with the sign, and pointer differences divide the signed byte distance
by the element stride. UINT32-to-float handles all values with nearest-even
rounding; float-to-UINT32 checks the truncated range and traps invalid inputs.
Conversion traps use CTI in a scratch register; EXCEP only reads the exception
code and is unchanged. Unreachable IR uses reserved opcode 0xfe to raise invalid
operation, rather than misusing EXCEP.

StaticData forms constant scalar/aggregate initializers, defaults, strings and
symbolic pointer/function relocations at source definitions. Other bytes are zero.
This is required object data formation, not an optimization pass. Global initializers
requiring execution are source errors. Large arrays with constant defaults are
formed statically too; there is no generated initializer or startup routine.
Source definitions/directives stay interleaved; generated helpers/literal pools
follow the layout stream. The assembler expression evaluator now supports C
precedence for remainder, shifts, bitwise, comparisons and logical operators so
deferred directives resolve at exact code addresses; machine encoding is unchanged.
Default CLI output is assembled TKY bytecode; -S/--emit-asm retain assembly-only output. No main/entry
point or startup is generated. The target remains the existing TKYC grammar and
custom 32-bit big-endian ABI, not all GCC language extensions. See
[complete_program.tkyc](compiler/examples/complete_program.tkyc) and the production
compiler/assembler/CPU tests, including critical-edge phi cycles and trap paths.

The normal CLI now assembles generated text directly through Assembler::assembleText
and writes a flat executable to -o, or a .tky sibling of the source by default.
An isolated Driver translation unit links assembler objects using assembler-first
include paths; the frontend/test sources keep compiler-first paths. The compiler
executable is self-contained (no tkasm process, PATH lookup or intermediate files).
Old --emit-asm/-S, --emit-ir, --check, --tokens, --symbols and --frames behavior is
retained, including text output via -o. No entrypoint/startup is added. The original
assembleSource API/standalone assembler CLI preserve their return-code behavior;
assembleText distinguishes output I/O failures so the compiler can return code 2.


### Comma-separated compiler declarations

TKYC accepts `int x, y, z;` and independent optional initializers such as
`int x=10, y=20, z=30;` in global/local declarations, struct fields and `for`
initializers. The complete leading type applies to every declarator, including
pointer/array suffixes. The parser produces individual Variable nodes in the
original enclosing scope and source order. A multi-variable `for` initializer
uses a sequencing Block with the existing for-scope ID, adding no lexical scope.
Semantic analysis, layout and IR visitors therefore retain independent symbols,
addresses/stack slots and initializers; later local declarators see earlier ones.
Both grammar files and [compiler/README.md](compiler/README.md) describe the rule.


### Inferred array declaration bounds

Stored array declarations can omit their outer bound when a nonempty initializer
list supplies the element count: `uint32[] x={10,20,30};` is `uint32[3]`.
Character string initializers infer their byte length plus the terminator.
`CompilerContext::resolveObjectType` completes these types before global storage
layout, local frame allocation, or struct field layout. Each comma declarator
infers independently. Inner bounds remain explicit; missing/empty or uninferable
initializers still reject unsized storage. Array parameter decay is unchanged.
Frontend and production assembler/VM integration tests cover these declarations.

### Struct initializers and compound literals

The compiler accepts C struct compound literals `(timer){func, deadline}` and
`(struct timer){func, deadline}`, including address-of, member selection, by-value
arguments/returns, and constant global formation. It also contextually types bare
lists in simple struct assignments (`timers[i++]={func, deadline}`), a TKYC
extension; strict C requires the compound literal. A pointer cast still produces
an inline array pointer, not a struct value. Tagged struct types are accepted in
type positions and definitions accept an optional trailing semicolon.

Aggregate lists support brace elision, chained member/index designators, positional
continuation, and later overrides. Semantic analysis normalizes lists into sparse,
indexed trees, with a base initializer when a later designator updates part of a
previously initialized whole struct. Shared [initializer helpers](compiler/headers/Parser/Initializers.hpp)
keep array bound inference consistent with subobject traversal. Declared global
types and function signatures are indexed before field layout, so inferred arrays
of struct copies also work in field defaults and with forward references. Existing `{0}`
zeroing and omitted-field defaults remain language extensions. Struct assignment
uses a temporary before storing so overlapping RHS reads retain their old values.
Automatic compound objects use entry-block allocations initialized at evaluation;
file-scope addressed literals become anonymous static globals emitted after the
ordered source definitions. See [struct_initializers.tkyc](compiler/examples/struct_initializers.tkyc).

### Inline array arguments and narrow integer element lowering

Typed calls accept contextual brace arrays such as `func(50, {50,60,70})` for
`func(int32, int32[5])`. Signature.parameterDeclarations retains original bounds
beside decayed ABI parameter types. The array is int32[5], zero/default initializes
omitted elements, and rejects excess or incompatible elements. Raw callbacks must
use an explicit concrete pointer cast, e.g. `(int8*){50,60,70}`; bare raw braces,
scalar casts and void-element array literals fail. Cast pointer elements must match
typed signatures; matching casts retain fixed signature bounds. Pointer and
unsized-array contexts infer the element count. The IR hoists one alloca per
literal into the caller entry, initializes it at evaluation, and passes its pointer.
Storage lives until caller return and is reused when that expression is evaluated
again, preventing loop-driven stack growth. Narrow integer/bool loads, stores,
casts and ABI normalization are now lowered with existing ISA operations so raw
byte/word arrays execute correctly. See [inline_arrays.tkyc](compiler/examples/inline_arrays.tkyc).


## Sign extension and numeric conversion instructions

`movsx` (0x55) now enforces byte-to-word/dword and word-to-dword widening with
explicit register/memory widths. `ctf` (0x56) converts signed int32 to binary32
using round-to-nearest, ties-to-even; `cti` (0x0B) converts binary32 to signed int32
using truncation toward zero. Both convert a writable 32-bit operand in place.
Successful operations preserve flags; invalid float-to-int conversions raise
exception code 0x02 without writing a converted value. Assembler validation and
unary `ctf` disassembly match the VM. See [conversion rules](vm/docs/conversions.md)
and `make test_vm_conversions` for production CPU and assembler coverage.


## Binary32 arithmetic instructions

`fadd`, `fsub`, `fmul`, `fdiv`, and `fmod` occupy opcodes 0x57 through 0x5B.
They operate on 32-bit binary32 bit patterns, preserve CPU flags, round to nearest
with ties to even, support gradual underflow, and canonicalize NaNs to 0x7fc00000.
`fmod` uses the C truncating-quotient remainder rule. C float operators/fmodf run
inside a saved host floating-point environment; SSE control bits are explicitly
normalized/restored to account for MinGW fenv behavior. See
[float arithmetic](vm/docs/float-arithmetic.md) and `make test_vm_floats`.


## Float comparisons and sticky status

The register file uses `rflags` for regular flags and `fflags` for sticky FP status.
`fcmp` (0x5C) reads binary32 operands and sets Z/C/P as equal=100, less=010,
greater=000, unordered=111 (columns Z/C/P), clearing N/O and preserving I/T.
Both zero signs compare equal; all NaN comparisons are quiet and leave FP status
unchanged. Parity branches are described below. Arithmetic accumulates invalid,
divide-by-zero, overflow, underflow and inexact in bits 0..4 of `fflags` without
changing regular flags. `getf register32` (0x5D) reads the status non-destructively;
`clrf` (0x5E) clears it without changing regular flags. Creation/reset clear both
flag bytes. Register byte views now cover the full 64-byte backing store, keeping
EXPREG/rflags/fflags at offsets 60/61/62. Conversion and interrupt behavior remains
as documented in [float arithmetic](vm/docs/float-arithmetic.md).


## Parity conditional transfers

`jp` (0x5F), `jnp` (0x60), `calp` (0x61), and `calnp` (0x62) test the existing P
flag and its inverse. They use the normal single-target encoding and shared
CPU conditional-transfer helper, preserve both flag registers, consume skipped
operands completely, and push a return address only for taken calls. Assembler
and disassembler classification includes these instructions and their symbolic
control-flow targets. `make test_vm_floats` covers exhaustive regular-flag
combinations and all target forms, plus NaN-based assembled branches/calls.

## Compiler inline assembly

TKYC supports file-scope and function-local MSVC-style `__asm` blocks and single-line statements
using the native TKY ISA. See [inline-assembly.md](compiler/docs/inline-assembly.md)
for syntax and ABI restrictions and
[inline_assembly.tkyc](compiler/examples/inline_assembly.tkyc) for an example.
Tokenizer assembly-line tokens bypass C lexing. Semantic analysis binds names
with normal lexical visibility, then IR retains an opaque side-effecting `asm`
region. Lowering renders typed frame references only after final register saves
and incoming-parameter bindings are known, preserving source instruction order.
Functions containing assembly conservatively save all ABI working registers
except EAX. TKY byte/word/dword memory sizes, byte offsets, .name labels,
`&name` address operands and native `la` are supported. Automatic object addresses
resolve after final frame layout. MASM LEA/PTR/OFFSET forms are rejected. Assembly calls manage
their own ABI arguments/cleanup; function-local ret/iret are rejected in favor of C return.
Regression coverage is in the existing compiler and headless VM test targets.

File-scope assembly is carried in structured IR layout events and emitted directly
in source order, with no frame, saves, alignment padding or compiler stack access.
It can establish SP/BP before calling compiled code. Global ret/iret are permitted;
each region's labels remain private. Following addresses stay relocatable until
an independent ADDRESS directive. See
[freestanding_startup.tkyc](compiler/examples/freestanding_startup.tkyc).

## Compiler const qualification

Types carry const at each pointer/value level; array qualification applies to
elements. Semantic checks reject writes through qualified lvalues, qualification
discarding implicit pointer conversions, unsafe deep-pointer qualification, and
whole-struct assignment when any contained member is const. Member access
propagates struct qualification; initialization and value copies remain valid.
Function signature compatibility ignores outer parameter qualifiers. Explicit
casts may remove const; const objects remain ordinary storage rather than integer
constant expressions. Backend operation tags omit qualifiers because representation
and ABI are unchanged. See [const.md](compiler/docs/const.md) for the contract.

## Compiler global constant dependencies

Static data formation now resolves global initializer dependencies, including
forward references, scalar conversions, aggregate copies/subobject reads and
known pointers into static storage. Each object is evaluated once per compilation;
active dependency re-entry detects cycles. Zero-filled bytes and big-endian
storage reads match the VM. Symbolic addresses stay relocatable through assembly.
Calls, assignments, updates and unknown memory reads remain semantic errors;
there is no generated initialization function. Initializers snapshot the initial
stored values, regardless of later runtime writes. Executable pointer arithmetic
is unchanged and still uses element strides; cast pointers to uint32 for byte
address arithmetic. This supersedes the earlier blanket rejection of global reads.

Integer literals accept binary prefixes `0b` and `0B`, in addition to decimal
and hexadecimal notation. After comment removal and macro expansion, preprocessing
validates prefixed literals and replaces them with their decimal equivalent,
including inline assembly. Missing/invalid digits, suffixes and values exceeding
32 bits are preprocessor diagnostics. Strings and identifiers are protected;
original source locations survive replacements. The tokenizer,
constant evaluator and backend consume decimal integer text. Values work in
global/static expressions, array bounds, directives, case labels and executable IR.

Single-byte character literals also normalize to decimal integer text in the
preprocessor, including in macros and inline assembly: `'a'` is 97 and `'-'` is
45. Simple C escapes, up to three octal digits and hexadecimal escapes are
supported with unsigned byte values 0..255. Empty, multiple-byte, malformed and
unterminated character literals are preprocessing errors. Comment removal and
macro expansion respect both quote kinds; replacements retain source coordinates
and cannot merge neighboring tokens. Strings keep their existing semantics.

For loops retain C's three-clause evaluation order and support omitted clauses.
TKYC additionally accepts `for(condition; updates)` as shorthand for
`for(; condition; updates)`, including `int i=0; for(i<10; i++);`. Parsing maps
both forms onto the same initializer/condition/updates AST, so semantic checks,
scope handling, IR generation and lowering share the existing loop pipeline.
Declarations in the initializer still require the three-clause form.

## Compiler instruction optimization and dead values

Comparison and boolean selection also removes repeated truth evaluation. Adjacent
single-use comparison/truth/negation/bool-cast chains can carry a predicate in CPU
flags directly into a branch. Logical negation reverses both the ordered predicate
and its explicit float unordered outcome. Canonical boolean values materialize
once when required; stores and returns avoid redundant boolean normalization.
Bool loads retain normalization of arbitrary nonzero memory bytes. Shared results,
effects and block boundaries prevent flag forwarding. IR stays unchanged.

Assembly planning computes SSA liveness from effects and control flow, removing
unused pure scalar computations and phi cycles transitively without rewriting IR.
Calls, memory reads/writes, inline assembly, divide/remainder traps, checked numeric
conversions and floating arithmetic retain their source effects. Eligible adjacent
single-use scalar chains stay in EAX within a basic block and source line; integer
literal casts select canonical immediates. Symbol-address casts with required homes
use `la dword[bp - offset], symbol` directly. Shared values and values needed across
barriers retain independent storage. Final frame layout omits unused phi homes and
phi scratch unless edge-copy scheduling references it. No general register allocation,
stack-slot sharing, dead-store elimination or control-flow elimination is introduced.
This supersedes the earlier notes that all expression values spill or that no
register caching/dead-code elimination exists. See
[assembly lowering](compiler/docs/assembly-lowering.md#value-liveness-and-expression-chains).

## Language server snapshot and query performance

The stdio server retains each open root's analysis, diagnostics, source buffers,
dependency set (including missing imports), and navigation/query indices. Edits,
closes and all paths in watcher batches invalidate only roots using those paths.
Identical-text version updates reuse analysis while advancing diagnostic versions.
Imports are read once per refresh. Successful parses reuse the ordinary analysis
for completion/signature help; syntax/loading errors get a cached Query-mode
recovery compilation. Tokens and reference intervals are indexed per file, with
binary cursor lookup, cached canonical paths/descriptions and lazy semantic
context copies for expression queries. Release LSP builds use `-O2`.

`sizeof` uses frontend diagnostics and reports resolved byte counts in operator
hovers, including array bounds and signatures. Its operands retain navigation;
the operator has no declaration target. Macro spans and UTF-16 ranges are retained.
See [LSP documentation](compiler/lsp/README.md) and the separate
[latency benchmark](compiler/lsp/tests/benchmark.py).
