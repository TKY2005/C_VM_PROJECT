# Shared ISA and binary-format definitions

The shared decoder now recognizes TKY header flag bit 0 for segmented executables, validates CS/DS ranges independently, and accepts SEGOFF32 (type 2) object references alongside ABS32. See [format extensions](../linker/FORMAT.md#segmented-executable-extension).


The assembler, linker and VM share the 32-bit big-endian ISA through
[ISA_encoding_info.h](./ISA_encoding_info.h). Its opcode/operand encoding is
unchanged by the new object/linker pipeline.

The C++ toolchain shares [TkyFormat.hpp](./TkyFormat.hpp) for TKYO v2 objects (with
v1 read compatibility) and
structured TKY v1 executables. It is a serialization/validation library, **not a
VM loader** and not an assembly or linker-script parser.

## Binary-format responsibilities

The canonical byte layouts and identifier values are documented in
[linker/FORMAT.md](../linker/FORMAT.md):

| Record | Packed bytes |
|---|---:|
| Object header | 28 (v2), 24 (legacy v1) |
| Object section entry | 24 |
| Symbol | 13 |
| Explicit-addend relocation | 17 |
| Executable header | 36 |
| Executable load entry | 24 |

Numeric fields use explicit big-endian `get`, `put` and `patch` operations. Do not
reinterpret native C/C++ structs as wire records: padding, alignment and host byte
order are not the format. Sizes/indices are unsigned 32-bit; addends are signed
two's-complement 32-bit. Range calculations use wider intermediates.

The header contains the format version; the assembler/linker application versions
are separate. Symbol/section index zero is valid. String offset zero denotes an
empty string, not a mandatory null symbol. Undefined/absolute section sentinels,
section kinds, symbol kinds/bindings, ABS32/SEGOFF32, and the segmented flag are shared constants.

## Models and APIs

- `ObjectFile`, `Section`, `Symbol`, `Relocation` represent decoded object data.
- `encodeObject` interns name strings and writes explicit records/payload offsets.
- `decodeObject` validates headers, directory/payload ranges, names, symbol values,
  metadata counts and relocation patch fields before returning an object model.
  It also validates the optional entry symbol index and its executable location.
- `ExecutableFile` and `LoadRegion` describe executable metadata and stored bytes.
- `decodeExecutable` validates the structured image, permissions, memory/file
  extents, alignment and executable entry location. It does not write guest memory.
- File helpers read/write host files; input/output alias checks protect source
  paths. Final consumers decide when to open an output after validation.

Object table indices remain input-local. Final placement, global symbol maps,
configuration values, entry selection and relocation application belong to the
[linker pipeline](../linker/PIPELINE.md), not to the binary decoder. Assembly
expression reduction belongs to the assembler's visitors. Human-readable names,
data inference, symbol-relative rows and padding belong to the
[disassembler](../assembler/DISASSEMBLY.md).

## Compatibility boundary

The older VM-specific `file_metadata` declaration is not the new TKYO/TKY wire
header. The VM still has no default structured-image loader. See
[VM loading](../vm/README.md#program-image-formats-and-loading) for the software
contract and raw-image path.

Both object versions support static linking into executable v1. Executable metadata-extension fields are zero;
dynamic linking, rebasing and additional relocation types require future explicit
definitions. Unknown required flags/types/versions are rejected rather than
silently interpreted as a supported format.

Format changes should update the shared constants, wire specification, readers,
writers and independent binary-decoding tests together. The main checks are
`make test_object_linker` and `make test_disassembler` (`mingw32-make` on Windows).

## Layout sidecar output

Linker 2.0.0 and compiler 0.6.0 support binary (`-l`/`-lb`) and JSON (`-lj`)
layout exports. TKYL v1 is a separate fixed 64-byte big-endian record, not an
executable-header extension. Its encoder and binary-safe stdout writer live in
[Layout.hpp](../linker/Layout.hpp). TKYO object v2 and TKY executable v1 remain
unchanged; assembler 2.1.0 continues to emit the same supported object format.
