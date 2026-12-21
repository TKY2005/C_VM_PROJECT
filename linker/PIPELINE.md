# Link order and linker pipeline

The current default is segmented: placement cursors, symbol addresses, and memory-overlap checks are per CS/DS group. ABS32 remains absolute; SEGOFF32 resolves output logical addresses. See [current addressing semantics](./README.md#addressing-models-current-default). The single-space pipeline below describes --absolute compatibility mode.


`tkld` is a standalone static linker. It accepts one or more validated TKYO v1/v2
objects, an optional [script](./SCRIPT.md), and writes a structured TKY v1
executable or a headerless `--flatten` image. Source files are assembled separately.
The linker does not parse assembly, compile C-like source, load guest memory or
start the VM.

## Two distinct orders

Input order is the command-line order. Default placement groups sections in:

```text
.code -> .data -> .rodata -> user-defined allocated sections -> .bss
```

Within a group, input contributions retain command-line order unless selectors
override it. Custom names are grouped in first-appearance order. Missing groups
are skipped. Symbol resolution is independent of file order: a definition in the
last object can satisfy a reference in the first. There is no archive extraction
or one-pass library search in this iteration.

## 1. Parse options and script

Read the input list, output path, mode, file-size limit and optional script.
Omitted settings retain defaults; explicit script settings replace corresponding
defaults. CLI output mode/path/limit are independent of script runtime placement.
Base/entry are currently configured in the script, not separate linker CLI flags.

## 2. Read and validate objects

Each object is decoded before any final addresses are assigned. Writers emit
v2.0 objects; legacy v1.0 objects remain readable without an entry designation.
Validate any v2 entry index and its section-defined executable location, then
reject multiple input entry designations even if a script overrides the entry.
Numeric fields
are read explicitly as big-endian, not cast to packed C++ structures. Use wider
arithmetic for `offset + count * record_size` and all range checks.

Validate magic/version/header/file size, directory bounds and alignment, supported
types/flags/reserved fields, memory versus stored size, and nonoverlapping header/
directory/payload ranges. Locate metadata by type, starting with the string table,
not by fixed index or section name. Require one valid string table, at most one
symbol table and one relocation table, complete 13/17-byte records, valid UTF-8
names and bounded null terminators.

Validate every symbol section/sentinel/value/binding/kind. End-of-section labels
are allowed. Validate relocation indices, supported ABS32 type, four-byte patch
extent within allocated stored PROGBITS, and nonoverlapping patch fields. BSS
cannot contain a stored patch field. Read-only data can be patched at link time.

Keep each input's section and symbol indices local to its object. Do not renumber
them into a global table before resolving their relationships. Undefined globals
are valid input metadata; the reader does not confuse them with malformed objects.

## 3. Build the global definition map

Collect GLOBAL definitions across all inputs. LOCAL names are isolated by object.
Duplicate global definitions fail; local names in different objects do not
conflict. Script absolute definitions cannot conflict with object globals.
Referenced undefined globals must resolve for this static linker. Unused extern
declarations need not resolve. Absolute symbols retain their fixed values.

## 4. Select output groups and contributions

Evaluate explicit selectors once, then collect `others`. Each input section is
consumed once. Nonallocated object metadata is not concatenated into program
memory. Merge only compatible types/permissions; preserve all contribution bytes,
memory sizes and required alignment. Unselected allocated sections fail rather
than disappearing.

Record a mapping:

```text
(object ID, input section index)
    -> (output section ID, contribution offset within output section)
```

Align every input contribution. For example, 100 bytes from the first input,
followed by an input requiring 16-byte alignment, places the second at output
offset 112, with 12 padding bytes.

## 5. Assign runtime addresses

Start automatic placement at `0x10000` unless overridden. Apply section order,
effective alignment, `. = expression` and scoped `at()` rules. Resolve forward
dependencies through passes; reject unresolved/cyclic placement, overlaps and
address-space overflow. Configured symbol placements must account for actual
code/data, normally through dedicated input sections.

For a section-defined symbol:

```text
S = output_section.runtime_address
  + input_contribution.offset
  + symbol.section_relative_value
```

This contribution term is essential when several objects' `.code` or `.data`
sections are merged. Object file offsets and provisional `org` values are not
runtime bases. File payload placement is performed independently by the writer.

## 6. Check script values and apply relocations

Resolve script absolute symbols and evaluate assertions after placement. For each
relocation, find its patch section's contribution and referenced input-local
symbol index. Resolve that symbol locally or through the global/absolute map.

```text
patch byte offset within output section = contribution.offset + relocation.offset
patched ABS32 value                     = S + signed_addend
```

Compute with wider arithmetic; reject underflow/overflow and write four big-endian
bytes. Replace the provisional field, do not add its old bytes. Consumed object
relocations are not copied into a static executable.

## 7. Choose and validate entry

An explicit script entry symbol must resolve, and an explicit address is used
directly. With no explicit entry setting, resolve the object-designated symbol
(LOCAL is allowed) using its contribution offset. With no object designation,
select the lowest runtime address containing executable stored bytes, regardless
of declaration order or section name. `start_` is not special. Entry and base are
separate settings. Entry must lie inside an
executable stored region, not BSS, a gap, or a one-past-end address.

No startup code, initial stack, CRT or calling convention is synthesized. The
entry metadata describes where software should transfer control after preparing
the intended runtime state.

## 8. Write the image

Structured output contains the 36-byte executable header, 24-byte load records
and stored payloads. The directory records final runtime addresses and read/write/
execute intent. BSS consumes memory but no payload bytes. Names and link-time
symbol/relocation tables are stripped. Version 1 metadata-extension fields are zero.

Flat output contains no header, directory or entry record. It spans the lowest
nonempty allocated runtime address through the highest allocated end, zero-filling
address gaps, alignment and BSS. It does not prepend bytes from address zero.
Explicit `at()` placement takes precedence over declaration order when determining
byte positions. The caller must know the load base and entry separately.

Validate and construct output before opening the destination. Reject aliases
between output and any input/config file. `--max` bounds output file size; `--map`
prints output regions, object-exported definitions and the selected entry.

## Visitor structure and future work

The script AST is separate from object decoding. Settings, selection, placement,
expression evaluation and assertions use separate visitors. The shared binary
helpers are in [TkyFormat.hpp](../shared/TkyFormat.hpp); see their
[responsibility guide](../shared/README.md).

Future dynamic linking needs dependencies, dynamic imports/exports and runtime
relocations. Rebasing a whole image and resolving an external symbol are distinct
operations, not a reason to preserve raw input relocation indices. Reserve version/
feature identifiers and require older consumers to reject unsupported features.
There is no dynamic loader, library search, weak binding or archive support in v1.
The VM remains unchanged; structured loading is software-defined.

Verification commands are `make test_object_linker` and `make test_disassembler`,
or the same targets with `mingw32-make` on Windows. They cover binary decoding,
cross-object references, layout scripts, address-based flattening, malformed-input
rejection and current listing conventions.
