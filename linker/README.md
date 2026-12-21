# TKY object assembler and standalone linker

## Addressing models (current default)

Structured **segmented** output is now the default. `--absolute` explicitly selects
legacy fixed-address linking; `--segmented` selects the default again. Container
selection is independent: `--flatten` emits a raw image in either model.

```sh
tkld kernel.tkyo --flatten -o kernel.tky -lj > kernel.layout.json
tkld program.tkyo -o program.tky
tkld bios.tkyo --absolute --flatten -o bios.tky
```

Executable sections form the CS group; every other allocated section forms the DS
group. The ABI requires **DS = SS**, with ordinary data pointers represented by
32-bit DS offsets and function pointers by CS offsets. The two layouts advance
independently, start at offset 16 by default (reserving null), and may overlap
numerically. `.data`, `.rodata`, and `.bss` share one DS layout, not separate bases.
`base = n` sets the initial offset of both groups (or the absolute origin in
absolute mode). `at(n)` is an offset in the selected output section's group.
An unqualified cursor assignment changes the most recently selected group's
cursor (initially CS); a qualified assignment selects its group explicitly.

Script addresses retain their segment identity. `stack_top = 0x1000 @ .data;`
qualifies offset 0x1000 as DS without adding `.data`'s start. `@` has lower
precedence than arithmetic. `addr`/`endof` and section symbols carry their group;
`sizeof` and literals are integers. Address-plus-integer preserves the group;
same-group address subtraction yields an integer; cross-group operations and
requalification are errors. Qualification requires an allocated output section.
Explicit integer entry values are interpreted as CS offsets; DS-qualified entry
values are rejected. Known empty sections can qualify values if retained by the
assembler; nonexistent sections cannot.

The assembler defaults to SEGOFF32 symbolic relocations. ABS32 keeps its absolute
meaning: segmented linking rejects ABS32 references to movable section symbols.
Reassemble those inputs without `--absolute`. SEGOFF32 can also be linked in the
single absolute address space. Numeric constants and absolute symbols remain
integers. Segmented code must explicitly select CS when reading inline code data.

Segmented flattening emits the CS image from offset zero, padding to DS alignment,
then the DS image from offset zero. All gaps and BSS become zero bytes. Neither
segment's leading gap is trimmed. Loading the full file at B requires CS=B and
DS=SS=B+data_file_offset; PC is the entry offset. Runtime stack/heap reservation is
software-defined and is not inferred. Absolute flattening retains its old behavior.

`-l` and `-lb` write one **64-byte TKYL v1 binary record** to stdout after successful
output writing; `-lj` selects JSON instead. No listing is emitted without one of
these flags. If flags are repeated, the last selects the encoding. Diagnostics
are stderr; `--map` also moves to stderr with any layout flag. Binary output has
no trailing newline and Windows stdout is explicitly set to binary mode. Use
binary-safe redirection (for example cmd.exe or a subprocess with a binary file
handle); older Windows PowerShell redirection may transcode native binary stdout.

