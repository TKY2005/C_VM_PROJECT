# TKYO object v2.0 / TKY executable v1.0 binary formats

All multibyte numbers are big-endian. Records are packed without native padding.
Offsets, sizes and indices are unsigned 32-bit unless indicated otherwise. Indices
are zero-based, including symbol index zero. Names are case-sensitive UTF-8 with
null termination; string-table byte offset zero denotes the empty string.

## File roles and physical order

Objects describe relocatable definitions and address fields to patch. Structured
executables describe a finalized, statically linked memory image for a software
loader. A headerless flat image has neither directory nor entry metadata.

The canonical object writer order is:

```text
header -> section directory -> .code -> .data -> .rodata -> custom payloads
       -> .symtab -> .strtab -> .reloc
```

`.bss`/NOBITS participates in the directory but has no payload. Program sections
are optional, and alignment can insert file padding. Do not derive section sizes
from the next file offset or assume fixed directory indices. Metadata tables are
not loaded into program memory. The current writer supplies all three metadata
tables, even when a symbol/relocation table has zero entries.

This specification is implemented by [TkyFormat.hpp](../shared/TkyFormat.hpp).
Wire layouts are independent of native C++ structure sizes or host endianness;
they do not use the older VM-specific executable prelude or native `file_metadata`.

## Object header: 28 bytes (v2.0)

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | `TKYO` (`54 4B 59 4F`) |
| 4 | 2 | Version = 2 (v2.0) |
| 6 | 2 | Header size = 28 |
| 8 | 4 | Total file size |
| 12 | 4 | Section-directory file offset |
| 16 | 4 | Section-directory count |
| 20 | 4 | Flags = 0 |
| 24 | 4 | Entry symbol-table index, or `0xFFFFFFFF` for none |

The entry field is an object-local symbol-table index, **not a file offset or
runtime address**. Index zero is valid. A designated entry must be a section-defined
NOTYPE code label or FUNCTION symbol within stored, allocated executable PROGBITS;
undefined/absolute symbols, data/section symbols, BSS and one-past-end labels are
invalid. Entry designation is independent of LOCAL/GLOBAL binding and creates no
relocation record. The linker resolves its final address after placement.

Writers emit v2.0. Readers also accept v1.0 objects (version 1, 24-byte header),
which have no entry designation. Version/header-size pairs must match exactly.
Header protection and directory bounds use the decoded header size; unsupported
versions are rejected. Executables remain version 1 with a 36-byte header.

## Object section entry: 24 bytes

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | Name offset in string table |
| 4 | 4 | File offset |
| 8 | 4 | File size |
| 12 | 4 | Memory size |
| 16 | 4 | Positive power-of-two alignment |
| 20 | 1 | Type |
| 21 | 1 | Flags |
| 22 | 2 | Reserved = 0 |

Types: `PROGBITS=1`, `NOBITS=2`, `SYMTAB=3`, `STRTAB=4`, `RELOC=5`.
Flags: `ALLOC=1`, `WRALLOW=2`, `EXEC=4`. Zero/unknown types and unknown flags are
rejected. Nonallocated sections have memory size zero. Allocated sections have
memory size at least file size. NOBITS is allocated, with file offset/size zero.
Metadata types occur at most once and are never allocated. One string table is
required for directory names. Empty symbol/relocation tables are valid.

The writer emits program sections in `.code`, `.data`, `.rodata`, custom, `.bss`
order, then `.symtab`, `.strtab`, `.reloc`. Readers use directory offsets, not this
ordering. Section indices remain object-local. Required alignment is also observed
for stored payloads. Header, directory and nonempty payload ranges must be disjoint.

### Section identifiers

| Identifier | Byte value | Interpretation |
|---|---:|---|
| `SHT_INVALID` | `0x00` | Reserved; reject in v1 |
| `SHT_PROGBITS` | `0x01` | Stored program bytes |
| `SHT_NOBITS` | `0x02` | Memory-only reservation |
| `SHT_SYMTAB` | `0x03` | 13-byte symbol records |
| `SHT_STRTAB` | `0x04` | Null-terminated name bytes |
| `SHT_RELOC` | `0x05` | 17-byte explicit-addend relocation records |

Object flag bits are `SHF_ALLOC=0x01`, `SHF_WRALLOW=0x02`, `SHF_EXEC=0x04`.
Thus `.code` normally has flags `0x05`, `.data`/`.bss` `0x03`, and `.rodata` `0x01`.
The corresponding initial alignments are 1, 4, 4 and 4 bytes. All other flag bits
are reserved. Permission intent does not itself install VM memory protection.

## String table

Strings have arbitrary byte length followed by one null byte; there are no fixed
slots, per-string lengths, alignment padding or string indices. A name offset is
relative to the string-table payload, not the start of the file. UTF-8 offsets
count bytes rather than Unicode characters. Embedded nulls are not part of names.
Identical names may share an offset; the writer interns identical strings.

