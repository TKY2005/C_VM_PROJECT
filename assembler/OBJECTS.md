# Object-mode assembly

## Segmented references

Object assembly now emits `SEGOFF32=2` for symbolic DWORD references by default.
The linker resolves the referenced symbol to its output segment's offset; the
patch location's segment does not determine the value. `tkasm --absolute` emits
legacy `ABS32=1` relocations instead. Absolute constants remain constants.
Both use the existing 17-byte relocation record and explicit signed addend.
Older object readers reject the new type rather than silently interpreting it.

`--flat`/`-f` remains raw **absolute** assembly with the existing `org` behavior.
For a raw segmented image, assemble an object and use `tkld --flatten`;
`tkasm --flat --segmented` is rejected. The assembler does not choose runtime
CS/DS values or independently pack multiple address spaces into a flat file.


This guide documents assembler 2.1.0 and TKYO object format v2.0. For byte layouts,
see the [format specification](../linker/FORMAT.md); for final placement, see the
[linker scripts guide](../linker/SCRIPT.md).

## Modes and a complete example

`tkasm` accepts one input source per invocation. Its default is a relocatable
object, not an executable. `--flat` / `-f` explicitly requests legacy headerless
assembly. Output filenames do not select the mode.

```sh
tkasm program.asm -o program.tkyo
tkasm --flat program.asm -o program.bin
```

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
.counter_pointer defdw counter

section .rodata
.message defb "Hello", 0

section .bss
.buffer resb 256
```

The leading dot declares a label; its symbol name is `start_`, `counter`, etc.
The dot does not introduce function-local lexical scope. Defined names must be
unique within an assembly unit. Local linkage isolates names between objects.

The linker does not generate startup instructions, initialize a stack, or add a
runtime. The entry code must match the calling/launch convention of its software
loader or boot environment.

## Entry designation

`entry name` records the named symbol's table index in the v2 object header.
It accepts a forward reference or a dot-prefixed label name and does not emit
instructions, add a relocation or implicitly export the symbol. A local entry
works even when another object has a private label with the same name.

The label must be defined inside stored executable bytes. Undefined imports,
absolute constants, data/section symbols, BSS and one-past-end labels are rejected.
Repeating the same entry is allowed; conflicting designations are errors. `entry`
is rejected with `--flat`, since a flat image cannot store this metadata.
It is a file-level directive and cannot be nested in `times`.

Objects without this directive store `0xFFFFFFFF` (none), not index zero. The
linker rejects multiple designated entries across inputs, even when a script
overrides the entry. Otherwise an explicit script entry wins, followed by the
object-designated entry, then the lowest address containing executable bytes.
`start_` is an ordinary name with no implicit entry role. The linker/disassembler
also accept v1 objects, which have no entry designation.

## Sections are explicit, optional and reopenable

Object assembly starts implicitly in `.code`. No unused program section needs to
be declared. Instructions and data stay in the selected section; the assembler
does not move directives automatically. A writable zero initializer remains in
`.data` when declared there, even if `.bss` would be smaller.

| Section | Contents | Object type | Permissions | Initial alignment |
|---|---|---|---|---:|
| `.code` | Instructions; inline data is also permitted | PROGBITS | Read-only, executable | 1 |
| `.data` | Stored writable globals/statics | PROGBITS | Writable, not executable | 4 |
| `.rodata` | Stored read-only constants and literals | PROGBITS | Read-only, not executable | 4 |
| `.bss` | Zero-initialized reservations | NOBITS | Writable, not executable | 4 |
| Other names | User-defined stored data by default | PROGBITS | Writable, not executable | 1 |

All programmer-created sections are allocated. `.code.*`, `.data.*`, `.rodata.*`
and `.bss.*` names inherit their family's attributes. Their output grouping is
still by exact name unless a linker script combines them with patterns.

Each section has its own cursor. Reopening appends at that section's saved cursor:

```asm
section .data
.first defdw 1
section .code
    ret
section .data
.second defdw 2       ; .data offset 4, not a second .data section
```

Empty, unreferenced sections are omitted. A section is retained if a definition,
required reference, explicit attributes, or explicit alignment depends on it.
The assembler generates `.symtab`, `.strtab` and `.reloc` itself, including empty
tables when appropriate; those names are reserved for metadata.

## Attributes and alignment

Attributes follow the section name, separated by commas:

```asm
section .fast, exec, readonly
align 16
.fast_function
    ret