JSON layout v1 contains addressing/container, file_size, load_alignment, and either
segmented entry_offset/code_memory_size/data_memory_size/ds_equals_ss, or absolute
entry_address/load_address/memory_size. data_file_offset is present for segmented
output and is null for structured files (their payloads are individually packed).
Both encodings come from the same metadata and never change the executable.
See the [binary record layout](./FORMAT.md#tkyl-layout-record-v1-64-bytes).
No disk IDs or disk locations are assigned by the linker.

```sh
tkld kernel.tkyo --flatten -o kernel.tky -lb > kernel.layout.bin
tkld kernel.tkyo --flatten -o kernel.tky -lj > kernel.layout.json
```

Final-layout integer symbols available to relocations and assertions:
`__data_file_offset`, `__code_memory_size`, `__data_memory_size`,
`__load_alignment` (segmented only), and `__entry_offset`. They cannot drive the
placement that computes them. These exact export names are reserved for the linker.
`__data_file_offset` describes the raw packed layout, even for structured linking.
The linker does not synthesize startup instructions, a loader, or disk images.

The historical examples below describe **absolute mode** unless stated otherwise;
add `--absolute` when reproducing their fixed-address layout.


## Documentation map

- [Assembly sections, attributes, linkage and relocatable expressions](../assembler/OBJECTS.md)
- [Exact object/executable layouts and identifiers](./FORMAT.md)
- [Complete linker script syntax and cursor semantics](./SCRIPT.md)
- [Link order, validation, placement and output pipeline](./PIPELINE.md)
- [Current disassembly style and format inference](../assembler/DISASSEMBLY.md)
- [Compiler objects, visibility, sections and entry integration](../compiler/docs/linking.md)
- [Software-defined loading, not a new VM loader](../vm/README.md#program-image-formats-and-loading)

## Build and command line

Build with `mingw32-make build_asm build_ld` on Windows, or
`make build_asm build_ld` on Linux. Executables are placed in the platform's
`bin/<platform>/release` directory. The linker executable is **tkld**.
`build_linker` (alias `build_ld`) builds the release linker; `build_linker_dbg`
(alias `build_ld_dbg`) builds `tkld_dbg` in `bin/<platform>/debug`, using the same
debug flags as the other components. Aggregate `build_all` and `build_dbg` targets
include the corresponding linker build.
Release builds also create a root-level `tkld` shortcut (`tkld.exe` on Windows):
a symbolic link on Linux and a refreshed, administrator-free hard link on Windows.
Only the release build creates this root shortcut. In PowerShell invoke it as
`.\tkld.exe`; a bare `tkld` assumes that its directory is on PATH.

```sh
tkasm -v
tkasm first.asm -o first.tkyo
tkasm second.asm -o second.tkyo
tkld first.tkyo second.tkyo -o program.tky
tkld -c layout.ld first.tkyo second.tkyo --flatten -o program.bin
tkld --map first.tkyo second.tkyo -o program.tky
```

```text
tkld [--flatten] [-c|--config script] [-o output.tky] [--map] [--max bytes] input.tkyo ...
```

At least one object is required. `-o` defaults to `out.tky`; the output extension
does not select a mode. `-c` and `--config` are equivalent and accept one script.
`--flatten` selects headerless output. `--map` prints final output-region addresses,
object-exported definitions and the entry. `--max` accepts a byte count (including
hexadecimal notation), not the assembler's `k`/`m`/`g` suffixes. `-v`/`--version`
prints linker 2.0.0; `-h`/`--help` prints usage.

The assembler accepts one source per invocation. Objects are the default;
`--flat` / `-f` explicitly selects legacy, headerless assembly. Positional output
filenames remain supported, as do listings, `-D`, maximum sizes and flat-image
disassembly. Default assembler filenames are `out.tkyo` and `out.tky`, respectively.
The linker defaults to structured `out.tky`. Both tools support `-v` / `--version`.
`tkasm -d input.tkyo -o listing.txt` also disassembles objects and structured
executables. Objects preserve names and relocation expressions; executable region
names are inferred from permissions because names are not stored in the load table.
See the [assembler disassembly guide](../assembler/DISASSEMBLY.md) for listing details.
Compiler 0.6.0 embeds the assembler and linker, produces structured executables
by default, and supports `-c` for sibling TKYO v2 objects. See its integration guide.

## Assembly

```asm
entry start_
global start_
extern print_number

section .code
.start_
    mov eax, dword[counter]
    call print_number
    ret

section .data
.counter defdw 42

section .rodata
.message defb "Hello", 0

section .bss
.buffer resb 256
```

Object assembly starts in `.code`. Unused sections need not be declared;
reopening a section resumes its cursor. Empty unreferenced sections are omitted.
Symbols, explicit attributes and explicit alignment can retain an otherwise empty
section. The programmer never declares the metadata tables.
Labels are local unless declared `global`. `extern` creates a global undefined
symbol; unknown names without an extern declaration remain errors. A definition
in the same object can satisfy an extern declaration. Export declarations must
have a definition. Comma-separated linkage names are accepted.

The standard sections have the agreed permissions and alignment. `.code.*`,
`.data.*`, `.rodata.*` and `.bss.*` inherit their family's attributes. Other custom
sections default to allocated writable bytes. Explicit attributes are supported:

```asm
section .fast, exec, readonly
align 16
```

Attributes are `exec`, `noexec`, `write`, `readonly`, and `bss`. Conflicting
attributes on an already-used section are rejected. `align` raises the section's
required alignment and inserts zero padding (memory-only padding in `.bss`).
Instructions require executable storage. `.bss` accepts reservations and alignment,
not initialized data or instructions. Data directives remain legal in `.code`.

`org` retains assembly-time layout, including internal gaps and backward placement
into unused ranges. Object mode warns that final addresses are chosen by the
linker. Symbol metadata remains section-relative, and relocations replace rather
than increment provisional encoded addresses. Flat mode keeps its original
absolute-address semantics. Numeric hard-coded addresses are not relocatable.

Version 1 supports `ABS32`: one symbol plus a signed 32-bit addend. Same-section
differences reduce to constants. Nonrepresentable expressions and relocatable
byte/word fields are errors. The explicit addend, not the old patch bytes,
determines relocation. `equ` constants and section-relative aliases are supported;
aliases to unresolved imports are rejected. Preprocessor defines are substitutions,
not symbol definitions. Ordinary code labels are `NOTYPE`, data labels are `OBJECT`.

## Linker defaults

```text
base          = 0x10000
entry         = object-designated symbol, otherwise lowest executable address
input order   = command-line order
section order = .code, .data, .rodata, remaining allocated sections, .bss
```

Contributions to each output section retain input order and individual alignment.
Custom sections are grouped by name in first-appearance order. Incompatible types
or permissions cannot be merged. Duplicate global definitions are errors. Local
names in different objects do not conflict. Unused imports do not require definitions.
Referenced imports must resolve in this static-linking version.

The linker accepts TKYO v2.0 and legacy v1.0 objects and writes TKY executable
v1.0. V2 objects may designate an entry using an object-local symbol index;
v1 objects have no designation. Multiple designated entries are errors even
with a script override. Otherwise a script entry takes precedence over an object
entry, followed by the lowest address containing executable stored bytes.
`start_` has no special meaning unless explicitly selected by a script/directive.

## Linker script

```c
base = 0x10000;
entry = start_;

sections {
    .code align(16) {
        "boot.tkyo"(.code);
        *(.code, .code.*);
    }
    .rodata align(4);
    .data at(0x20000) align(4);
    others;
    . = 0x30000;
    .bss;
}

symbols {
    stack_top = 0x40000;
    heap_start = endof(.bss);
}
assert(endof(.bss) <= stack_top, "Program overlaps the stack");
```

The sections block replaces the default order. A shorthand `.data;` selects all
remaining `.data` input sections. Explicit selectors consume sections once;
wildcards do not duplicate already selected contributions. Filenames are matched
against the supplied objects, not discovered from disk. Bare filenames must be
unambiguous; path selectors are relative to the config file. `*` and `?` patterns
are supported. Explicit missing/ambiguous filenames are errors; absent sections
and empty wildcard matches are allowed. Unselected allocated sections are errors
unless captured by `others`. `others` is expanded after explicit selection, even
when explicit section rules appear later in the script.

`.` is the automatic runtime placement cursor. Assigning it changes subsequent
placement. A section name in an expression means its start, as does `addr(section)`.
`sizeof(section)` returns memory size, and `endof(section)` returns the end.
Backward cursor assignment is allowed when allocations remain disjoint.
`at(expression)` places one section without changing the outer cursor. It still
reserves memory and participates in overlap checks. Alignment cannot weaken input
requirements; misaligned fixed addresses are errors. Forward dependencies resolve
through placement passes; unresolved/cyclic dependencies fail.

Expressions support decimal, hexadecimal and binary integers, parentheses,
arithmetic, shifts, bitwise operators, comparisons and short-circuit logical
operators. `//` and `/* */` comments are supported. Script-defined symbols are
global absolute values, not newly allocated storage; conflicts with object
definitions are errors. To move a function or variable, put it in a dedicated input
section and select/place that section. Explicit `entry` may be a symbol or numeric
address; an explicitly missing symbol is an error, not a fallback.

## Structured and flattened output

Structured `.tky` records final runtime addresses and permissions. Stored payloads
are packed independently of runtime gaps. `.bss` has memory size but no file bytes.
The entry must lie in executable stored bytes. The VM is **not** given a new loader:
loading this format is the responsibility of software that understands it.

`--flatten` materializes the same final memory image, from the lowest allocated
address to the highest allocated end. It zero-fills all address/alignment gaps and
`.bss`; it does not emit a prefix from address zero. Temporary `at()` placements
may therefore appear at a different physical order from script declaration order.
Blind concatenation would invalidate relocated addresses. Use `--max bytes` to
bound either output's file size; this also prevents accidental huge sparse flat
images. `--map` lists output addresses, exported definitions and the entry.

All inputs and scripts are validated before opening the output. Input/output
aliases are rejected. Format details are in [FORMAT.md](./FORMAT.md).

## Current scope versus future work

The assembler/linker pipeline and three-format disassembler are implemented.
Version 1 is static linking: referenced imports must resolve, executable runtime
relocation/dependency tables are absent, and metadata-extension fields are zero.
Dynamic libraries require separately defined library names, dynamic symbols and
runtime relocation types, with version/feature checks for older consumers.

Compiler 0.6.0 integrates object emission and internal linking; its default output
is structured, with `--flatten` available explicitly. The VM is unchanged: shared format
decoders and host disassembly are not a default structured-image loader. See the
[pipeline](./PIPELINE.md) and [software loading boundary](../vm/README.md#program-image-formats-and-loading).

## Architecture and verification

The assembler retains its semantic, symbol/layout and code-generation visitors.
`RelocationExpressionVisitor` reduces symbolic expressions; serialization is shared
with the linker. The linker's script AST has separate settings, selection,
placement, expression-evaluation and assertion visitors. Binary decoding is
independent of script processing and preserves each input's table indices.

Run `make test_object_linker` (or `mingw32-make test_object_linker`) for independent
binary decoding, cross-object references, script ordering, cursor/at semantics,
BSS, flat/structured equivalence, legacy flat mode and malformed-input checks.