```text
offset 0:  "\0"
offset 1:  "counter\0"
offset 9:  "helper\0"
offset 16: ".code\0"
```

An offset must be within the table, have a bounded null terminator, and describe
valid UTF-8. Version 1 section/symbol names must be nonempty and section names must
be unique. The empty string at offset zero is nevertheless part of the table's
canonical representation. Program literals such as `"Hello"` belong in program
sections and must not be confused with these linker name strings.

## Symbol: 13 bytes

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | Name offset |
| 4 | 4 | Section-directory index or sentinel |
| 8 | 4 | Section-relative offset / absolute value |
| 12 | 1 | Binding in high nibble, kind in low nibble |

Section sentinels: `UNDEFINED=0xFFFFFFFF`, `ABSOLUTE=0xFFFFFFFE`.
Undefined values are zero and have GLOBAL binding. Kinds: `NOTYPE=0`, `FUNCTION=1`,
`OBJECT=2`, `SECTION=3`. Bindings: `LOCAL=0`, `GLOBAL=1`. Local symbols are isolated
by input object. End-of-section labels are valid. Named symbols are unique within
each object. Unreferenced undefined symbols need not be resolved by static linking.

The specification names for the sentinels are `SHN_UNDEFINED` and `SHN_ABSOLUTE`.
An absolute symbol can describe a fixed hardware address or assembler/linker
constant: its stored value is used directly, without adding a section base. For
other definitions, add the final output-section address, input-contribution offset
and stored section-relative value. An undefined symbol has no address until resolved.

The final byte is `info = (binding << 4) | kind`, with kind in bits 0-3 and binding
in bits 4-7. For example, `0x11` is GLOBAL/FUNCTION, `0x12` GLOBAL/OBJECT and `0x02`
LOCAL/OBJECT. The assembler currently emits NOTYPE for ordinary code labels; a
call does not implicitly export a label. Unknown kinds/bindings are rejected.

There is no mandatory null symbol entry. Index zero may identify a real definition
or import. A definition itself needs no relocation; references in its initializer
or instruction operands may need one. Several names may share a section offset.

## Relocation: 17 bytes

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | Patch section-directory index |
| 4 | 4 | Referenced symbol-table index |
| 8 | 4 | Patch offset within section |
| 12 | 1 | Type: `ABS32=1` or `SEGOFF32=2` |
| 13 | 4 | Signed two's-complement addend |

Write `S + A` to the four-byte field in big-endian order. Use wider arithmetic and
reject results outside unsigned 32-bit range. Previous patch bytes do not supply
an implicit addend; they may contain zero or a provisional `org`-derived address.
Patch fields must be within stored allocated PROGBITS and must not overlap.

The wire relocation identifiers are `R_TKY_ABS32=0x01` and
`R_TKY_SEGOFF32=0x02`; other values are reserved/unsupported. The section index selects the directory entry of the
**patch location**, not the referenced symbol's defining section. The symbol index
is local to the input object's symbol table. The patch offset identifies the
address field, which can start after an instruction's opcode/metadata bytes.

For example, section 0, symbol 7, patch offset 24, type ABS32, addend 12 means:
resolve symbol 7 and write `S+12` at byte 24 of section 0. Defined symbols can need
these patches too, since their final base is unknown during assembly. A symbol
called twice can require two entries; an unused symbol can require none.

There is no separate width field or record padding: ABS32 defines a four-byte
patch. Old bytes do not supply another addend, and numeric indices never refer
directly to another object's tables. Absolute references in `.code`,
`.data` and `.rodata` can all be relocated. Byte/word relocations, runtime rebasing
and dynamic symbol relocation types have not been assigned in this iteration.

## Executable header: 36 bytes

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | `TKY\0` (`54 4B 59 00`) |
| 4 | 2 | Version = 1 |
| 6 | 2 | Header size = 36 |
| 8 | 4 | Total file size |
| 12 | 4 | Flags: bit 0 = SEGMENTED; other bits zero |
| 16 | 4 | Entry absolute address or CS offset |
| 20 | 4 | Runtime section-directory offset |
| 24 | 4 | Runtime section-directory count |
| 28 | 4 | Future metadata-directory offset = 0 |
| 32 | 4 | Future metadata-directory count = 0 |

## Executable load entry: 24 bytes

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | File offset |
| 4 | 4 | File size |
| 8 | 4 | Absolute runtime address or segment-group offset |
| 12 | 4 | Memory size |
| 16 | 4 | Alignment |
| 20 | 1 | Permissions: READ=1, WRITE=2, EXEC=4 |
| 21 | 3 | Reserved = 0 |

Copy stored bytes, then zero-fill the remaining memory size. A pure BSS entry has
file offset/size zero. Runtime ranges must be disjoint within each address space
(CS and DS separately for segmented files) and within the 32-bit range, alignment must hold, and file size must not exceed memory size.
The entry must be within executable stored bytes. Names and object relocation
tables are not copied. Dynamic-linking metadata is reserved for a later version;
version 1 is fully statically linked. A software loader, not VM hardware, consumes
this format. Unknown required features must be rejected rather than ignored.

