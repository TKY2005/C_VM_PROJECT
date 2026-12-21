# TKY assembler and disassembler

## Addressing model

Default object references are segmented-compatible SEGOFF32 relocations.
`--absolute` emits ABS32 instead. Raw `--flat` assembly remains absolute;
segmented raw output is produced by linking objects with `tkld --flatten`.
See [object-mode details](./OBJECTS.md#segmented-references) and the
[linker guide](../linker/README.md#addressing-models-current-default).


Assembler **2.1.0** targets the big-endian 32-bit TKY ISA. One invocation accepts
one assembly source. The default output is a **TKYO v2.0 relocatable object**;
`--flat` / `-f` selects the legacy headerless image. The standalone linker produces
structured executables from objects. No VM-resident structured-image loader has
been added.

The `entry symbol` directive designates a local or global code label as the
object's entry. It is object-only and does not export the label. Disassembly
accepts TKYO v1/v2 objects and prints `object entry symbol: name` (or `none`).

## Guides

- [Object-mode assembly, attributes, linkage, relocations and org](./OBJECTS.md)
- [Disassembly formats, addresses, indentation and data rendering](./DISASSEMBLY.md)
- [Object and executable binary specification](../linker/FORMAT.md)
- [Standalone linker usage and builds](../linker/README.md)
- [Linker script language](../linker/SCRIPT.md)
- [Link order, validation, placement and output pipeline](../linker/PIPELINE.md)

## Build

```sh
make build_asm
make build_asm_dbg
```

On Windows use `mingw32-make` instead of `make`. Release and debug executables are
placed in `bin/<platform>/release` and `bin/<platform>/debug`. The executable name
is `tkasm` (`tkasm.exe` on Windows); the debug name is `tkasm_dbg`. The aggregate
`build_all` / `build_dbg` targets also build the standalone linker and compiler.

## Command line

```sh
tkasm -v
tkasm source.asm -o output.tkyo
tkasm source.asm output.tkyo
tkasm --flat source.asm -o output.bin
tkasm --list source.asm -o output.tkyo
tkasm -ls source.asm -o output.tkyo
tkasm --max 64k source.asm -o output.tkyo
tkasm -D "{firmware: 0xF9C01234}" source.asm -o output.tkyo
tkasm --define "{symbols.txt, other_symbol: 0x1234}" source.asm -o output.tkyo
tkasm -d input.tkyo -o listing.txt
tkasm -d program.tky listing.txt
tkasm -d --base 0x2800 program.bin -o listing.txt
```

| Option | Behavior |
|---|---|
| `-v`, `--version` | Print assembler version and exit |
| `-h`, `--help` | Print usage |
| `-o path` | Select the output; a second positional path is also supported |
| `-f`, `--flat` | Select headerless assembly instead of object output |
| `-l`, `--list`, `--listing` | List source lines and emitted bytes |
| `-ls`, `--list s` | List provisional assembler symbols |
| `-D`, `--define` | Supply brace-enclosed absolute symbols and/or symbol files |
| `-m`, `--max` | Bound output size; optional `b`, `k`, `m`, `g` suffixes use powers of 1024 |
| `-d`, `--disassemble` | Detect and disassemble an object, executable or flat image |
| `--base address`, `--base=address` | Override the flat disassembly base; only valid with `-d` on flat input |

Default assembly output names are `out.tkyo` and, in flat mode, `out.tky`.
Disassembly requires a destination. Do not specify output both positionally and
with `-o`. An extension does not select an assembly mode. Existing flat-image build
commands must now pass `--flat`; compiler-driven assembly explicitly requests it.

`-D` entries use `name: unsigned_value`. An entry without a colon is a symbol-file
path, read as one definition per nonempty line. Values accept decimal, hexadecimal
`0x`, binary `0b`, octal `0o`, and leading-zero octal notation. Duplicate/invalid
entries are errors. These values are absolute, not section offsets. Symbol listing
lines use `name: 0xXXXXXXXX`; object-mode values are provisional, not linker output.
Use the linker map to inspect final addresses.

The output-size check and parse/semantic checks occur before opening the assembly
destination. Input/output aliases are rejected. Diagnostics include the source
location, source line and token where available. Parser and semantic diagnostics
are collected across source lines before failing.

## Parser and visitor pipeline

```text
source -> preprocessing/tokenization -> ParseResult
       -> linkage/origin declaration visitor
       -> SemanticAnalysisVisitor
       -> SymbolLengthVisitor (iterative layout)
       -> layout-expression validation visitor
       -> CodeGenerationVisitor
       -> object serialization, or flat bytes
```

`SemanticAnalysisVisitor` checks operands and normalizes memory expressions into
base, index, scale and displacement. `SymbolLengthVisitor` collects definitions,
tracks section-local cursors in object mode, and records per-node section/address/
length information. Layout repeats for up to 32 passes before a mandatory resolved
pass. `CodeGenerationVisitor` emits the existing ISA encoding and records address
fields needing relocation. `RelocationExpressionVisitor` reduces symbolic values
to constants or a single symbol plus an explicit addend.

All passes share a per-assembly `AsmContext`. Visitor interfaces use `std::any` as
before. Object bytes are serialized with the shared format helpers and validated
against the same structural rules as linker input. Future additions should extend
the AST/visitors rather than introduce a second independent assembly parser.

## Existing encoding and flat semantics

The ISA is unchanged: optional operand metadata, register selectors, memory info,
displacement and immediate/symbol fields follow [encoding.txt](../encoding.txt).
All multibyte values are emitted most-significant byte first. Memory expressions
accept base/index/scale/displacement terms in any order, subject to the existing
one-base, one-index, one-displacement rules; scale is 1, 2 or 4.

In explicit flat mode, output begins at the first emitted address, not address
zero. `org` retains absolute placement and fills internal gaps with zeros. Generated
ranges must not overlap; unused backward ranges remain valid. Zero-length
reservations emit nothing and do not establish an image base. Object-mode `org`
and section behavior are described in [OBJECTS.md](./OBJECTS.md).

Data strings encode one Unicode code point per element using their directive's
width (`defb`, `defw`, `defdw`) and big-endian order. A string in a `defb` directive
is not automatically a UTF-8 byte sequence for arbitrary non-ASCII characters.
Data declarations may span lines: a trailing comma continues the list, and the
directive may appear on its own line following the label.

Constant expressions support `+ - * / %`, shifts, bitwise `& ^ | ~`, comparisons,
and short-circuit `! && ||` with C precedence and 32-bit unsigned bit semantics.
Object relocatable expressions have the additional restrictions in
[OBJECTS.md](./OBJECTS.md#relocations-describe-references-not-definitions). Register
terms remain restricted to valid memory expressions. Provisional forward-reference
layout is followed by mandatory validation of divisors, shifts and resolved values.

## Checks

```sh
make test_object_linker
make test_disassembler
```

Use `mingw32-make` on Windows. The suites independently decode headers/tables,
exercise cross-object references, section placement and scripts, validate malformed
input rejection, and check disassembly text, numeric/string grouping and layout.

## Addressing-mode instructions

`smode` (`0x68`) and `amode` (`0x69`) take no operands and each emit exactly one
byte in flat and object output. Disassembly recognizes both without consuming
operand metadata. They request segmented/absolute addressing respectively;
the CPU commits the request on a subsequent jump. Neither instruction performs
the jump, changes the segment registers, or masks interrupts automatically.

## Integer extension and numeric conversions

`movsx` supports byte-to-word/dword and word-to-dword widening with explicitly
sized register/memory operands. Ordinary `mov` zero-extends narrower sources.
`ctf` (signed int32 to binary32) and `cti` (binary32 to signed int32) each convert
one 32-bit register or `dword` memory operand in place. Successful conversions
preserve flags. The assembler rejects other sizes and operand forms; the VM also
validates bytecode. See [conversion rules and examples](../vm/docs/conversions.md)
for rounding, truncation, and exception behavior. Run `make test_vm_conversions`
for assembler and production CPU checks.


## Binary32 arithmetic

`fadd`, `fsub`, `fmul`, `fdiv`, and `fmod` perform two-operand float arithmetic
in ordinary 32-bit registers or dword memory. Sources can also be raw immediate
bits or direct symbols (read as dwords). CPU flags are preserved; byte/word
operands are invalid. See [float arithmetic rules](../vm/docs/float-arithmetic.md)
for binary32 representation, remainder semantics, and special values.


`fcmp` reads two binary32 values and sets Z/C/P for greater, less, equal or
unordered results, clearing N/O and preserving control flags. `getf register32`
reads the separate sticky FP exception byte; operandless `clrf` clears it. These
status instructions preserve regular flags. See the
[comparison and status specification](../vm/docs/float-arithmetic.md) for masks,
NaN-sensitive unsigned branching, and software exception inspection.


`jp`/`jnp` jump when P is set/clear; `calp`/`calnp` are the corresponding
conditional calls. They accept one target operand and preserve both flag registers.
After `fcmp`, use `jp` to handle unordered/NaN before testing equality or less-than.