section .scratch, bss
.workspace resb 256
```

| Attribute | Meaning |
|---|---|
| `exec` | Enable executable permission |
| `noexec` | Disable executable permission |
| `write` | Enable writable permission |
| `readonly` | Disable writable permission |
| `bss` | Use NOBITS storage: memory size without payload bytes |

Set attributes before defining labels or emitting contents. Reopening a used
section without attributes preserves them; conflicting changes are rejected.
`align N` requires a positive power of two, raises the section's required alignment
and inserts section-relative padding. BSS alignment consumes memory but no bytes
in the object file. An executable's eventual runtime placement must satisfy the
alignment too.

Instructions in non-executable sections are errors. `.bss` permits reservations
and alignment, not initialized-data directives or instructions. Use `resb`, `resw`
or `resdw` in `.bss`; a sequence of `defdw 0` in `.data` still stores zero bytes.
Permissions describe intended attributes; object emission does not itself enforce
guest memory permissions in the VM.

## Definitions, imports and exports

```asm
global start_, shared_counter
extern external_function, external_counter
```

- Definitions are local unless exported with `global`.
- An export must have a definition in its unit. Forward declarations are allowed.
- `extern` creates a GLOBAL, UNDEFINED symbol and allocates no storage or code.
- A definition in the same unit can satisfy an extern declaration.
- An undeclared, undefined name is an error, not an implicit import.
- Repeated matching linkage declarations do not duplicate definitions.
- Ordinary code labels are NOTYPE; data/reservation labels are OBJECT. The format
  also supports FUNCTION and SECTION kinds, but no function-type annotation
  syntax has been added to assembly in this iteration.

The compiler's `static`/`extern`/`private` keywords lower to object-local definitions,
exports and imports; see the [compiler integration](../compiler/docs/linking.md).
There is no assembler `static` keyword: local linkage is already the default.

## Relocations describe references, not definitions

A definition adds a symbol-table entry identifying its section and offset. A
reference adds a relocation only when a stored address depends on final placement
or external resolution. Multiple references to one symbol create multiple patch
records. A definition alone needs no relocation.

```asm
section .data
.value defdw 42          ; Symbol definition, no relocation for literal 42
.pointer defdw value     ; Pointer definition plus one relocation referencing value
```

This also applies to references within the same object: an absolute call to a
locally defined function still requires relocation. Conversely, an unused extern
declaration needs no relocation and need not be resolved by the static linker.
Ordinary compiler-generated stack/frame offsets are placement-independent and
do not require relocations; local statics use program storage instead of a frame.

Absolute mode implements ABS32: a four-byte field is overwritten with `S + A`, where
`S` is the resolved symbol value and `A` is the record's signed explicit addend.
The previous bytes may be zero or a provisional address; they are not an implicit
addend. Signed addends are stored in two's complement, and link results outside
unsigned 32-bit range are errors.

Supported relocatable expressions reduce to one symbol plus an addend:

```asm
.pointer defdw value + 12
    la eax, value
    la ebx, (value + 12)
```

Same-section differences reduce to constants and can participate in further
constant arithmetic:

```asm
section .data
.array defdw 10, 20, 30
.array_len defdw ($ - array) / 4   ; Constant 3, not an address relocation
```

Unsupported symbolic operations, unresolved cross-section differences, and
relocatable byte/word fields are diagnosed rather than silently truncated. Counts
for repetition, reservations and alignment must be placement-independent constants.
`equ` supports absolute constants and section-relative aliases; aliases to an
unresolved import are not supported. `$` in an equ expression is evaluated at the
equ declaration, not at a later use.

`define` is preprocessing substitution, so defines need not appear in `.symtab`.
`equ` and externally supplied `-D` absolute values can be represented by
SHN_ABSOLUTE symbols. Such values are not adjusted by output-section placement.

## `org` and provisional addresses

Object mode preserves the assembler's provisional address calculations. `org`
produces this warning instead of being silently ignored:

```text
org sets assembly-time addresses only; final placement is controlled by the linker
```

A leading origin does not store a prefix from address zero. Internal gaps remain
part of the section. Backward placement into unused ranges is permitted; overlapping
emission within a section is rejected. Reopened sections retain their own cursors.
Overlapping final output regions are checked separately by the linker.

For example, with provisional `.code` origin `0x2800` and a function at `0x2896`,
the symbol's section-relative value is `0x96`. A stored call field may contain
`0x2896`. If the linker places that contribution at `0x10000`, it overwrites the
call with `0x10096`, not `0x12896`. `org` is not a linker placement constraint.

Numeric hard-coded addresses are constants, not relocatable references. Object
metadata does not preserve a generally recoverable origin field for each section;
use the assembler listing for provisional addresses and the linker map for final
addresses. In `--flat` mode, `org` retains its legacy final-address behavior.