Executable permission identifiers are `PF_READ=0x01`, `PF_WRITE=0x02` and
`PF_EXEC=0x04`. These are a separate namespace from object flags: bit zero means
READ here, not ALLOC. Every load record already describes allocated memory.
The initial writer sets READ on its regions. There is no name offset or section
type in a load record, so original section and symbol names cannot be recovered
from a stripped executable. No runtime segment base is stored: the loader assigns bases for segmented files;
absolute files retain explicit addresses in their load records.

## Software-loader contract and future extension

A software loader validates the header and all file/runtime ranges, copies each
payload, zero-fills its tail, prepares the runtime state and transfers control to
entry. Directory order is not a substitute for the recorded addresses. Empty
regions have file offset zero; BSS can be large without occupying stored bytes.
Reading or decoding these fields does not load guest memory.

No structured loader is installed in the VM by this toolchain. Existing raw file
or disk transfers do not automatically strip this header. See the
[VM format boundary](../vm/README.md#program-image-formats-and-loading).

Future dynamic linking needs library dependencies, dynamic imports/exports and
runtime relocation metadata. Whole-image rebasing differs from resolving imported
symbols. Their runtime tables must use their own finalized relationships, not raw
object-local indices. The exact future metadata-directory layout and identifiers
are not defined by v1; its offset/count fields must both be zero. Future required
features need a version/feature contract that makes old readers reject them.

## Segmented executable extension

TKY executable v1 retains its 36-byte header and 24-byte load records. Header flag
bit 0 (`0x00000001`) means SEGMENTED; clear means absolute. Other flag bits and
metadata-directory fields remain reserved/zero. Old readers reject nonzero flags.

For segmented files, entry is a CS offset; each load record's address is a group
offset. PF_EXEC records belong to CS; all other records belong to DS. DS=SS is the
ABI. CS and DS ranges are validated separately; file-payload ranges remain globally
nonoverlapping. All previous size/alignment/overflow validations still apply.
The entry must lie within stored executable bytes in CS. Region permissions still
express permissions, in addition to PF_EXEC selecting the code group.

TKYO versions 1/2 can carry `SEGOFF32=2` in the unchanged relocation record. It is
a logical-address reference: target-group offset plus addend in segmented output,
or target absolute address plus addend in absolute output. `ABS32=1` remains a
true fixed-address reference and cannot target movable symbols in segmented
output. Symbol tables stay section-relative. Unknown relocation types are errors.

## TKYL layout record v1: 64 bytes

Separate optional layout output, never prepended to the executable. All integer
fields are unsigned big-endian; no native struct padding or trailing newline.
`-l` and `-lb` emit binary; `-lj` emits the equivalent JSON layout v1. Offsets below
are decimal. The new metadata format starts at v1 independently of application,
TKYO object, and TKY executable versions.

| Offset | Bytes | Field |
|---:|---:|---|
| 0 | 4 | Magic `TKYL` (`54 4B 59 4C`) |
| 4 | 2 | Layout version = 1 |
| 6 | 2 | Record size = 64 |
| 8 | 4 | Flags: bit 0 SEGMENTED, bit 1 FLAT, other bits zero |
| 12 | 4 | Executable file size in bytes |
| 16 | 4 | Required load alignment |
| 20 | 4 | Entry CS offset (segmented) or absolute address |
| 24 | 4 | DS block file offset; valid only with both SEGMENTED and FLAT |
| 28 | 4 | Absolute load address; zero for segmented output |
| 32 | 8 | CS memory size; zero for absolute output |
| 40 | 8 | DS memory size; zero for absolute output |
| 48 | 8 | Absolute image memory span; zero for segmented output |
| 56 | 8 | Reserved = 0 |

Flags 0/1/2/3 mean structured absolute / structured segmented / flat absolute /
flat segmented respectively. The segmented ABI requires DS=SS. Unused fields
are zero: in particular offset 24 is zero for structured or absolute output;
JSON uses null for the structured segmented data_file_offset instead. A reader
must use flags to distinguish an unused field from a meaningful zero offset.

Memory extents include leading gaps and BSS. The three 64-bit size fields can
represent a 2^32-byte address-space span, despite addresses remaining 32-bit.
Absolute load_address is the lowest allocated address; its memory span extends
to the highest allocated end. Structured images still require their executable
load records; a single contiguous copy is only the contract for flat images.

Readers should validate magic, supported version, record size, reserved bits and
bytes, and power-of-two alignment. No disk identifiers, LBAs, runtime segment
bases, or guessed stack/heap reservations are recorded. JSON and binary output
are emitted only after successful linking and executable output writing. Human
maps/diagnostics stay on stderr whenever any layout output is requested.
